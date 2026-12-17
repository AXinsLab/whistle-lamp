"""
P2.3 — dsp.py 特征管线单元测试（已知输入 → 已知输出）。

用合成信号验证每个特征的物理正确性，作为 C 实现的正确性参照。
所有阈值留足裕度，避免脆弱断言。
"""

import numpy as np
import pytest

from src.dsp import DSPPipeline

SR = 16000
CFG = "../config/dsp_params.json"


@pytest.fixture(scope="module")
def pipe():
    # 测试相对 recorder/ 运行；兼容从仓库根运行
    import os
    cfg = CFG if os.path.exists(CFG) else "config/dsp_params.json"
    return DSPPipeline.from_config(cfg)


def _sine(freq, secs=1.0, amp=0.5, sr=SR):
    t = np.arange(int(sr * secs)) / sr
    return (np.sin(2 * np.pi * freq * t) * amp * 32767).astype(np.int16)


def _mid(feats):
    """取中间帧，避开滤波器边界瞬态。"""
    return feats[len(feats) // 2]


# ── F0 基频检测 ──────────────────────────────────────────────────────────────

@pytest.mark.parametrize("freq", [800, 1000, 1500, 2000])
def test_f0_detects_pure_sine(pipe, freq):
    """纯正弦 → F0 落在频率 ±1 个 FFT bin（31.25Hz）内。"""
    m = _mid(pipe.process_pcm(_sine(freq)))
    assert abs(m.f0_hz - freq) <= pipe.bin_hz + 1, f"F0={m.f0_hz} 期望≈{freq}"


def test_f0_confidence_tone_vs_noise(pipe):
    """纯音 F0 置信度远高于白噪声（峰值/均值比）。这是'音调 vs 噪声'的核心判别。"""
    rng = np.random.default_rng(0)
    noise = (rng.standard_normal(SR) * 0.2 * 32767).clip(-32768, 32767).astype(np.int16)
    tone_conf = _mid(pipe.process_pcm(_sine(1000))).f0_conf
    noise_conf = _mid(pipe.process_pcm(noise)).f0_conf
    assert tone_conf > 20.0, f"纯音置信度应高，实际 {tone_conf}"
    assert noise_conf < 10.0, f"噪声置信度应低，实际 {noise_conf}"
    assert tone_conf > noise_conf * 5


# ── 能量 / VAD ───────────────────────────────────────────────────────────────

def test_silence_energy_and_vad_off(pipe):
    """静音 → 能量≈0，VAD 关闭。"""
    feats = pipe.process_pcm(np.zeros(SR, dtype=np.int16))
    m = _mid(feats)
    assert m.energy < 1e-3
    assert m.vad_active is False


def test_loud_tone_vad_on(pipe):
    """足够响的纯音 → VAD 开启。"""
    feats = pipe.process_pcm(_sine(1000, amp=0.5))
    assert _mid(feats).vad_active is True


# ── 谱平坦度（噪声门控用）────────────────────────────────────────────────────

def test_spectral_flatness_noise_high_tone_low(pipe):
    """白噪声谱平坦度高（>0.5），纯音极低（<0.05）。门控的关键特征。"""
    rng = np.random.default_rng(1)
    noise = (rng.standard_normal(SR) * 0.2 * 32767).clip(-32768, 32767).astype(np.int16)
    flat_noise = _mid(pipe.process_pcm(noise)).spectral_flatness
    flat_tone = _mid(pipe.process_pcm(_sine(1000))).spectral_flatness
    assert flat_noise > 0.5, f"噪声平坦度应高，实际 {flat_noise}"
    assert flat_tone < 0.05, f"纯音平坦度应低，实际 {flat_tone}"


# ── 过零率（音调 vs 摩擦噪声）────────────────────────────────────────────────

def test_zcr_sine_low_noise_high(pipe):
    """1000Hz 正弦 ZCR≈0.125（2*f/sr）；白噪声 ZCR 接近 0.5。"""
    rng = np.random.default_rng(2)
    noise = (rng.standard_normal(SR) * 0.2 * 32767).clip(-32768, 32767).astype(np.int16)
    zcr_sine = _mid(pipe.process_pcm(_sine(1000))).zcr
    zcr_noise = _mid(pipe.process_pcm(noise)).zcr
    assert zcr_sine < 0.2, f"正弦 ZCR 应低，实际 {zcr_sine}"
    assert zcr_noise > 0.4, f"噪声 ZCR 应高，实际 {zcr_noise}"


# ── 谱质心 ───────────────────────────────────────────────────────────────────

def test_spectral_centroid_tracks_frequency(pipe):
    """谱质心随主频升高而升高（低音 vs 高音）。"""
    c_low = _mid(pipe.process_pcm(_sine(800))).spectral_centroid_hz
    c_high = _mid(pipe.process_pcm(_sine(2000))).spectral_centroid_hz
    assert c_high > c_low, f"高音质心应更高: low={c_low} high={c_high}"


# ── 谐波比（哨音 vs 噪声）────────────────────────────────────────────────────

def test_harmonic_ratio_harmonic_signal_vs_noise(pipe):
    """基频主导的谐波信号，谐波比应明显高于白噪声。

    基频设在搜索区上部(1300Hz)，使谐波(2600/3900Hz)落在 F0 搜索区[600,2400]
    之外但仍在带通[500,5000]内 —— 这样 F0 必检测到基频本身（预加重不会让
    搜索区外的谐波抢走 F0），谐波能量仍计入谐波比。
    """
    sr = SR
    t = np.arange(sr) / sr
    f0 = 1300.0
    sig = 1.0 * np.sin(2 * np.pi * f0 * t) + 0.5 * np.sin(2 * np.pi * 2 * f0 * t) \
        + 0.3 * np.sin(2 * np.pi * 3 * f0 * t)
    sig = (sig / np.max(np.abs(sig)) * 0.5 * 32767).astype(np.int16)
    m = _mid(pipe.process_pcm(sig))
    rng = np.random.default_rng(3)
    noise = (rng.standard_normal(sr) * 0.2 * 32767).clip(-32768, 32767).astype(np.int16)
    hr_noise = _mid(pipe.process_pcm(noise)).harmonic_ratio
    assert abs(m.f0_hz - f0) <= 2 * pipe.bin_hz, f"F0 应≈{f0}，实际 {m.f0_hz}"
    assert m.harmonic_ratio > 0.05, f"谐波信号谐波比应明显>0，实际 {m.harmonic_ratio}"
    assert m.harmonic_ratio > hr_noise, f"谐波信号谐波比应高于噪声: {m.harmonic_ratio} vs {hr_noise}"


# ── F0 变化率（扫频 vs 稳定）────────────────────────────────────────────────

def test_f0_delta_chirp_vs_steady(pipe):
    """扫频信号相邻帧 F0 变化（delta≠0）；稳定音 delta≈0。"""
    # 稳定音
    steady = pipe.process_pcm(_sine(1000))
    deltas_steady = [abs(f.f0_delta) for f in steady if f.vad_active]
    assert np.mean(deltas_steady) < pipe.bin_hz, "稳定音 F0 变化应很小"
    # 线性扫频 800→2000Hz
    sr = SR
    t = np.arange(sr) / sr
    f_inst = 800 + (2000 - 800) * t
    phase = 2 * np.pi * np.cumsum(f_inst) / sr
    chirp = (np.sin(phase) * 0.5 * 32767).astype(np.int16)
    cf = pipe.process_pcm(chirp)
    deltas_chirp = [abs(f.f0_delta) for f in cf if f.vad_active]
    assert np.mean(deltas_chirp) > np.mean(deltas_steady), "扫频 F0 变化应大于稳定音"
