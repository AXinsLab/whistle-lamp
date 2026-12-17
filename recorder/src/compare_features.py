"""
compare_features.py — S6 一致性门禁：C(dsp_pipeline) vs Python(dsp.py) 逐帧逐维比对。

流程：
  1. Python 用 dsp.py 在同一 wav 段上算特征
  2. 解析 C 端（QEMU/真机串口）打印的 "S6,..." CSV 行
  3. 逐帧逐维比对，超容差则报告并以非零退出（阻塞 P4）

用法:
    uv run python src/compare_features.py <c_output.txt> <wav> <start> <count>
例:
    uv run python src/compare_features.py qemu_s6.txt \
        ../web_recorder/whistle_xxx.wav 80000 12000
"""

import sys
import wave

import numpy as np

# 在非 UTF-8 控制台（如 Windows PowerShell cp1252）下也能打印中文/Δ
try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

from src.dsp import DSPPipeline

# 各特征容差：(绝对容差, 相对容差)。满足任一即视为通过。
TOL = {
    "f0_hz":               (2.0,   0.0),   # ±2Hz（≈±1bin 的精度足够）
    "f0_conf":             (0.5,   0.05),  # 置信度 5%
    "harmonic_ratio":      (0.02,  0.05),
    "spectral_centroid_hz":(5.0,   0.02),
    "energy":              (1e-4,  0.02),
    "zcr":                 (0.01,  0.02),
    "spectral_flatness":   (0.01,  0.05),
    "f0_delta":            (2.0,   0.0),
}
FIELDS = ["f0_hz", "f0_conf", "harmonic_ratio", "spectral_centroid_hz",
          "energy", "zcr", "spectral_flatness", "f0_delta"]


def load_segment(src, start, count):
    """src 可为 .wav（取 [start:start+count]）或 wav_to_c.py 生成的 .h（直接读全数组）。
    用 .h 时 S6 测试完全自包含（无需大 wav）。"""
    if str(src).endswith(".h"):
        import re
        text = open(src, "r", encoding="utf-8").read()
        body = text[text.index("{") + 1: text.rindex("}")]
        vals = [int(x) for x in re.findall(r"-?\d+", body)]
        return np.array(vals, dtype="<i2")
    with wave.open(src, "rb") as w:
        pcm = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2")
    return pcm[int(start): int(start) + int(count)]


def parse_c_csv(path):
    """解析 C 端 S6 CSV 行 → list of dict。"""
    rows = []
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            line = line.strip()
            # 容忍 QEMU 行首日志前缀，定位到 "S6," 起始
            idx = line.find("S6,")
            if idx < 0:
                continue
            parts = line[idx:].split(",")
            if len(parts) != 11:
                continue
            try:
                rows.append({
                    "idx": int(parts[1]),
                    "f0_hz": float(parts[2]), "f0_conf": float(parts[3]),
                    "harmonic_ratio": float(parts[4]), "spectral_centroid_hz": float(parts[5]),
                    "energy": float(parts[6]), "zcr": float(parts[7]),
                    "spectral_flatness": float(parts[8]), "f0_delta": float(parts[9]),
                    "vad": int(parts[10]),
                })
            except ValueError:
                continue
    return rows


def within(field, a, b):
    abs_tol, rel_tol = TOL[field]
    d = abs(a - b)
    return d <= abs_tol or d <= rel_tol * max(abs(a), abs(b))


def _find_config():
    import os
    for p in ("config/dsp_params.json", "../config/dsp_params.json",
              "../../config/dsp_params.json"):
        if os.path.exists(p):
            return p
    raise FileNotFoundError("找不到 config/dsp_params.json")


def main(c_out, wav, start, count):
    seg = load_segment(wav, start, count)
    pipe = DSPPipeline.from_config(_find_config())
    py = pipe.process_pcm(seg)
    c = parse_c_csv(c_out)

    print(f"Python frames={len(py)}  C frames={len(c)}")
    n = min(len(py), len(c))
    if n == 0:
        print("ERROR: 无可比对帧（检查 C 输出文件是否含 S6 行）")
        return 1
    if abs(len(py) - len(c)) > 1:
        print(f"WARN: 帧数差异 {len(py)} vs {len(c)}（边界差1帧可接受）")

    fails = 0
    vad_fails = 0
    worst = {f: (0.0, -1) for f in FIELDS}
    for i in range(n):
        pf, cf = py[i], c[i]
        for field in FIELDS:
            a, b = getattr(pf, field), cf[field]
            if not within(field, a, b):
                fails += 1
                if fails <= 20:
                    print(f"  帧{i} {field}: py={a:.5f} c={b:.5f} 差={abs(a-b):.5f}")
            d = abs(a - b)
            if d > worst[field][0]:
                worst[field] = (d, i)
        if int(pf.vad_active) != cf["vad"]:
            vad_fails += 1

    print("\n各特征最大绝对差:")
    for field in FIELDS:
        d, i = worst[field]
        print(f"  {field:22s} max|Δ|={d:.6f} @帧{i}")
    print(f"\nVAD 不一致帧数: {vad_fails}/{n}")
    print(f"超容差项: {fails}")

    ok = (fails == 0 and vad_fails <= 1)  # VAD 滞回边界允许差1帧
    print("\n" + ("✅ S6 一致性通过" if ok else "❌ S6 一致性未通过"))
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) < 5:
        print(__doc__)
        sys.exit(1)
    sys.exit(main(sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])))
