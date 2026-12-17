"""P1.7 verify_wav.py 单元测试"""
import struct
import math
import sys
import os
import tempfile

# 让 tests/ 内直接 import verify_wav（在 recorder/ 目录）
sys.path.insert(0, os.path.join(os.path.dirname(__file__), '..'))
from verify_wav import parse_wav


def _make_wav(sr=16000, ch=1, bits=16, duration=1.0,
              freq=1000.0, amplitude=0.5, clipped_ratio=0.0):
    """生成合成 WAV bytes"""
    n = int(sr * duration)
    samples = []
    for i in range(n):
        if i / n < clipped_ratio:
            s = 32767
        else:
            s = int(amplitude * 32767 * math.sin(2 * math.pi * freq * i / sr))
        samples.append(max(-32768, min(32767, s)))

    data = struct.pack(f'<{n}h', *samples)
    data_size = len(data)
    buf = bytearray()
    buf += b'RIFF'
    buf += struct.pack('<I', 36 + data_size)
    buf += b'WAVE'
    buf += b'fmt '
    buf += struct.pack('<I', 16)
    buf += struct.pack('<H', 1)               # PCM
    buf += struct.pack('<H', ch)
    buf += struct.pack('<I', sr)
    buf += struct.pack('<I', sr * ch * bits // 8)
    buf += struct.pack('<H', ch * bits // 8)
    buf += struct.pack('<H', bits)
    buf += b'data'
    buf += struct.pack('<I', data_size)
    buf += data
    return bytes(buf)


def _write_tmp(data: bytes):
    f = tempfile.NamedTemporaryFile(suffix='.wav', delete=False)
    f.write(data)
    f.close()
    return f.name


def test_valid_wav_passes():
    path = _write_tmp(_make_wav())
    try:
        info, err = parse_wav(path)
        assert err is None, f"Unexpected error: {err}"
        assert info['sample_rate'] == 16000
        assert info['channels'] == 1
        assert info['bits'] == 16
        assert abs(info['duration_s'] - 1.0) < 0.01
        assert info['clip_pct'] < 1.0
    finally:
        os.unlink(path)


def test_wrong_sample_rate_fails():
    path = _write_tmp(_make_wav(sr=44100))
    try:
        info, err = parse_wav(path)
        assert err is not None
        assert '44100' in err
    finally:
        os.unlink(path)


def test_stereo_fails():
    path = _write_tmp(_make_wav(ch=2))
    try:
        info, err = parse_wav(path)
        assert err is not None
        assert 'Channel' in err
    finally:
        os.unlink(path)


def test_clipped_wav_fails():
    # 50% samples at max → well above 1% threshold
    path = _write_tmp(_make_wav(clipped_ratio=0.5))
    try:
        info, err = parse_wav(path)
        assert err is not None
        assert 'Clipping' in err
    finally:
        os.unlink(path)


def test_too_short_fails():
    path = _write_tmp(_make_wav(duration=0.05))
    try:
        info, err = parse_wav(path)
        assert err is not None
        assert 'short' in err.lower()
    finally:
        os.unlink(path)
