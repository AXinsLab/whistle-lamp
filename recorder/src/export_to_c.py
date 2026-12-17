"""
export_to_c.py — 将训练好的 fp32 MLP 量化为 INT8 并导出 C 头文件。
量化方案: 对称 per-tensor scale, 输入/权重/激活均 INT8。
导出: driver_fw/components/whistle_model/include/model_data.h (静态 const 数组)

量化数学（fp32 = q * scale, 对称无 zero_point，便于 C 端实现简化）：
  q_w = round( w / scale_w ),  scale_w = max(|w|) / 127
  q_x = round( x / scale_x ),  scale_x = max(|x|over_train) / 127
  累加器 INT32:  acc = Σ q_w * q_x          (实际 fp32 ≈ acc * scale_w * scale_x)

每层输出 = ReLU(acc * scale_w * scale_x + b)，重量化到下一层输入尺度。
最后 logits 直接 argmax（不需软 max for分类）。
"""
from __future__ import annotations
import argparse
import sys
from pathlib import Path

import numpy as np

from src.dataset import N_CLASSES
from src.dataset import iter_pcm, load_dataset, stratified_split
from src.dsp import DSPPipeline
from src.gesture_features import N_FEATURES, extract_from_pcm
from src.train import MLP, featurize_dataset, H1, H2


def sym_quant(x: np.ndarray) -> tuple[np.ndarray, float]:
    """对称 INT8 量化: 返回 (int8 数组, scale)。scale = max(|x|)/127。"""
    amax = float(np.max(np.abs(x)))
    if amax < 1e-9:
        return np.zeros(x.shape, dtype=np.int8), 1.0
    scale = amax / 127.0
    q = np.clip(np.round(x / scale), -127, 127).astype(np.int8)
    return q, scale


def calibrate_activation_scale(model: MLP, X_calib: np.ndarray) -> tuple[float, float]:
    """前向跑校准集，统计每层激活的绝对最大值 → scale。"""
    z1 = X_calib @ model.W1 + model.b1; a1 = np.maximum(z1, 0)
    z2 = a1 @ model.W2 + model.b2; a2 = np.maximum(z2, 0)
    amax_a1 = float(np.max(np.abs(a1)))
    amax_a2 = float(np.max(np.abs(a2)))
    return amax_a1 / 127.0, amax_a2 / 127.0


def emit_c_array(name: str, arr: np.ndarray, ctype: str = "int8_t") -> str:
    """生成 C 数组定义字符串。
    int8/整型权重按整数输出; float 数组(如 feat_mean/feat_std/bias)必须保留浮点精度,
    否则 int(v) 会把 |v|<1 的标准化参数截断为 0 → 设备端 (x-mean)/std 除零 → 输入饱和成
    垃圾 → MLP 误判(on→bright)。这是 P4 端到端在板上失灵的真凶。"""
    flat = arr.flatten()
    is_float = ("float" in ctype) or ("double" in ctype)
    per_row = 8 if is_float else 16
    lines = [f"static const {ctype} {name}[{len(flat)}] = {{"]
    for i in range(0, len(flat), per_row):
        if is_float:
            row = ", ".join(f"{float(v):.8g}f" for v in flat[i:i+per_row])
        else:
            row = ", ".join(f"{int(v):>4d}" for v in flat[i:i+per_row])
        lines.append(f"  {row},")
    lines.append("};")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="data/model_fp32.npz")
    ap.add_argument("--data", default="data/clips")
    ap.add_argument("--out", default="../driver_fw/components/whistle_model/include/model_data.h")
    args = ap.parse_args()

    print(f"加载模型: {args.model}")
    z = np.load(args.model)
    model = MLP(N_FEATURES, H1, H2, N_CLASSES)
    for k in ("W1","b1","W2","b2","W3","b3"):
        setattr(model, k, z[k].astype(np.float32))
    feat_mean = z["feat_mean"].astype(np.float32)
    feat_std = z["feat_std"].astype(np.float32)
    print(f"  feat_mean: shape={feat_mean.shape}, range [{feat_mean.min():.3f}, {feat_mean.max():.3f}]")
    print(f"  feat_std:  shape={feat_std.shape},  range [{feat_std.min():.3f}, {feat_std.max():.3f}]")

    # 准备校准数据（用训练集前向走一次取激活范围）
    print(f"\n准备校准数据…")
    samples = load_dataset(Path(args.data))
    train_s, _ = stratified_split(samples, val_ratio=0.2)
    pipe = DSPPipeline.from_config("../config/dsp_params.json")
    X_tr, y_tr, _ = featurize_dataset(train_s, pipe)
    X_tr_n = (X_tr - feat_mean) / feat_std
    print(f"  校准集 {len(X_tr_n)} 条")

    # 量化各层权重 + bias 用 fp32 保留(尺度差异大，bias量化误差不值)
    qW1, sW1 = sym_quant(model.W1)
    qW2, sW2 = sym_quant(model.W2)
    qW3, sW3 = sym_quant(model.W3)
    # 输入尺度
    amax_x = float(np.max(np.abs(X_tr_n)))
    sX = amax_x / 127.0
    # 隐藏层激活尺度
    sA1, sA2 = calibrate_activation_scale(model, X_tr_n)
    print(f"\n量化尺度:")
    print(f"  s_input={sX:.4f}  s_W1={sW1:.4f}  s_A1={sA1:.4f}  s_W2={sW2:.4f}"
          f"  s_A2={sA2:.4f}  s_W3={sW3:.4f}")

    # 量化精度自检：fp32 vs INT8 推理
    def int8_forward(X_n: np.ndarray) -> np.ndarray:
        N = X_n.shape[0]
        out_lbl = np.empty(N, dtype=np.int64)
        for i in range(N):
            qx = np.clip(np.round(X_n[i] / sX), -127, 127).astype(np.int32)
            # Layer1: acc[H1] = Σ qW1 * qx; 实际值 ≈ acc * sX * sW1
            acc1 = qW1.astype(np.int32).T @ qx + np.round(model.b1 / (sX * sW1)).astype(np.int32)
            a1_f = np.maximum(acc1.astype(np.float32) * (sX * sW1), 0)
            qa1 = np.clip(np.round(a1_f / sA1), -127, 127).astype(np.int32)
            # Layer2
            acc2 = qW2.astype(np.int32).T @ qa1 + np.round(model.b2 / (sA1 * sW2)).astype(np.int32)
            a2_f = np.maximum(acc2.astype(np.float32) * (sA1 * sW2), 0)
            qa2 = np.clip(np.round(a2_f / sA2), -127, 127).astype(np.int32)
            # Layer3 (输出 logits，无 ReLU，无再量化)
            acc3 = qW3.astype(np.int32).T @ qa2 + np.round(model.b3 / (sA2 * sW3)).astype(np.int32)
            logits = acc3.astype(np.float32) * (sA2 * sW3)
            out_lbl[i] = int(np.argmax(logits))
        return out_lbl

    fp32_pred = model.predict(X_tr_n)
    int8_pred = int8_forward(X_tr_n)
    agree = (fp32_pred == int8_pred).mean()
    fp32_acc = (fp32_pred == y_tr).mean()
    int8_acc = (int8_pred == y_tr).mean()
    print(f"\n量化精度自检 (train set):")
    print(f"  fp32 准确率: {fp32_acc:.2%}")
    print(f"  INT8 准确率: {int8_acc:.2%}")
    print(f"  fp32 vs INT8 一致率: {agree:.2%}")

    # 生成 C 头文件
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    lines = []
    lines.append("// auto-generated by recorder/src/export_to_c.py")
    lines.append(f"// model: 38 -> {H1} -> {H2} -> {N_CLASSES}  (INT8 对称量化)")
    lines.append(f"// fp32 acc={fp32_acc:.4f}  INT8 acc={int8_acc:.4f}  agree={agree:.4f}")
    lines.append("#pragma once")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append(f"#define MODEL_N_IN     {N_FEATURES}")
    lines.append(f"#define MODEL_N_H1     {H1}")
    lines.append(f"#define MODEL_N_H2     {H2}")
    lines.append(f"#define MODEL_N_OUT    {N_CLASSES}")
    lines.append("")
    lines.append(f"// 输入归一化: x_normalized = (x - feat_mean) / feat_std (fp32)")
    lines.append(emit_c_array("MODEL_FEAT_MEAN", feat_mean, "float"))
    lines.append("")
    lines.append(emit_c_array("MODEL_FEAT_STD", feat_std, "float"))
    lines.append("")
    lines.append("// 量化尺度（再量化 = scale 链相乘）")
    lines.append(f"static const float MODEL_SCALE_X  = {sX:.8f}f;")
    lines.append(f"static const float MODEL_SCALE_W1 = {sW1:.8f}f;")
    lines.append(f"static const float MODEL_SCALE_A1 = {sA1:.8f}f;")
    lines.append(f"static const float MODEL_SCALE_W2 = {sW2:.8f}f;")
    lines.append(f"static const float MODEL_SCALE_A2 = {sA2:.8f}f;")
    lines.append(f"static const float MODEL_SCALE_W3 = {sW3:.8f}f;")
    lines.append("")
    lines.append("// 权重 (INT8, 行优先：W[in][out])")
    lines.append(emit_c_array("MODEL_W1", qW1, "int8_t"))
    lines.append("")
    lines.append(emit_c_array("MODEL_W2", qW2, "int8_t"))
    lines.append("")
    lines.append(emit_c_array("MODEL_W3", qW3, "int8_t"))
    lines.append("")
    lines.append("// Bias (fp32，量化误差小不值得量化)")
    lines.append(emit_c_array("MODEL_B1", model.b1, "float"))
    lines.append("")
    lines.append(emit_c_array("MODEL_B2", model.b2, "float"))
    lines.append("")
    lines.append(emit_c_array("MODEL_B3", model.b3, "float"))
    out.write_text("\n".join(lines), encoding="utf-8")

    total_bytes = qW1.size + qW2.size + qW3.size + 4 * (model.b1.size + model.b2.size + model.b3.size)
    print(f"\nC 头文件已写入: {out}")
    print(f"模型数据约 {total_bytes/1024:.1f} KB (INT8权重 {(qW1.size+qW2.size+qW3.size)/1024:.1f}KB"
          f" + fp32 bias {4*(model.b1.size+model.b2.size+model.b3.size)/1024:.1f}KB)")


if __name__ == "__main__":
    main()
