"""
dataset.py — P4 训练数据集加载与切分。
解析 <cmd>_<user>_<seq>.wav 命名，按用户分层做 train/val 切分（避免同用户跨集泄漏）。
负样本（neg_*）当前合并为单一 'reject' 类（见 docs/sdd/PRODUCT_SPEC.md）。
"""
from __future__ import annotations
import re
import wave
from dataclasses import dataclass
from pathlib import Path
from typing import Iterator

import numpy as np

# 类别 ID 映射（与 spec §4.8 命令体系一致；扩展类暂无数据但保留 ID 位置）
CLASS_IDS = {
    "on":          0,
    "off":         1,
    "bright":      2,
    "dim":         3,
    "warm":        4,
    "cool":        5,
    "ext_135":     6,
    "ext_up_down": 7,
    "ext_down_up": 8,
    "reject":      9,
}
N_CLASSES = len(CLASS_IDS)
REJECT_ID = CLASS_IDS["reject"]
NEG_PREFIXES = ("neg_",)  # 所有 neg_* → reject（精简范围）

NAME_RE = re.compile(r"^(?P<cmd>[a-z][a-z0-9_]*)_(?P<user>[a-zA-Z0-9]+)_(?P<seq>\d+)\.wav$")


@dataclass
class Sample:
    path: Path
    cmd: str          # 原始命令标签（neg_* 保留以便统计）
    user: str
    seq: int
    label_id: int     # 训练用，neg_* 折叠到 reject_id

    def load_pcm(self) -> np.ndarray:
        with wave.open(str(self.path), "rb") as w:
            assert w.getframerate() == 16000 and w.getnchannels() == 1 and w.getsampwidth() == 2
            return np.frombuffer(w.readframes(w.getnframes()), dtype="<i2")


def parse_filename(path: Path) -> tuple[str, str, int] | None:
    m = NAME_RE.match(path.name)
    if not m:
        return None
    return m.group("cmd"), m.group("user"), int(m.group("seq"))


def label_for(cmd: str) -> int | None:
    """命令 → label_id；neg_* 统一映射到 reject（精简版决策）。"""
    if cmd.startswith(NEG_PREFIXES):
        return REJECT_ID
    return CLASS_IDS.get(cmd)


def load_dataset(root: Path, exclude_cmds: set[str] | None = None) -> list[Sample]:
    """递归扫所有 wav，按命名解析。父目录名也接受作为 cmd（向后兼容）。
    exclude_cmds: 跳过指定命令（默认排除 neg_misc，因为反选静音段不代表真负样本，
                  会让模型把 reject 当垃圾桶,任何分布外样本归 reject —— 这是 P4 demo 痛点根因）。"""
    if exclude_cmds is None:
        exclude_cmds = {"neg_misc"}
    samples: list[Sample] = []
    for p in sorted(root.rglob("*.wav")):
        parsed = parse_filename(p)
        if parsed is None:
            continue
        cmd, user, seq = parsed
        if cmd in exclude_cmds:
            continue
        lid = label_for(cmd)
        if lid is None:
            continue
        samples.append(Sample(p, cmd, user, seq, lid))
    return samples


def subsample_class(samples: list[Sample], label_id: int, max_n: int,
                    seed: int = 0) -> list[Sample]:
    """对某一类下采样到 max_n 条; 类别极不平衡时用 (e.g. reject 远多于其他)。"""
    rng = np.random.default_rng(seed)
    of_class = [s for s in samples if s.label_id == label_id]
    others   = [s for s in samples if s.label_id != label_id]
    if len(of_class) <= max_n:
        return samples
    idx = rng.permutation(len(of_class))[:max_n]
    return others + [of_class[i] for i in idx]


def stratified_split(samples: list[Sample], val_ratio: float = 0.2,
                     seed: int = 0) -> tuple[list[Sample], list[Sample]]:
    """按 (label_id, user) 分层切分；每个 (类, 用户) 组按比例切分，避免类别失衡。
    单用户数据集时退化为按类别随机切分。"""
    rng = np.random.default_rng(seed)
    by_strata: dict[tuple[int, str], list[Sample]] = {}
    for s in samples:
        by_strata.setdefault((s.label_id, s.user), []).append(s)
    train, val = [], []
    for key, lst in by_strata.items():
        idx = np.arange(len(lst))
        rng.shuffle(idx)
        n_val = max(1, int(round(len(lst) * val_ratio))) if len(lst) > 1 else 0
        val_idx = set(idx[:n_val].tolist())
        for i, s in enumerate(lst):
            (val if i in val_idx else train).append(s)
    return train, val


def class_counts(samples: list[Sample]) -> dict[int, int]:
    out: dict[int, int] = {}
    for s in samples:
        out[s.label_id] = out.get(s.label_id, 0) + 1
    return out


def cmd_counts(samples: list[Sample]) -> dict[str, int]:
    out: dict[str, int] = {}
    for s in samples:
        out[s.cmd] = out.get(s.cmd, 0) + 1
    return out


def iter_pcm(samples: list[Sample]) -> Iterator[tuple[Sample, np.ndarray]]:
    """惰性加载 wav，避免一次性占内存。"""
    for s in samples:
        try:
            yield s, s.load_pcm()
        except Exception as e:
            print(f"WARN 跳过 {s.path}: {e}")


def class_name(label_id: int) -> str:
    for k, v in CLASS_IDS.items():
        if v == label_id:
            return k
    return f"?{label_id}"


if __name__ == "__main__":
    import sys
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("data/clips")
    samples = load_dataset(root)
    print(f"总样本: {len(samples)}")
    print("按命令统计:", cmd_counts(samples))
    train, val = stratified_split(samples)
    print(f"train: {len(train)}  val: {len(val)}")
    print("train 类别分布:", {class_name(k): v for k, v in class_counts(train).items()})
    print("val   类别分布:", {class_name(k): v for k, v in class_counts(val).items()})
