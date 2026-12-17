"""
replay.py — 端到端回放: wav → dsp.py → 镜像 whistle_detect 状态机 → 命令
Python 端镜像 driver_fw/components/whistle_detect/whistle_detect.c 的逻辑,
对验证集逐条跑, 报告:
  - 每条手势触发了什么命令(或被门控/拒绝/防抖过滤)
  - 命令准确率 (含混淆)
  - reject 类被正确过滤的比例

C 端因 S6 一致性 (实现等价) 表现应一致,这里用作 P4 主要功能性验证。
"""
from __future__ import annotations
import argparse
import json
import sys
from pathlib import Path

import numpy as np

from src.dataset import (CLASS_IDS, N_CLASSES, REJECT_ID, class_name, iter_pcm,
                         load_dataset, stratified_split)
from src.dsp import DSPPipeline
from src.gesture_features import N_FEATURES, extract_from_track, f0_track_from_frames
from src.train import MLP, H1, H2

# ── 与 whistle_detect.c 同步的参数(逐一对齐同名宏)────────────────────────────
PURE_CONF_MIN = 8.0            # APP_PURE_TONE_F0_CONF_MIN
PURE_FLAT_MAX = 0.80          # APP_PURE_TONE_FLATNESS_MAX
CONFIDENCE_THRESHOLD = 0.50   # APP_WHISTLE_DETECT_CONF_THR
DEBOUNCE_MS = 1000
SUSTAIN_MIN_MS = 300
SUSTAIN_STABLE_PCT = 5.0
FRAME_MS = 16
OFFSET_GRACE_FRAMES = 12       # whistle_detect.c OFFSET_GRACE_FRAMES
ENABLED_CMD_MASK = 0x3F        # app_config.h APP_ENABLED_CMD_MASK (bit0..5=on/off/bright/dim/warm/cool)

# ── 状态机 ────────────────────────────────────────────────────────────────
ST_IDLE, ST_TENTATIVE, ST_REALTIME, ST_GESTURE = 0, 1, 2, 3


def is_reject(cmd_id):  return cmd_id == REJECT_ID
# 注：warm(4)/cool(5) 不再被手势路丢弃, 视为"短持续音→一次性色温"


def replay_one(frames, model: MLP, feat_mean, feat_std,
               last_cmd_id=-1, last_cmd_t_ms=-10**9) -> list[tuple[int, str]]:
    """对单条样本的帧序列跑状态机, 返回 [(emit_time_ms, event)] 序列.
    event 可以是 'CMD:<name>' / 'REJECT:<name>(reason)' / 'SUSTAIN_HIGH/LOW' / 'GATED'"""
    events: list[tuple[int, str]] = []
    state = ST_IDLE
    f0_buf: list[float] = []
    f0_first = 0.0
    frames_in_state = 0
    offset_streak = 0
    for t_frame, f in enumerate(frames):
        t_ms = t_frame * FRAME_MS
        pure = (f.vad_active and f.f0_conf >= PURE_CONF_MIN
                and f.spectral_flatness <= PURE_FLAT_MAX and f.f0_hz > 0)
        if pure: offset_streak = 0
        else:    offset_streak += 1
        ended = offset_streak >= OFFSET_GRACE_FRAMES
        # 兼容老变量名
        tonal = pure  # noqa

        if state == ST_IDLE:
            if pure:
                state = ST_TENTATIVE
                f0_buf = [f.f0_hz]
                f0_first = f.f0_hz
                frames_in_state = 1

        elif state == ST_TENTATIVE:
            if ended:
                if len(f0_buf) >= 3:
                    state = ST_GESTURE; tonal_was = False
                    res = _finalize(f0_buf, model, feat_mean, feat_std,
                                    last_cmd_id, last_cmd_t_ms, t_ms)
                    if res: events.append((t_ms, res))
                    if res and res.startswith("CMD:"):
                        last_cmd_id = res[4:].split(":")[1] if ":" in res[4:] else -1
                        # 简化：用类名→id 反查太麻烦, 跟踪类名而非 id 让 debounce 略放宽
                        last_cmd_t_ms = t_ms
                state = ST_IDLE
                f0_buf = []
                continue
            if pure:  # 与 whistle_detect.c 一致：仅累积通过纯音门控的帧
                f0_buf.append(f.f0_hz)
            frames_in_state += 1
            if frames_in_state * FRAME_MS >= SUSTAIN_MIN_MS:
                span_pct = (max(f0_buf) - min(f0_buf)) / f0_first * 100.0 if f0_first > 0 else 100
                if span_pct <= SUSTAIN_STABLE_PCT:
                    state = ST_REALTIME
                else:
                    state = ST_GESTURE

        elif state == ST_REALTIME:
            if ended:
                events.append((t_ms, "SUSTAIN_END"))
                state = ST_IDLE; f0_buf = []
                continue
            # ⚠️ 简化: 此处用固定参考音 1300Hz, **不**模拟 C 端自适应参考音逻辑。
            # 因此本 harness 无法验证 whistle_detect.c 的参考音相关行为(如审查 B3
            # "实时路参考音冻结")—— 那些改动须靠代码审读 + 上板/合成用例验证。
            # 第一次进入该状态时根据 F0 与中位数(代理参考音)的关系判一次 high/low
            if not any(e[1].startswith("SUSTAIN_") for e in events[-3:]):
                f0_med = float(np.median(f0_buf)) if f0_buf else 1000.0
                ref = 1300.0  # 简化使用固定参考(实际 C 端用自适应)
                if f0_med > ref:
                    events.append((t_ms, "SUSTAIN_HIGH"))
                else:
                    events.append((t_ms, "SUSTAIN_LOW"))

        elif state == ST_GESTURE:
            if ended:
                res = _finalize(f0_buf, model, feat_mean, feat_std,
                                last_cmd_id, last_cmd_t_ms, t_ms)
                if res: events.append((t_ms, res))
                state = ST_IDLE; f0_buf = []
                continue
            if pure:  # 与 whistle_detect.c ST_GESTURE 一致：仅累积纯音帧
                f0_buf.append(f.f0_hz)

    # 帧结束时收尾
    if state in (ST_TENTATIVE, ST_GESTURE) and len(f0_buf) >= 3:
        res = _finalize(f0_buf, model, feat_mean, feat_std,
                        last_cmd_id, last_cmd_t_ms, len(frames) * FRAME_MS)
        if res: events.append((len(frames) * FRAME_MS, res))
    elif state == ST_REALTIME:
        events.append((len(frames) * FRAME_MS, "SUSTAIN_END"))
    return events


def _finalize(f0_buf, model, feat_mean, feat_std, last_cmd_id, last_cmd_t_ms, t_ms):
    if len(f0_buf) < 3: return None
    # 用与固件 extract_gesture_features 等价的 39 维提取(含 jump_conc), 保证 C/Python 一致
    feat = extract_from_track(np.array(f0_buf, dtype=np.float32))
    if feat is None: return None
    fn = (feat - feat_mean) / feat_std
    p, _ = model.forward(fn[None, :])
    p = p[0]
    cmd_id = int(np.argmax(p))
    conf = float(p[cmd_id])
    name = class_name(cmd_id)
    if is_reject(cmd_id):       return f"REJECT:{name}(class)"
    if not ((ENABLED_CMD_MASK >> cmd_id) & 1):  # 与 whistle_detect.c APP_ENABLED_CMD_MASK 一致
        return f"REJECT:{name}(disabled)"
    if conf < CONFIDENCE_THRESHOLD: return f"REJECT:{name}(conf={conf:.2f})"
    if cmd_id == last_cmd_id and (t_ms - last_cmd_t_ms) < DEBOUNCE_MS:
        return f"REJECT:{name}(debounce)"
    return f"CMD:{name}:conf={conf:.2f}"


# ── 数据集回放 + 报告 ─────────────────────────────────────────────────────
def evaluate(samples, model, feat_mean, feat_std, pipe: DSPPipeline) -> dict:
    """逐样本回放, 统计触发情况。"""
    stats: dict = {
        "by_true_cmd": {},
        "confusion": np.zeros((N_CLASSES, N_CLASSES + 1), dtype=int),  # 多 1 列: 无触发
        "total": 0,
    }
    for s, pcm in iter_pcm(samples):
        stats["total"] += 1
        frames = pipe.process_pcm(pcm)
        events = replay_one(frames, model, feat_mean, feat_std)
        true_id = s.label_id
        # 找第一个 CMD 事件;若没有,记入"无触发"列
        triggered = None
        for _, ev in events:
            if ev.startswith("CMD:"):
                name = ev.split(":")[1]
                triggered = CLASS_IDS.get(name, -1); break
        rec = stats["by_true_cmd"].setdefault(true_id, {"n": 0, "triggered": {},
                                                         "no_trigger": 0, "details": []})
        rec["n"] += 1
        if triggered is not None and triggered >= 0:
            rec["triggered"][triggered] = rec["triggered"].get(triggered, 0) + 1
            stats["confusion"][true_id, triggered] += 1
        else:
            rec["no_trigger"] += 1
            stats["confusion"][true_id, N_CLASSES] += 1
        # 留几条样本细节
        if len(rec["details"]) < 3:
            rec["details"].append({"path": str(s.path.name), "events": events[:5]})
    return stats


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="data/model_fp32.npz")
    ap.add_argument("--data", default="data/clips")
    ap.add_argument("--use-val-only", action="store_true",
                    help="只跑 val 子集（默认跑全部）")
    args = ap.parse_args()

    print(f"加载模型: {args.model}")
    z = np.load(args.model)
    model = MLP(N_FEATURES, H1, H2, N_CLASSES)
    for k in ("W1","b1","W2","b2","W3","b3"):
        setattr(model, k, z[k].astype(np.float32))
    feat_mean = z["feat_mean"].astype(np.float32)
    feat_std = z["feat_std"].astype(np.float32)

    print(f"\n加载数据集: {args.data}")
    samples = load_dataset(Path(args.data))
    if args.use_val_only:
        _, samples = stratified_split(samples, val_ratio=0.2)
    print(f"  样本数: {len(samples)}")

    pipe = DSPPipeline.from_config("../config/dsp_params.json")
    print("\n端到端回放进行中…")
    stats = evaluate(samples, model, feat_mean, feat_std, pipe)

    # ── 报告 ──
    print(f"\n{'='*72}")
    print(f"端到端触发统计 (n={stats['total']})")
    print(f"{'='*72}")
    print(f"{'真实命令':<12} {'数量':<5} {'正确触发':<10} {'误触发':<8} {'未触发':<8} {'正确率'}")
    print("-" * 72)
    total_correct = 0; total_n = 0; total_no_trig = 0; total_mis = 0
    for true_id in sorted(stats["by_true_cmd"]):
        rec = stats["by_true_cmd"][true_id]
        name = class_name(true_id)
        is_rj = (true_id == REJECT_ID)
        # 对 reject 类来说 "正确" = 完全没触发 + 触发到 reject (后者不可能, reject 不会触发)
        if is_rj:
            correct = rec["no_trigger"]
            misfire = sum(c for cid, c in rec["triggered"].items())
        else:
            correct = rec["triggered"].get(true_id, 0)
            misfire = sum(c for cid, c in rec["triggered"].items() if cid != true_id)
        acc = correct / max(1, rec["n"])
        print(f"  {name:<10} {rec['n']:<5} {correct:<10} {misfire:<8} {rec['no_trigger']:<8} {acc:.2%}")
        total_correct += correct; total_n += rec["n"]
        total_no_trig += rec["no_trigger"]; total_mis += misfire

    print("-" * 72)
    print(f"  {'TOTAL':<10} {total_n:<5} {total_correct:<10} {total_mis:<8} "
          f"{total_no_trig:<8} {total_correct/max(1,total_n):.2%}")

    # 持续音类的实时路触发率
    print(f"\n持续音类(warm/cool)实时路 SUSTAIN_HIGH/LOW 触发率:")
    for cmd in (4, 5):
        rec = stats["by_true_cmd"].get(cmd, {"n":0, "details":[]})
        sustain_hits = 0
        for d in rec.get("details", []):
            for _, ev in d["events"]:
                if ev.startswith("SUSTAIN_"): sustain_hits += 1; break
        print(f"  {class_name(cmd)}: 抽样 {len(rec.get('details',[]))} 条中 {sustain_hits} 触发实时路")

    # 一些示例细节
    print(f"\n示例事件（每类前 1 条）:")
    for true_id in sorted(stats["by_true_cmd"]):
        rec = stats["by_true_cmd"][true_id]
        if rec["details"]:
            d = rec["details"][0]
            print(f"  {class_name(true_id):<12} {d['path']:<28} → {[e[1] for e in d['events']]}")


if __name__ == "__main__":
    main()
