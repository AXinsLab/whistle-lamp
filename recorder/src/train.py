"""
train.py — P4 小 MLP 训练（纯 NumPy，不引 PyTorch）
结构: 38 → H1=32 → H2=16 → 10(类) ReLU + softmax + 交叉熵
优化: Adam，类别权重(逆频率)抗不平衡

用法:
    cd recorder && uv run python -m src.train [--epochs N]
输出: recorder/data/model_fp32.npz （权重 fp32，供 export_to_c 量化）
      混淆矩阵打印到 stdout
"""
from __future__ import annotations
import argparse
import sys
import time
from pathlib import Path

import numpy as np

from src.dataset import (CLASS_IDS, N_CLASSES, REJECT_ID, Sample,
                         class_counts, class_name, iter_pcm, load_dataset,
                         stratified_split, subsample_class)
from src.dsp import DSPPipeline
from src.gesture_features import (N_FEATURES, extract_from_track,
                                  f0_track_from_frames, scale_track_span)

# span 增广: on/off(平滑滑音, 无跨度约束)生成多种跨度副本, 使 span 对 on/off 失去判别性,
# 逼模型改用 jump_conc(texture) 区分滑音 vs 阶梯。bright/dim 不增广(其小跨度需与 ext 大跨度区分)。
SPAN_AUG_LABELS = {CLASS_IDS["on"], CLASS_IDS["off"]}
SPAN_AUG_SCALES = (0.40, 0.55, 0.70, 0.85)  # 额外副本(原始 1.0 始终保留)

# 模型容量调优 (spec §4.9 预算 30KB):
# - 原 32→16: 1888 参数, 2KB INT8, 容量太小, 对真实分布外样本输出极端 (conf=1.0 reject)
# - 新 64→32: 6304 参数, ~6.5KB INT8, 仍远 < 30KB 预算, 表达力更足
H1, H2 = 64, 32
SEED = 0
DROPOUT = 0.3              # 隐藏层 dropout, 防过拟合 + 提升泛化
WEIGHT_DECAY = 1e-4        # L2 正则化系数
REJECT_MAX = 150           # reject 类下采样上限 (避免占主导)


def he_init(rng, fan_in: int, fan_out: int) -> np.ndarray:
    return rng.standard_normal((fan_in, fan_out)).astype(np.float32) * np.sqrt(2.0 / fan_in)


class MLP:
    """三层 MLP（手写 fwd/bwd + Adam）。
    所有内部 buffer 用 float32 与 ESP32 C 推理一致。"""

    def __init__(self, n_in: int, n_h1: int, n_h2: int, n_out: int, seed: int = SEED):
        rng = np.random.default_rng(seed)
        self.W1 = he_init(rng, n_in, n_h1); self.b1 = np.zeros(n_h1, dtype=np.float32)
        self.W2 = he_init(rng, n_h1, n_h2); self.b2 = np.zeros(n_h2, dtype=np.float32)
        self.W3 = he_init(rng, n_h2, n_out); self.b3 = np.zeros(n_out, dtype=np.float32)
        # Adam 状态
        self._m: dict[str, np.ndarray] = {}
        self._v: dict[str, np.ndarray] = {}
        self._t = 0

    def forward(self, X: np.ndarray, training: bool = False,
                rng: np.random.Generator | None = None) -> tuple[np.ndarray, dict]:
        z1 = X @ self.W1 + self.b1; a1 = np.maximum(z1, 0)
        # Inverted dropout (训练时随机掩, 推理时直通; 量纲在训练时通过除以 keep_prob 保持)
        mask1 = None
        if training and DROPOUT > 0:
            keep1 = 1.0 - DROPOUT
            mask1 = (rng.random(a1.shape, dtype=np.float32) < keep1).astype(np.float32) / keep1
            a1 = a1 * mask1
        z2 = a1 @ self.W2 + self.b2; a2 = np.maximum(z2, 0)
        mask2 = None
        if training and DROPOUT > 0:
            keep2 = 1.0 - DROPOUT
            mask2 = (rng.random(a2.shape, dtype=np.float32) < keep2).astype(np.float32) / keep2
            a2 = a2 * mask2
        z3 = a2 @ self.W3 + self.b3
        ez = np.exp(z3 - z3.max(axis=1, keepdims=True))
        p = (ez / ez.sum(axis=1, keepdims=True)).astype(np.float32)
        return p, {"X": X, "a1": a1, "a2": a2, "z1": z1, "z2": z2,
                   "mask1": mask1, "mask2": mask2}

    def backward(self, cache: dict, p: np.ndarray, y: np.ndarray,
                 weights: np.ndarray) -> dict[str, np.ndarray]:
        N = p.shape[0]
        one_hot = np.zeros_like(p); one_hot[np.arange(N), y] = 1
        dlogit = (p - one_hot) * weights[y][:, None] / N
        grads = {}
        grads["W3"] = cache["a2"].T @ dlogit + WEIGHT_DECAY * self.W3   # +L2
        grads["b3"] = dlogit.sum(0)
        da2 = dlogit @ self.W3.T
        if cache.get("mask2") is not None: da2 = da2 * cache["mask2"]    # dropout 反传
        dz2 = da2 * (cache["z2"] > 0)
        grads["W2"] = cache["a1"].T @ dz2 + WEIGHT_DECAY * self.W2
        grads["b2"] = dz2.sum(0)
        da1 = dz2 @ self.W2.T
        if cache.get("mask1") is not None: da1 = da1 * cache["mask1"]
        dz1 = da1 * (cache["z1"] > 0)
        grads["W1"] = cache["X"].T @ dz1 + WEIGHT_DECAY * self.W1
        grads["b1"] = dz1.sum(0)
        return grads

    def step_adam(self, grads: dict[str, np.ndarray], lr: float = 1e-3,
                  beta1: float = 0.9, beta2: float = 0.999, eps: float = 1e-8):
        self._t += 1
        bc1 = 1 - beta1 ** self._t
        bc2 = 1 - beta2 ** self._t
        for name in ("W1", "b1", "W2", "b2", "W3", "b3"):
            g = grads[name]
            m = self._m.setdefault(name, np.zeros_like(g))
            v = self._v.setdefault(name, np.zeros_like(g))
            m[:] = beta1 * m + (1 - beta1) * g
            v[:] = beta2 * v + (1 - beta2) * g * g
            update = (m / bc1) / (np.sqrt(v / bc2) + eps)
            getattr(self, name)[:] = getattr(self, name) - lr * update

    def predict(self, X: np.ndarray) -> np.ndarray:
        p, _ = self.forward(X)
        return p.argmax(axis=1)

    def save(self, path: Path):
        np.savez(path, W1=self.W1, b1=self.b1, W2=self.W2, b2=self.b2,
                 W3=self.W3, b3=self.b3)


def featurize_dataset(samples: list[Sample], pipe: DSPPipeline,
                      augment: bool = False) -> tuple[np.ndarray, np.ndarray, list[Sample]]:
    """所有样本 → 特征矩阵 + 标签向量。无效样本(特征 None)被丢弃。
    augment=True(仅训练集): 对 on/off 在半音域缩放 span 生成额外副本, 破除 span 捷径。"""
    X_list, y_list, kept = [], [], []
    n_aug = 0
    for s, pcm in iter_pcm(samples):
        track = f0_track_from_frames(pipe.process_pcm(pcm))
        feat = extract_from_track(track)
        if feat is None:
            continue
        X_list.append(feat); y_list.append(s.label_id); kept.append(s)
        if augment and s.label_id in SPAN_AUG_LABELS:
            for sc in SPAN_AUG_SCALES:
                fa = extract_from_track(scale_track_span(track, sc))
                if fa is not None:
                    X_list.append(fa); y_list.append(s.label_id); kept.append(s); n_aug += 1
    if augment:
        print(f"  span 增广(on/off): +{n_aug} 条")
    return np.array(X_list, dtype=np.float32), np.array(y_list, dtype=np.int64), kept


def confusion_matrix(y_true: np.ndarray, y_pred: np.ndarray, n_classes: int) -> np.ndarray:
    cm = np.zeros((n_classes, n_classes), dtype=np.int32)
    for t, p in zip(y_true, y_pred):
        cm[t, p] += 1
    return cm


def print_confusion(cm: np.ndarray, present_ids: list[int]):
    names = [class_name(i) for i in present_ids]
    print(f"\n{'真\\预':>12s} " + " ".join(f"{n[:8]:>8s}" for n in names))
    for i, ti in enumerate(present_ids):
        row = " ".join(f"{cm[ti, pj]:>8d}" for pj in present_ids)
        n_total = int(cm[ti].sum())
        correct = int(cm[ti, ti])
        recall = correct / max(1, n_total)
        print(f"{names[i]:>12s} {row}   召回 {recall:.2%}")


def compute_class_weights(y: np.ndarray, n: int) -> np.ndarray:
    """逆频率类权重，缺类权重设 1。"""
    w = np.ones(n, dtype=np.float32)
    for c in range(n):
        cnt = int((y == c).sum())
        if cnt > 0:
            w[c] = float(len(y)) / (n * cnt)
    return w


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", default="data/clips")
    ap.add_argument("--epochs", type=int, default=80)
    ap.add_argument("--batch", type=int, default=64)
    ap.add_argument("--lr", type=float, default=1e-3)
    ap.add_argument("--out", default="data/model_fp32.npz")
    args = ap.parse_args()

    print(f"加载数据集: {args.data} (默认排除 neg_misc 反选静音段)")
    samples = load_dataset(Path(args.data))
    print(f"  排除 neg_misc 后样本数: {len(samples)}")
    print("  类别:", {class_name(k): v for k, v in class_counts(samples).items()})
    # 下采样 reject 类 (剩余的 neg_ac 等), 避免占主导
    n_reject_before = sum(1 for s in samples if s.label_id == REJECT_ID)
    samples = subsample_class(samples, REJECT_ID, REJECT_MAX, seed=SEED)
    n_reject_after = sum(1 for s in samples if s.label_id == REJECT_ID)
    print(f"  reject 类下采样: {n_reject_before} → {n_reject_after}")

    pipe = DSPPipeline.from_config("../config/dsp_params.json")

    print("\n提取特征…")
    t0 = time.time()
    train_s, val_s = stratified_split(samples, val_ratio=0.2)
    X_tr, y_tr, train_s = featurize_dataset(train_s, pipe, augment=True)
    X_va, y_va, val_s   = featurize_dataset(val_s, pipe, augment=False)
    print(f"  train: {len(X_tr)}  val: {len(X_va)}  ({time.time() - t0:.1f}s)")
    if len(X_tr) == 0:
        print("ERROR 无可训练样本"); sys.exit(1)

    # 输入标准化（保存均值/方差供推理时使用）
    feat_mean = X_tr.mean(0).astype(np.float32)
    feat_std = (X_tr.std(0) + 1e-6).astype(np.float32)
    X_tr_n = (X_tr - feat_mean) / feat_std
    X_va_n = (X_va - feat_mean) / feat_std

    cls_w = compute_class_weights(y_tr, N_CLASSES)
    print(f"  类权重: {[(class_name(i), float(f'{w:.2f}')) for i, w in enumerate(cls_w) if w != 1.0]}")

    print(f"\n训练 MLP ({N_FEATURES}→{H1}→{H2}→{N_CLASSES})  epochs={args.epochs}")
    model = MLP(N_FEATURES, H1, H2, N_CLASSES)
    rng = np.random.default_rng(SEED)
    best_val_acc = 0.0
    best_state = None
    for ep in range(args.epochs):
        # mini-batch shuffle
        idx = np.arange(len(X_tr_n)); rng.shuffle(idx)
        loss_sum = 0.0; n_batches = 0
        for i0 in range(0, len(idx), args.batch):
            bi = idx[i0:i0 + args.batch]
            p, cache = model.forward(X_tr_n[bi], training=True, rng=rng)
            true_p = np.clip(p[np.arange(len(bi)), y_tr[bi]], 1e-9, 1.0)
            loss = -np.sum(cls_w[y_tr[bi]] * np.log(true_p)) / len(bi)
            loss_sum += float(loss); n_batches += 1
            grads = model.backward(cache, p, y_tr[bi], cls_w)
            model.step_adam(grads, lr=args.lr)
        if (ep + 1) % 10 == 0 or ep == args.epochs - 1:
            tr_acc = (model.predict(X_tr_n) == y_tr).mean()
            va_acc = (model.predict(X_va_n) == y_va).mean()
            print(f"  ep{ep+1:>3d} loss={loss_sum/n_batches:.4f} train_acc={tr_acc:.2%} val_acc={va_acc:.2%}")
            if va_acc > best_val_acc:
                best_val_acc = float(va_acc)
                best_state = {k: getattr(model, k).copy() for k in ("W1","b1","W2","b2","W3","b3")}

    # 恢复最佳
    if best_state:
        for k, v in best_state.items():
            setattr(model, k, v)
    final_va_acc = (model.predict(X_va_n) == y_va).mean()
    print(f"\n最佳 val_acc={best_val_acc:.2%}  (恢复后 {final_va_acc:.2%})")

    # 混淆矩阵
    y_pred = model.predict(X_va_n)
    present_ids = sorted(set(y_va.tolist()))
    cm = confusion_matrix(y_va, y_pred, N_CLASSES)
    print_confusion(cm, present_ids)

    # 保存
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    np.savez(out, W1=model.W1, b1=model.b1, W2=model.W2, b2=model.b2,
             W3=model.W3, b3=model.b3, feat_mean=feat_mean, feat_std=feat_std)
    print(f"\n模型已保存: {out}")
    print(f"参数量: W1{model.W1.shape}={model.W1.size}, "
          f"W2{model.W2.shape}={model.W2.size}, W3{model.W3.shape}={model.W3.size} "
          f"→ 共 {model.W1.size+model.W2.size+model.W3.size} 参数 "
          f"(INT8 约 {(model.W1.size+model.W2.size+model.W3.size)/1024:.1f}KB)")


if __name__ == "__main__":
    main()
