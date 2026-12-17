"""
WAV 文件校验脚本（P1.7）
用法: uv run python verify_wav.py <path/to/file.wav>
退出码 0=通过，1=失败
"""
import sys
import struct
import math


EXPECTED_SR    = 16000
EXPECTED_CH    = 1
EXPECTED_BITS  = 16
CLIP_THRESHOLD = 0.99    # 样本绝对值 / 32768 超过此值视为削顶
CLIP_MAX_PCT   = 0.01    # 允许最多 1% 削顶样本
MIN_DURATION   = 0.1     # 最短 0.1 秒（防止空文件）


def parse_wav(path: str):
    with open(path, 'rb') as f:
        raw = f.read()

    def u32le(off): return struct.unpack_from('<I', raw, off)[0]
    def u16le(off): return struct.unpack_from('<H', raw, off)[0]
    def tag(off):   return raw[off:off+4].decode('ascii', errors='replace')

    if tag(0) != 'RIFF' or tag(8) != 'WAVE':
        return None, "Not a RIFF/WAVE file"

    # Find fmt  and data chunks
    off = 12
    fmt_off = data_off = data_size = None
    while off + 8 <= len(raw):
        cid  = tag(off)
        csz  = u32le(off + 4)
        if cid == 'fmt ':
            fmt_off = off + 8
        elif cid == 'data':
            data_off  = off + 8
            data_size = csz
        off += 8 + csz + (csz & 1)

    if fmt_off is None or data_off is None:
        return None, "Missing fmt or data chunk"

    audio_fmt  = u16le(fmt_off)
    channels   = u16le(fmt_off + 2)
    sample_rate= u32le(fmt_off + 4)
    bits       = u16le(fmt_off + 14)

    if audio_fmt != 1:
        return None, f"Not PCM (audio_format={audio_fmt})"
    if channels != EXPECTED_CH:
        return None, f"Channels={channels}, expected {EXPECTED_CH}"
    if sample_rate != EXPECTED_SR:
        return None, f"Sample rate={sample_rate}, expected {EXPECTED_SR}"
    if bits != EXPECTED_BITS:
        return None, f"Bits={bits}, expected {EXPECTED_BITS}"

    n_samples = data_size // 2
    samples   = struct.unpack_from(f'<{n_samples}h', raw, data_off)
    duration  = n_samples / sample_rate

    if duration < MIN_DURATION:
        return None, f"Too short: {duration:.3f}s"

    # Clip check
    clipped = sum(1 for s in samples if abs(s) >= int(CLIP_THRESHOLD * 32768))
    clip_pct = clipped / max(n_samples, 1)
    if clip_pct > CLIP_MAX_PCT:
        return None, f"Clipping: {clip_pct*100:.1f}% samples clipped (max {CLIP_MAX_PCT*100:.0f}%)"

    # RMS
    rms = math.sqrt(sum(s*s for s in samples) / n_samples) / 32768.0

    return {
        'sample_rate': sample_rate,
        'channels':    channels,
        'bits':        bits,
        'duration_s':  duration,
        'n_samples':   n_samples,
        'clip_pct':    clip_pct * 100,
        'rms':         rms,
    }, None


def main():
    if len(sys.argv) < 2:
        print("Usage: python verify_wav.py <file.wav>")
        sys.exit(1)

    path = sys.argv[1]
    info, err = parse_wav(path)
    if err:
        print(f"FAIL: {err}")
        sys.exit(1)

    print(f"PASS")
    print(f"  sample_rate : {info['sample_rate']} Hz")
    print(f"  channels    : {info['channels']}")
    print(f"  bits        : {info['bits']}")
    print(f"  duration    : {info['duration_s']:.3f} s  ({info['n_samples']} samples)")
    print(f"  clipping    : {info['clip_pct']:.2f}%")
    print(f"  RMS         : {info['rms']:.4f}")


if __name__ == '__main__':
    main()
