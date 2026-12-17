"""
verify_dataset.py — P4 训练数据集批量自查
对照 docs/录音数据采集指南.md 规范扫描 recorder/data/clips/，输出:
  1. stdout 简明报告（每命令计数/质量/缺口）
  2. recorder/data/clips/_dataset_report.csv 逐文件明细
用法:
    cd recorder && uv run python -m src.verify_dataset            # 默认扫 data/clips
    cd recorder && uv run python -m src.verify_dataset /path/to/dir
"""
from __future__ import annotations
import csv
import re
import sys
import wave
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

# ── 规范对照（与 docs/录音数据采集指南.md §4 同步）────────────────────────
TARGETS = {
    "on":          ("核心", 50), "off":         ("核心", 50),
    "bright":      ("核心", 50), "dim":         ("核心", 50),
    "warm":        ("核心", 50), "cool":        ("核心", 50),
    "ext_135":     ("扩展", 30), "ext_up_down": ("扩展", 30), "ext_down_up": ("扩展", 30),
    "neg_cough":   ("负样本", 30), "neg_ac":      ("负样本", 30),
    "neg_speech":  ("负样本", 30), "neg_blow":    ("负样本", 20),
    "neg_misc":    ("负样本", 20),
}
NAME_RE = re.compile(r"^(?P<cmd>[a-z][a-z0-9_]*)_(?P<user>[a-zA-Z0-9]+)_(?P<seq>\d+)\.wav$")

# 硬要求 / 软门槛（dBFS / 时长）
REQ_SR, REQ_CH, REQ_WIDTH = 16000, 1, 2
CLIP_PEAK   = 0.999          # 削顶判定
QUIET_DBFS  = -25.0          # 峰值低于此视为"太轻"
MIN_DUR_S, MAX_DUR_S = 0.20, 4.0


@dataclass
class FileReport:
    path: Path
    name: str
    cmd: str = ""
    user: str = ""
    seq: int = -1
    sr: int = 0
    ch: int = 0
    width: int = 0
    dur_s: float = 0.0
    peak_db: float = float("-inf")
    rms_db: float = float("-inf")
    format_ok: bool = False
    name_ok: bool = False
    clipped: bool = False
    too_quiet: bool = False
    too_short: bool = False
    too_long: bool = False
    err: str = ""

    @property
    def is_ok(self) -> bool:
        return (self.format_ok and self.name_ok and not self.clipped
                and not self.too_quiet and not self.too_short and not self.too_long
                and not self.err)


def _analyze(p: Path) -> FileReport:
    r = FileReport(path=p, name=p.name)
    # 文件名解析
    m = NAME_RE.match(p.name)
    if m:
        r.cmd, r.user, r.seq = m.group("cmd"), m.group("user"), int(m.group("seq"))
        r.name_ok = True
    else:
        # 兼容子目录(命令名)+任意文件名: 用父目录名当 cmd
        if p.parent.name in TARGETS:
            r.cmd = p.parent.name
            r.name_ok = False  # 仍标 name_ok=False, 提示用户改名
    # 音频分析
    try:
        with wave.open(str(p), "rb") as w:
            r.sr, r.ch, r.width = w.getframerate(), w.getnchannels(), w.getsampwidth()
            n = w.getnframes()
            r.dur_s = n / r.sr if r.sr else 0.0
            raw = w.readframes(n)
        r.format_ok = (r.sr == REQ_SR and r.ch == REQ_CH and r.width == REQ_WIDTH)
        if r.format_ok and n > 0:
            pcm = np.frombuffer(raw, dtype="<i2").astype(np.float32) / 32768.0
            peak = float(np.max(np.abs(pcm))) if len(pcm) else 0.0
            rms = float(np.sqrt(np.mean(pcm ** 2)) + 1e-12)
            r.peak_db = 20.0 * np.log10(peak + 1e-12)
            r.rms_db = 20.0 * np.log10(rms)
            r.clipped = peak >= CLIP_PEAK
            r.too_quiet = r.peak_db < QUIET_DBFS
        r.too_short = r.dur_s < MIN_DUR_S
        r.too_long = r.dur_s > MAX_DUR_S
    except Exception as e:
        r.err = str(e)
    return r


def scan(root: Path) -> list[FileReport]:
    wavs = sorted(root.rglob("*.wav"))
    return [_analyze(p) for p in wavs]


def report(root: Path, items: list[FileReport]) -> int:
    """打印汇总; 返回致命问题数(命令缺失/格式错)便于 CI 退出码。"""
    by_cmd: dict[str, list[FileReport]] = {}
    for r in items:
        if r.cmd:
            by_cmd.setdefault(r.cmd, []).append(r)

    print(f"\n扫描目录: {root}")
    print(f"WAV 文件总数: {len(items)}\n")

    # 类别覆盖检查
    print("=" * 64)
    print(f"{'类别':<14} {'目标':<6} {'实际':<6} 状态")
    print("-" * 64)
    fatal = 0
    for cmd, (cat, target) in TARGETS.items():
        n = len(by_cmd.get(cmd, []))
        if n >= target:
            mark = "✓"
        elif n == 0:
            mark = f"❌ 缺失（{cat}必录）"; fatal += 1
        else:
            mark = f"⚠ 不足({n}/{target})"
        print(f"  {cmd:<12} {cat:<6} {n:<6} {mark}")

    # 未识别命令
    unknown = sorted(set(by_cmd) - set(TARGETS))
    if unknown:
        print(f"\n⚠ 未在规范中的命令: {unknown}")

    # 质量问题逐项
    issues: dict[str, list[FileReport]] = {
        "格式不对(非16k/Mono/16-bit)": [r for r in items if not r.format_ok],
        "命名不规范": [r for r in items if not r.name_ok],
        "削顶 (peak≥0dBFS)":      [r for r in items if r.clipped],
        f"太轻 (peak<{QUIET_DBFS:.0f}dBFS)": [r for r in items if r.too_quiet],
        f"过短 (<{MIN_DUR_S}s)":   [r for r in items if r.too_short],
        f"过长 (>{MAX_DUR_S}s)":   [r for r in items if r.too_long],
        "读取报错": [r for r in items if r.err],
    }
    print("\n" + "=" * 64)
    print("质量问题:")
    print("-" * 64)
    total_bad = 0
    for k, lst in issues.items():
        if lst:
            total_bad += len(lst)
            print(f"  {k}: {len(lst)} 条")
            for r in lst[:3]:
                print(f"    - {r.path.relative_to(root)}  "
                      f"peak={r.peak_db:+.1f}dB dur={r.dur_s:.2f}s")
            if len(lst) > 3:
                print(f"    …(共 {len(lst)} 条,详见 CSV)")
    if total_bad == 0:
        print("  ✓ 无问题")

    # 每类时长/响度统计
    print("\n" + "=" * 64)
    print("各类时长 / 峰值统计 (中位数):")
    print("-" * 64)
    print(f"  {'类别':<14} {'数量':<6} {'时长中位':<10} {'峰值中位':<12} 削顶数")
    for cmd, lst in sorted(by_cmd.items()):
        good = [r for r in lst if r.format_ok and not r.err]
        if not good: continue
        durs = sorted(r.dur_s for r in good)
        peaks = sorted(r.peak_db for r in good)
        n_clip = sum(r.clipped for r in good)
        print(f"  {cmd:<14} {len(lst):<6} {durs[len(durs)//2]:.2f}s     "
              f"{peaks[len(peaks)//2]:+.1f}dBFS    {n_clip}")

    # 写 CSV 明细
    csv_path = root / "_dataset_report.csv"
    with open(csv_path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["path", "cmd", "user", "seq", "sr", "ch", "width", "dur_s",
                    "peak_db", "rms_db", "format_ok", "name_ok",
                    "clipped", "too_quiet", "too_short", "too_long", "err"])
        for r in items:
            w.writerow([str(r.path.relative_to(root)), r.cmd, r.user, r.seq,
                        r.sr, r.ch, r.width, f"{r.dur_s:.3f}",
                        f"{r.peak_db:.2f}", f"{r.rms_db:.2f}",
                        r.format_ok, r.name_ok, r.clipped, r.too_quiet,
                        r.too_short, r.too_long, r.err])
    print(f"\n逐文件明细: {csv_path}")

    print("\n" + "=" * 64)
    if fatal:
        print(f"❌ 致命缺口: {fatal} 个必录类别缺失 → 训练前必须补录")
    else:
        print("✓ 所有必录类别已覆盖")
    return fatal


def main():
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("data/clips")
    if not root.is_dir():
        print(f"目录不存在: {root}"); sys.exit(2)
    items = scan(root)
    if not items:
        print(f"目录无 wav: {root}"); sys.exit(2)
    fatal = report(root, items)
    sys.exit(1 if fatal else 0)


if __name__ == "__main__":
    main()
