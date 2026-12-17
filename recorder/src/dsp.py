"""
dsp.py — Python 镜像：与 C 侧 dsp_pipeline 精确一致的特征提取管线

设计原则：
  - 所有参数从 config/dsp_params.json 读取，不写死任何数值
  - 浮点精度显式使用 float32（匹配 C 的 float）
  - 8 维特征定义与 C 实现对应（见 docs/sdd/PRODUCT_SPEC.md 与 DECISIONS.md）
  - 带通用 RBJ Audio EQ cookbook biquad（与 esp-dsp dsps_biquad_gen_lpf/hpf_f32
    逐字一致），滤波递推与 dsps_biquad_f32 的 Direct Form II 完全相同 —— 这是
    C/Python 特征一致性(S6)的前提：scipy.butter(双线性)≠RBJ，必须两端同公式。
  - Hann 窗用 0.5*(1-cos(2πn/(N-1)))，与 numpy.hanning 及 dsps_wind_hann_f32 一致。

用法：
    from src.dsp import DSPPipeline
    pipeline = DSPPipeline.from_config("config/dsp_params.json")
    features = pipeline.process_wav("recording.wav")
    # features: list of FrameFeatures（每帧一个）
"""

from __future__ import annotations

import json
import math
import wave
from dataclasses import dataclass, field
from pathlib import Path
from typing import List, Optional

import numpy as np


# ── RBJ biquad 系数生成（与 esp-dsp dsps_biquad_gen_*_f32 逐字一致）──────────────
# f = 归一化频率 = cutoff_hz / sample_rate_hz；返回 [b0,b1,b2,a1,a2]（已除 a0）

def _rbj_lpf(f: float, q: float) -> np.ndarray:
    w0 = 2.0 * math.pi * f
    c = math.cos(w0); s = math.sin(w0)
    alpha = s / (2.0 * q)
    b0 = (1 - c) / 2; b1 = 1 - c; b2 = (1 - c) / 2
    a0 = 1 + alpha;   a1 = -2 * c; a2 = 1 - alpha
    return np.array([b0/a0, b1/a0, b2/a0, a1/a0, a2/a0], dtype=np.float32)

def _rbj_hpf(f: float, q: float) -> np.ndarray:
    w0 = 2.0 * math.pi * f
    c = math.cos(w0); s = math.sin(w0)
    alpha = s / (2.0 * q)
    b0 = (1 + c) / 2; b1 = -(1 + c); b2 = (1 + c) / 2
    a0 = 1 + alpha;   a1 = -2 * c;  a2 = 1 - alpha
    return np.array([b0/a0, b1/a0, b2/a0, a1/a0, a2/a0], dtype=np.float32)

def _biquad_df2(x: np.ndarray, coef: np.ndarray) -> np.ndarray:
    """Direct Form II，与 esp-dsp dsps_biquad_f32_ansi 递推逐字一致：
       d0 = x - a1*w0 - a2*w1; y = b0*d0 + b1*w0 + b2*w1; w1=w0; w0=d0。"""
    b0, b1, b2, a1, a2 = (float(v) for v in coef)
    out = np.empty_like(x, dtype=np.float32)
    w0 = 0.0; w1 = 0.0
    for i in range(len(x)):
        d0 = float(x[i]) - a1 * w0 - a2 * w1
        out[i] = b0 * d0 + b1 * w0 + b2 * w1
        w1 = w0; w0 = d0
    return out


# ── 特征结构体 ────────────────────────────────────────────────────────────────

@dataclass
class FrameFeatures:
    f0_hz: float = 0.0            # 基频 Hz
    f0_conf: float = 0.0          # F0 置信度（峰值/均值比）
    harmonic_ratio: float = 0.0   # 前3谐波能量占总能量比
    spectral_centroid_hz: float = 0.0  # 谱质心 Hz
    energy: float = 0.0           # 帧 RMS 能量
    zcr: float = 0.0              # 过零率 [0,1]
    spectral_flatness: float = 0.0  # 谱平坦度 [0,1]
    f0_delta: float = 0.0         # F0 变化率 Hz/帧
    vad_active: bool = False       # VAD 状态


# ── DSP 管线 ──────────────────────────────────────────────────────────────────

class DSPPipeline:
    """
    C 侧 dsp_pipeline 的精确 Python 镜像。

    处理链：
      int16 PCM → 带通（HPF+LPF 各 2 阶 Butterworth）→ 预加重
        → 分帧（512, hop 256）→ Hann 窗 → rfft → 8 维特征 → VAD
    """

    def __init__(self, params: dict):
        sr = int(params["sample_rate_hz"])
        self.sr = sr
        self.frame_len = int(params["frame_len"])      # 512
        self.hop_len   = int(params["hop_len"])        # 256
        self.alpha     = float(params["preemphasis_alpha"])  # 0.97

        bp_low  = float(params["bandpass_low_hz"])     # 500
        bp_high = float(params["bandpass_high_hz"])    # 5000
        self.f0_low  = float(params["f0_search_low_hz"])   # 600
        self.f0_high = float(params["f0_search_high_hz"])  # 2400
        self.eps = float(params.get("feature_eps", 1e-9))

        vad_on  = float(params["vad_on_threshold"])
        vad_off = float(params["vad_off_threshold"])
        self.vad_noise_floor = float(params.get("vad_noise_floor_db", -60.0))
        self.vad_range       = float(params.get("vad_dynamic_range_db", 40.0))
        self.vad_on_thr  = vad_on
        self.vad_off_thr = vad_off

        q = float(params.get("bandpass_q_factor", 0.7071))
        # 带通 = HPF(bp_low) 级联 LPF(bp_high)，各 2 阶 RBJ biquad（Q=0.7071）
        # 系数生成与滤波递推都与 esp-dsp 逐字一致（见模块顶部 _rbj_*/_biquad_df2）
        self.hpf_coef = _rbj_hpf(bp_low / sr, q)
        self.lpf_coef = _rbj_lpf(bp_high / sr, q)

        # 预计算 Hann 窗（与 C 的 dsps_wind_hann_f32 完全相同：hann[n] = 0.5*(1-cos(2π*n/(N-1)))）
        self.hann = np.hanning(self.frame_len).astype(np.float32)

        # FFT 频率分辨率
        self.bin_hz  = float(sr) / self.frame_len   # 31.25 Hz/bin @ 16kHz/512
        self.n_bins  = self.frame_len // 2 + 1       # 257 unique bins

        # 频率边界 bin 索引
        self.f0_low_bin  = int(math.ceil(self.f0_low  / self.bin_hz))   # 20
        self.f0_high_bin = int(math.floor(self.f0_high / self.bin_hz))  # 76
        self.bp_high_bin = int(math.floor(bp_high / self.bin_hz))       # 160

    @classmethod
    def from_config(cls, config_path: str | Path) -> "DSPPipeline":
        with open(config_path, "r", encoding="utf-8") as f:
            return cls(json.load(f))

    # ── 公开接口 ────────────────────────────────────────────────────────────────

    def process_wav(self, wav_path: str | Path) -> List[FrameFeatures]:
        """从 WAV 文件读取 PCM，返回每帧特征列表。"""
        pcm = self._load_wav(wav_path)
        return self.process_pcm(pcm)

    def process_pcm(self, pcm: np.ndarray) -> List[FrameFeatures]:
        """
        从 int16 PCM 数组处理，返回特征列表。
        pcm: 1-D array, dtype=int16 或 float32（已归一化到 [-1,1]）。
        """
        if pcm.dtype == np.int16:
            sig = pcm.astype(np.float32) / 32768.0
        else:
            sig = pcm.astype(np.float32)

        # 1. 带通滤波（保持状态，模拟 C 的在线处理）
        sig = self._bandpass(sig)

        # 2. 预加重（y[n] = x[n] - α*x[n-1]）
        sig = self._preemphasis(sig)

        # 3. 分帧 + 特征提取
        features = []
        vad_active = False
        prev_f0 = 0.0
        n = len(sig)
        pos = 0

        while pos + self.frame_len <= n:
            frame = sig[pos: pos + self.frame_len]

            # 原始帧能量（windowing 之前，用于 VAD/能量特征，与 C 一致）
            energy_rms = float(np.sqrt(np.mean(frame ** 2) + self.eps))

            # ZCR（时域，framing 之前 = 当前帧原始信号）
            zcr = float(np.sum(np.abs(np.diff(np.sign(frame)))) / (2 * (self.frame_len - 1)))

            # Hann 窗
            windowed = frame * self.hann

            # FFT（只取正频率部分）
            spectrum = np.fft.rfft(windowed, n=self.frame_len)
            mag = np.abs(spectrum).astype(np.float32)  # 257 个 bin

            # 8 维特征
            f0_hz, f0_conf = self._compute_f0(mag)
            h_ratio = self._harmonic_ratio(mag, f0_hz)
            centroid = self._spectral_centroid(mag)
            flatness = self._spectral_flatness(mag)
            f0_delta = f0_hz - prev_f0

            # VAD 滞回
            energy_db = 20.0 * math.log10(energy_rms + self.eps)
            norm_energy = (energy_db - self.vad_noise_floor) / (self.vad_range + self.eps)
            norm_energy = max(0.0, min(1.0, norm_energy))
            if not vad_active and norm_energy > self.vad_on_thr:
                vad_active = True
            elif vad_active and norm_energy < self.vad_off_thr:
                vad_active = False

            features.append(FrameFeatures(
                f0_hz=f0_hz,
                f0_conf=float(f0_conf),
                harmonic_ratio=float(h_ratio),
                spectral_centroid_hz=float(centroid),
                energy=float(energy_rms),
                zcr=float(zcr),
                spectral_flatness=float(flatness),
                f0_delta=float(f0_delta),
                vad_active=vad_active,
            ))
            prev_f0 = f0_hz
            pos += self.hop_len

        return features

    # ── 各特征计算（单帧，供单独测试）──────────────────────────────────────────

    def compute_frame_features(self, frame_int16: np.ndarray) -> FrameFeatures:
        """处理单帧（frame_len 个 int16 样本），返回特征。仅用于单元测试。
        注意：不含滤波（已滤波的帧直接传入）。"""
        frame = frame_int16.astype(np.float32) / 32768.0
        energy_rms = float(np.sqrt(np.mean(frame ** 2) + self.eps))
        zcr = float(np.sum(np.abs(np.diff(np.sign(frame)))) / (2 * (self.frame_len - 1)))
        windowed = frame * self.hann
        mag = np.abs(np.fft.rfft(windowed, n=self.frame_len)).astype(np.float32)
        f0_hz, f0_conf = self._compute_f0(mag)
        h_ratio = self._harmonic_ratio(mag, f0_hz)
        centroid = self._spectral_centroid(mag)
        flatness = self._spectral_flatness(mag)
        return FrameFeatures(
            f0_hz=f0_hz, f0_conf=float(f0_conf),
            harmonic_ratio=float(h_ratio),
            spectral_centroid_hz=float(centroid),
            energy=float(energy_rms), zcr=float(zcr),
            spectral_flatness=float(flatness), f0_delta=0.0,
        )

    # ── 私有方法 ────────────────────────────────────────────────────────────────

    def _load_wav(self, path: str | Path) -> np.ndarray:
        with wave.open(str(path), "rb") as w:
            assert w.getsampwidth() == 2, "期望 16-bit PCM"
            assert w.getnchannels() == 1, "期望单声道"
            raw = w.readframes(w.getnframes())
        return np.frombuffer(raw, dtype="<i2")

    def _bandpass(self, sig: np.ndarray) -> np.ndarray:
        """级联 HPF(500Hz) → LPF(5000Hz)，零初始状态，与 C 的两个 dsps_biquad 级联一致。"""
        out_hp = _biquad_df2(sig.astype(np.float32), self.hpf_coef)
        return _biquad_df2(out_hp, self.lpf_coef)

    def _preemphasis(self, sig: np.ndarray) -> np.ndarray:
        """y[n] = x[n] - α * x[n-1]，与 C 的逐样本实现等价。"""
        out = np.empty_like(sig)
        out[0] = sig[0]
        out[1:] = sig[1:] - self.alpha * sig[:-1]
        return out

    def _compute_f0(self, mag: np.ndarray):
        """在 f0_low..f0_high bin 内找幅度峰值，返回 (f0_hz, confidence)。"""
        lo, hi = self.f0_low_bin, self.f0_high_bin + 1
        hi = min(hi, len(mag))
        if lo >= hi:
            return 0.0, 0.0
        sub = mag[lo:hi]
        peak_idx = int(np.argmax(sub))
        peak_val = float(sub[peak_idx])
        mean_val = float(np.mean(mag[1:]) + self.eps)
        f0 = (lo + peak_idx) * self.bin_hz
        conf = peak_val / mean_val
        return float(f0), float(conf)

    def _harmonic_ratio(self, mag: np.ndarray, f0_hz: float) -> float:
        """前3谐波（2*F0, 3*F0）能量 / 带内总能量。"""
        if f0_hz < self.eps:
            return 0.0
        total = float(np.sum(mag[1: self.bp_high_bin + 1] ** 2) + self.eps)
        harm_energy = 0.0
        for k in (2, 3):
            bin_k = int(round(k * f0_hz / self.bin_hz))
            lo = max(1, bin_k - 1)
            hi = min(self.bp_high_bin, bin_k + 1) + 1
            if lo < hi:
                harm_energy += float(np.sum(mag[lo:hi] ** 2))
        return float(harm_energy / total)

    def _spectral_centroid(self, mag: np.ndarray) -> float:
        """谱质心 Hz = Σ(k * |X[k]|) * bin_hz / Σ(|X[k]|)。"""
        bins = np.arange(1, min(self.bp_high_bin + 1, len(mag)))
        weights = mag[bins]
        denom = float(np.sum(weights) + self.eps)
        return float(np.sum(bins * weights) * self.bin_hz / denom)

    def _spectral_flatness(self, mag: np.ndarray) -> float:
        """谱平坦度 = exp(mean(log(|X|))) / mean(|X|)，衡量信号是否为宽带噪声。"""
        m = mag[1: self.bp_high_bin + 1].astype(np.float64) + self.eps
        geo_mean = float(np.exp(np.mean(np.log(m))))
        ari_mean = float(np.mean(m) + self.eps)
        return float(min(1.0, geo_mean / ari_mean))
