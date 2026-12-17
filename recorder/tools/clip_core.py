"""
clip_core.py — 切片工具的「纯逻辑」核心（无 GUI 依赖）

把 WAV 读写、候选检测、反选、定长切片等纯函数集中在这里，
供 GUI 前端 tools/clip_dataset_qt.py（PySide6+pyqtgraph）复用。

只依赖 numpy + 项目 src/dsp.py，不引入任何 GUI 库。
"""
from __future__ import annotations
import sys
import wave
from dataclasses import dataclass
from pathlib import Path

import numpy as np

# 引入项目 dsp.py 做候选检测
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from src.dsp import DSPPipeline  # noqa: E402

# 命令清单（与 docs/录音数据采集指南.md §4 一致）
COMMANDS = [
    "on", "off", "bright", "dim", "warm", "cool",
    "ext_135", "ext_up_down", "ext_down_up",
    "neg_cough", "neg_ac", "neg_speech", "neg_blow", "neg_misc",
]

# 不同命令的"段间合并阈值"预设（ms）。阶梯命令音符间有短停顿，要合并；平滑滑音不需要。
MERGE_PRESETS_MS = {
    "on": 80, "off": 80,            # 平滑滑音：几乎不停
    "bright": 300, "dim": 300,      # 1-2-3 阶梯：音符间可能停 100-200ms
    "warm": 80, "cool": 80,         # 持续音
    "ext_135": 350, "ext_up_down": 350, "ext_down_up": 350,  # 大跨度阶梯
    "neg_cough": 100, "neg_ac": 100, "neg_speech": 200,
    "neg_blow": 100, "neg_misc": 100,
}

# 削顶判定阈值（16-bit 满幅 32768，留一点余量）
CLIP_THRESHOLD = 32700


@dataclass
class Segment:
    """一个候选/选中片段（样本索引）。"""
    start: int          # 含 padding 前的实际边界
    end: int


def _find_repo_root() -> Path:
    d = Path(__file__).resolve()
    for _ in range(6):
        if (d / "config" / "dsp_params.json").exists():
            return d
        d = d.parent
    raise FileNotFoundError("找不到仓库根")


def load_wav(path: Path) -> tuple[int, np.ndarray]:
    with wave.open(str(path), "rb") as w:
        if w.getframerate() != 16000 or w.getnchannels() != 1 or w.getsampwidth() != 2:
            raise ValueError(
                f"必须 16kHz/Mono/16-bit，当前 "
                f"{w.getframerate()}/{w.getnchannels()}/{w.getsampwidth()*8}bit")
        pcm = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2")
    return w.getframerate(), pcm.copy()


def save_wav(path: Path, pcm: np.ndarray, sr: int = 16000):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(sr)
        w.writeframes(pcm.astype("<i2").tobytes())


def is_clipped(clip: np.ndarray, thr: int = CLIP_THRESHOLD) -> bool:
    """该段是否削顶（削平失真）。"""
    if clip.size == 0:
        return False
    return int(np.max(np.abs(clip))) >= thr


def extract_frame_arrays(pcm: np.ndarray, pipe: DSPPipeline) -> dict:
    """跑一次 DSP（最慢的一步：逐帧 FFT），把后续筛选要用的逐帧量抽成 numpy 数组缓存。
    返回 dict: {energy, f0_conf}，长度=帧数。供 segments_from_features 反复快速筛选。

    设计动机：长录音里调音量/置信度/合并阈值时，原来每次都重跑 process_pcm（几千次 FFT，
    秒级）。把"提特征"和"按阈值切段"拆开后，调阈值只需重跑下面的纯 numpy 筛选（毫秒级）。
    """
    feats = pipe.process_pcm(pcm)
    return {
        "energy": np.array([f.energy for f in feats], dtype=np.float64),
        "f0_conf": np.array([f.f0_conf for f in feats], dtype=np.float64),
        "n_frames": len(feats),
    }


def segments_from_features(arrays: dict, pcm_len: int, sr: int, pipe: DSPPipeline,
                           merge_gap_ms: int, min_dur_ms: int = 250,
                           max_dur_ms: int = 4000,
                           vad_on: float = 0.5, f0_conf_min: float = 15.0) -> list[Segment]:
    """从缓存的逐帧数组按阈值切候选段（纯 numpy，无 FFT，毫秒级）。
    语义与 detect_candidates 完全一致，只是输入换成预提取的 arrays。
    """
    hop = pipe.hop_len
    eps = pipe.eps
    nf, rng = pipe.vad_noise_floor, pipe.vad_range

    energy = arrays["energy"]
    f0_conf = arrays["f0_conf"]
    e_db = 20.0 * np.log10(np.maximum(energy, 1e-12) + eps)
    norm = np.clip((e_db - nf) / (rng + eps), 0.0, 1.0)
    active = (norm >= vad_on) & (f0_conf >= f0_conf_min)

    # 找活跃帧的连续段
    segs_frame: list[tuple[int, int]] = []
    i = 0
    while i < len(active):
        if active[i]:
            j = i
            while j < len(active) and active[j]:
                j += 1
            segs_frame.append((i, j))
            i = j
        else:
            i += 1
    # 合并相邻短间隔
    merge_gap_frames = int(merge_gap_ms / 1000 * sr / hop)
    merged: list[tuple[int, int]] = []
    for s, e in segs_frame:
        if merged and s - merged[-1][1] <= merge_gap_frames:
            merged[-1] = (merged[-1][0], e)
        else:
            merged.append((s, e))
    # 时长过滤 + 转样本索引
    min_dur_s = int(min_dur_ms / 1000 * sr)
    max_dur_s = int(max_dur_ms / 1000 * sr)
    out: list[Segment] = []
    for s, e in merged:
        s_smp, e_smp = s * hop, e * hop + pipe.frame_len
        dur = e_smp - s_smp
        if min_dur_s <= dur <= max_dur_s:
            out.append(Segment(start=s_smp, end=min(e_smp, pcm_len)))
    return out


def detect_candidates(pcm: np.ndarray, sr: int, pipe: DSPPipeline,
                      merge_gap_ms: int, min_dur_ms: int = 250,
                      max_dur_ms: int = 4000,
                      vad_on: float = 0.5, f0_conf_min: float = 15.0) -> list[Segment]:
    """检测候选手势段（一次性版本：提特征 + 切段）。语义与旧版完全一致，
    供旧 tkinter 工具直接调用。新工具走 extract_frame_arrays + segments_from_features
    两步以便快速调阈值。
    """
    arrays = extract_frame_arrays(pcm, pipe)
    return segments_from_features(arrays, len(pcm), sr, pipe,
                                  merge_gap_ms=merge_gap_ms,
                                  min_dur_ms=min_dur_ms, max_dur_ms=max_dur_ms,
                                  vad_on=vad_on, f0_conf_min=f0_conf_min)


def invert_segments(sig_segs: list[Segment], total_samples: int, sr: int,
                    chunk_dur_s: float = 2.0,
                    edge_margin_ms: int = 200,
                    min_keep_ratio: float = 0.5) -> list[Segment]:
    """反选：取信号段之间的"静音/无信号"区间，按 chunk_dur_s 切成等长块。
    用于负样本(neg_ambient/neg_ac) 提取——你录哨音的间隙就是天然背景声。
       sig_segs:        正常检测到的信号段(将被排除)
       chunk_dur_s:     输出块长度，默认 2s（典型负样本时长）
       edge_margin_ms:  与信号段保持的最小距离，避免吃到尾音/起音
       min_keep_ratio:  尾部不足整块时，达到该比例才保留
    """
    edge = int(edge_margin_ms / 1000 * sr)
    chunk = int(chunk_dur_s * sr)
    keep_min = int(chunk * min_keep_ratio)
    sorted_segs = sorted(sig_segs, key=lambda x: x.start)
    gaps: list[tuple[int, int]] = []
    prev_end = 0
    for s in sorted_segs:
        gs, ge = prev_end + edge, s.start - edge
        if ge > gs:
            gaps.append((gs, ge))
        prev_end = s.end
    tail_start = prev_end + edge
    if total_samples - tail_start > 0:
        gaps.append((tail_start, total_samples))

    out: list[Segment] = []
    for gs, ge in gaps:
        pos = gs
        while pos + chunk <= ge:
            out.append(Segment(pos, pos + chunk))
            pos += chunk
        if ge - pos >= keep_min:
            out.append(Segment(pos, ge))
    return out


def grid_tile_segments(total_samples: int, sr: int, chunk_dur_s: float = 2.0,
                       min_keep_ratio: float = 0.5,
                       region: tuple[int, int] | None = None) -> list[Segment]:
    """定长网格：把整段（或指定 region 区间）按 chunk_dur_s 首尾相接平铺成等长块。
    不依赖任何检测——适合连续环境音 / 持续背景，要求固定 2s 这类需求。
       region: (start, end) 样本区间；None 表示整段 [0, total_samples)
    """
    lo, hi = (0, total_samples) if region is None else region
    lo = max(0, int(lo)); hi = min(total_samples, int(hi))
    chunk = int(chunk_dur_s * sr)
    keep_min = int(chunk * min_keep_ratio)
    out: list[Segment] = []
    pos = lo
    while pos + chunk <= hi:
        out.append(Segment(pos, pos + chunk))
        pos += chunk
    if hi - pos >= keep_min:
        out.append(Segment(pos, hi))
    return out


def normalize_to_fixed(sig_segs: list[Segment], total_samples: int, sr: int,
                       fixed_dur_s: float = 2.0) -> list[Segment]:
    """定长归一：先检测事件，再把每个事件段以中心为锚，统一裁/扩成恰好 fixed_dur_s。
    适合事件长度不一、但想要统一样本时长（喂定长模型）的场景。
    若事件靠近文件边缘、窗口越界，则贴边平移以保证恰好定长（除非整段都不够长）。
    """
    fixed = int(fixed_dur_s * sr)
    out: list[Segment] = []
    for seg in sorted(sig_segs, key=lambda x: x.start):
        center = (seg.start + seg.end) // 2
        start = center - fixed // 2
        end = start + fixed
        if start < 0:
            start, end = 0, min(total_samples, fixed)
        if end > total_samples:
            end = total_samples
            start = max(0, end - fixed)
        out.append(Segment(start, end))
    return out
