"""
wav_to_c.py — 把 wav 转成 C int16 数组头文件（01-simulation-and-test-strategy.md §4.3）。

用于"录音回放"仿真：把一段 wav 编入固件，经 audio_source_wav 喂给与上板相同的
C 特征管线，在 QEMU/真机运行，输出与 Python 逐项对比（S6 一致性）。

用法:
    uv run python src/wav_to_c.py in.wav out.h SYM [start_sample] [n_samples]
例:
    uv run python src/wav_to_c.py rec.wav test.h S6_PCM 16000 12000
        # 取第 16000 起的 12000 个样本（0.75s@16k）
"""

import sys
import wave

import numpy as np


def wav_to_c(wav_path, out_path, sym, start=0, count=None):
    with wave.open(wav_path, "rb") as w:
        assert w.getsampwidth() == 2, "需 16-bit PCM"
        assert w.getnchannels() == 1, "需单声道"
        sr = w.getframerate()
        pcm = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2")

    start = int(start)
    if count is not None:
        pcm = pcm[start: start + int(count)]
    else:
        pcm = pcm[start:]

    with open(out_path, "w", encoding="utf-8") as f:
        f.write(f"// auto-generated from {wav_path} (samples {start}..{start+len(pcm)})\n")
        f.write("#pragma once\n#include <stdint.h>\n")
        f.write(f"#define {sym}_SR {sr}\n")
        f.write(f"#define {sym}_N  {len(pcm)}\n")
        f.write(f"static const int16_t {sym}[] = {{\n")
        for i in range(0, len(pcm), 16):
            row = ",".join(str(int(v)) for v in pcm[i:i + 16])
            f.write("  " + row + ",\n")
        f.write("};\n")
    print(f"wrote {out_path}: {len(pcm)} samples @ {sr}Hz, symbol {sym}")
    return sr, len(pcm)


if __name__ == "__main__":
    if len(sys.argv) < 4:
        print(__doc__)
        sys.exit(1)
    wav, out, sym = sys.argv[1:4]
    start = sys.argv[4] if len(sys.argv) > 4 else 0
    count = sys.argv[5] if len(sys.argv) > 5 else None
    wav_to_c(wav, out, sym, start, count)
