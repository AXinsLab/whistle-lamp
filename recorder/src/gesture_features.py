"""
gesture_features.py — 相对结构特征（spec §4.5）。
对一个完整手势的 F0 轨迹做时间归一化、减均值得"形状曲线"，再提取若干
相对维度标量（方向/跨度/变化率方差/平台数/拐点数/相邻音程能量），拼成
固定长度的特征向量供分类器输入。

特征向量 = 形状曲线 (N_TIME_POINTS=32) ⊕ 标量统计 (N_SCALARS=7) = 39 维
全部相对、绝对音高无关。换人换调成立。

C 侧 `whistle_detect.c` 已镜像，任何特征变更都必须保持两端逐字等价并重新训练。
"""
from __future__ import annotations
import math

import numpy as np

from src.dsp import DSPPipeline, FrameFeatures

N_TIME_POINTS = 32  # 时间归一化点数（与 dsp_params time_norm_points 同步）
N_SCALARS = 7
N_FEATURES = N_TIME_POINTS + N_SCALARS  # 39


def f0_track_from_frames(frames: list[FrameFeatures],
                         conf_min: float = 8.0,
                         flat_max: float = 0.80) -> np.ndarray:
    """从 dsp 帧特征中筛出"真哨音"帧的 F0 序列。
    与 whistle_detect.c 的 pure_tone_pass 阈值一致（保证 C/Python 提取的轨迹同样长度）。"""
    track = []
    for f in frames:
        if f.vad_active and f.f0_conf >= conf_min and f.spectral_flatness <= flat_max \
           and f.f0_hz > 0:
            track.append(f.f0_hz)
    return np.array(track, dtype=np.float32)


def time_normalize(track: np.ndarray, n: int = N_TIME_POINTS) -> np.ndarray:
    """重采样到固定长度（线性插值），与 C 侧 np.interp 等价递推一致。"""
    if len(track) < 2:
        return np.zeros(n, dtype=np.float32)
    xs = np.linspace(0.0, 1.0, len(track), dtype=np.float32)
    xt = np.linspace(0.0, 1.0, n, dtype=np.float32)
    return np.interp(xt, xs, track).astype(np.float32)


def shape_curve(tn: np.ndarray) -> np.ndarray:
    """形状 = 时间归一化轨迹在**半音域**减均值（spec §4.5 对数域归一化）。
    上行一个八度无论从 800Hz 还是 1500Hz 起，归一化后曲线完全相同（±12 半音）。
    这是"绝对音高无关"的真正实现 —— Hz 域减均值会让同手势在不同音区数值差 1.5x。"""
    tn_safe = np.maximum(tn.astype(np.float32), 1.0)   # 防 log(0)
    semi = 12.0 * np.log2(tn_safe)                      # F0 → 半音
    return (semi - float(np.mean(semi))).astype(np.float32)


def _semitones(f_ratio: float) -> float:
    """频率比转半音数；安全防 log(0)。"""
    return 12.0 * math.log2(max(1e-9, f_ratio))


def relative_scalars(tn: np.ndarray) -> np.ndarray:
    """前 6 维相对结构标量, **全部在半音(对数)域计算**, 绝对音高不变。
    输入 tn 是时间归一化后的 F0 (Hz)。所有量纲一致(半音/计数), 无需归一化。"""
    if len(tn) < 2 or np.max(tn) < 1e-3:
        return np.zeros(N_SCALARS, dtype=np.float32)

    # 转半音域 (相对于自身均值, 绝对音高无关)
    tn_safe = np.maximum(tn.astype(np.float32), 1.0)
    log2_tn = np.log2(tn_safe)
    semi_tn = 12.0 * (log2_tn - float(np.mean(log2_tn)))  # 半音轨迹, 均值 0
    diffs_semi = np.diff(semi_tn)                          # 半音差分序列
    N = len(semi_tn)

    # 1) 方向: 用线性回归斜率 (比端点差更稳, 抗末段抖动)
    #    slope = Σ(x-x̄)(y-ȳ) / Σ(x-x̄)²,  ȳ=0 (已减均值)
    x_idx = np.arange(N, dtype=np.float32)
    x_mean = float(np.mean(x_idx))
    num = float(np.sum((x_idx - x_mean) * semi_tn))
    den = float(np.sum((x_idx - x_mean) ** 2)) + 1e-9
    slope_semi_per_frame = num / den                       # 半音/帧
    direction = float(np.tanh(slope_semi_per_frame * 4.0))  # 4x 放大让 tanh 饱和更快

    # 2) 总跨度 (半音, 已是对数域)
    span_semi = float(np.max(semi_tn) - np.min(semi_tn))

    # 3) 半音差分方差 (无量纲, 平滑滑音低/阶梯高)
    deriv_var = float(np.var(diffs_semi))

    # 4) 平台数 (半音差 < 0.8)
    is_flat = np.abs(diffs_semi) < 0.8
    plateau_count = 0
    in_plat = False
    for v in is_flat:
        if v and not in_plat:
            plateau_count += 1; in_plat = True
        elif not v:
            in_plat = False

    # 5) 拐点数 (∧/∨ 轮廓)
    signs = np.sign(diffs_semi)
    sign_changes = int(np.sum((signs[:-1] * signs[1:]) < 0)) if len(signs) > 1 else 0

    # 6) 中段 vs 端点 (半音域, 平滑滑音≈0, ∧形>0, ∨形<0)
    mid_lo, mid_hi = N // 3, 2 * N // 3
    mid_mean = float(np.mean(semi_tn[mid_lo:mid_hi])) if mid_hi > mid_lo else 0.0
    end_mean = 0.5 * (float(semi_tn[0]) + float(semi_tn[-1]))
    mid_vs_ends = mid_mean - end_mean

    return np.array([direction, span_semi, deriv_var,
                     float(plateau_count), float(sign_changes), float(mid_vs_ends)],
                    dtype=np.float32)


def jump_concentration(tn: np.ndarray) -> float:
    """第 7 个标量：跳变集中度 = (最大 2 个半音跳变之和) / (总运动量)。
    **在时间归一化后的 32 点 tn 半音差分上计算** —— span 无关、速度无关、*帧数无关*。

    判别核心: 阶梯手势(bright/dim/ext)把音高变化集中在少数几次大跳, jump_conc 高(~0.45);
    平滑滑音(on/off)把变化摊到许多小步, jump_conc 低(~0.22)。这是"平滑 vs 阶梯"的
    *真正* span-不变判据, 弥补 deriv_var/plateau 在小跨度滑音上与阶梯混淆的缺陷。

    为何用 tn 而非原始轨迹: 原始轨迹版对帧数敏感(设备少捕获几帧→jc 虚高→滑音误判阶梯);
    tn 固定 32 点, 天然帧数无关, 训练(整文件轨迹)与设备(onset/offset 窗轨迹)分布一致。"""
    semi = 12.0 * np.log2(np.maximum(tn.astype(np.float32), 1.0))
    ad = np.abs(np.diff(semi))
    total = float(ad.sum()) + 1e-6
    k = min(2, len(ad))
    top2 = float(np.sort(ad)[::-1][:k].sum())
    return float(top2 / total)


def extract_from_track(track: np.ndarray) -> np.ndarray | None:
    """从一条 F0 轨迹(Hz)直接出 39 维特征。供 extract() 和训练期 span 增广复用。
    标量顺序: [6 个 tn 域结构标量] ⊕ [jump_conc(tn 上算)] = 7。"""
    if len(track) < 3:
        return None
    tn = time_normalize(track)
    shape = shape_curve(tn)
    scalars = relative_scalars(tn)                      # 6 维 (tn 域)
    jc = jump_concentration(tn)                         # 1 维 (tn 域, 帧数无关)
    return np.concatenate([shape, scalars, [jc]]).astype(np.float32)


def scale_track_span(track: np.ndarray, scale: float) -> np.ndarray:
    """在半音(对数)域围绕几何均值缩放 F0 轨迹的跨度, 平滑性/方向/速度结构不变。
    用于 on/off 的 span 增广: 让 span 对 on/off 不再具判别性, 逼模型转用 jump_conc(texture)。"""
    t = np.maximum(track.astype(np.float32), 1.0)
    gm = float(np.exp(np.mean(np.log(t))))
    return (gm * np.power(t / gm, scale)).astype(np.float32)


def extract(frames: list[FrameFeatures]) -> np.ndarray | None:
    """完整流水线：帧特征 → F0 轨迹 → 时归一化 → 形状曲线 + 标量 → 39 维向量。
    若轨迹太短（<3 帧）返回 None（样本无效）。"""
    return extract_from_track(f0_track_from_frames(frames))


def extract_from_pcm(pcm: np.ndarray, pipe: DSPPipeline) -> np.ndarray | None:
    return extract(pipe.process_pcm(pcm))


if __name__ == "__main__":
    # 自检：合成几条典型手势看特征值
    import sys
    sys.path.insert(0, ".")
    pipe = DSPPipeline.from_config("../config/dsp_params.json")
    sr = 16000
    t = np.arange(int(0.8 * sr)) / sr

    def synth(f0_track):
        phase = 2 * np.pi * np.cumsum(f0_track) / sr
        return (np.sin(phase) * 0.5 * 32767).astype(np.int16)

    cases = {
        "上滑 900→1500":    synth(np.linspace(900, 1500, len(t))),
        "下滑 1500→900":    synth(np.linspace(1500, 900, len(t))),
        "1-2-3 1000/1130/1260": synth(np.concatenate([
            np.full(len(t) // 3, f) for f in [1000, 1130, 1260]])[:len(t)]),
        "∧ 1000-1500-1000": synth(np.concatenate([
            np.full(len(t) // 3, f) for f in [1000, 1500, 1000]])[:len(t)]),
    }
    for name, pcm in cases.items():
        feat = extract_from_pcm(pcm, pipe)
        if feat is None:
            print(f"{name:30s}: 无有效特征"); continue
        shp, sca = feat[:N_TIME_POINTS], feat[N_TIME_POINTS:]
        print(f"{name:30s}: dir={sca[0]:+.2f} span={sca[1]:.1f}半音 "
              f"varRate={sca[2]:.2e} 平台={sca[3]:.0f} 拐点={sca[4]:.0f} 中端比={sca[5]:+.3f}")
