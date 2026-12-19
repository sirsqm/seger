"""Train and export Seger's small incremental evaluation network.

Requires numpy. Input shards come from nnue_generate.py. The model uses a
shared clipped-ReLU feature transformer and a side-to-move ordered linear
output. Export is deterministic little-endian fixed-point arithmetic.
"""
import argparse
import os
from pathlib import Path
import struct

# Small matrix batches generally benefit from a modest BLAS thread count.
os.environ["OPENBLAS_NUM_THREADS"] = os.environ.get("SEGER_BLAS_THREADS", "2")
os.environ["OMP_NUM_THREADS"] = os.environ.get("SEGER_BLAS_THREADS", "2")
import numpy as np

FEATURES, HIDDEN = 768, 64


def matrix(indices):
    n = len(indices)
    x = np.zeros((n, FEATURES + 1), dtype=np.float32)
    x[np.arange(n)[:, None], indices] = 1
    return np.ascontiguousarray(x[:, :FEATURES])


def forward(indices, params):
    w, b, out, ob = params
    n = len(indices)
    x = matrix(indices.reshape(-1, indices.shape[-1]))
    z = x @ w + b
    a = np.clip(z, 0, 1)
    combined = a.reshape(n, HIDDEN * 2)
    pred = combined @ out + ob[0]
    return pred, (x, z, combined)


def export(path, params):
    w, b, out, ob = params

    def quantize(a, scale, dtype):
        q = np.rint(a * scale)
        info = np.iinfo(dtype)
        if np.any(q < info.min) or np.any(q > info.max):
            raise ValueError("weights exceed quantization range")
        return q.astype(dtype)

    with open(path, "wb") as f:
        f.write(b"SEGERN01")
        for a in (b, w, out.reshape(2, HIDDEN)):
            f.write(quantize(a, 256, "<i2").tobytes())
        f.write(struct.pack("<i", int(round(float(ob[0]) * 65536))))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--epochs", type=int, default=30)
    parser.add_argument("--batch", type=int, default=512)
    parser.add_argument("--seed", type=int, default=42)
    args = parser.parse_args()
    files = sorted(args.data.glob("*.npz"))
    if not files or args.epochs < 1 or args.batch < 1:
        parser.error("provide shards and positive epochs and batch size")
    arrays = []
    for path in files:
        with np.load(path) as data:
            arrays.append((data["x"], data["y"], data["validation"]))
    x, y, val = (np.concatenate([a[i] for a in arrays]) for i in range(3))
    if x.shape != (len(y), 2, 32) or np.any(x < 0) or np.any(x > FEATURES):
        parser.error("invalid feature data")
    train, valid = np.flatnonzero(~val), np.flatnonzero(val)
    if not len(train) or not len(valid):
        parser.error("need both training and validation games")
    rng = np.random.default_rng(args.seed)
    params = [rng.normal(0, .015, (FEATURES, HIDDEN)).astype("float32"),
              np.full(HIDDEN, .2, dtype="float32"),
              rng.normal(0, .02, HIDDEN * 2).astype("float32"),
              np.zeros(1, dtype="float32")]
    m = [np.zeros_like(p) for p in params]
    v = [np.zeros_like(p) for p in params]
    step, best = 0, float("inf")
    for epoch in range(args.epochs):
        rng.shuffle(train)
        lr = .002 * (0.1 ** (epoch / max(1, args.epochs - 1)))
        for start in range(0, len(train), args.batch):
            ids = train[start:start + args.batch]
            pred, (features, z, combined) = forward(x[ids], params)
            # Huber loss limits the effect of noisy teacher evaluations.
            err = np.clip(pred - y[ids], -.5, .5) / len(ids)
            da = (err[:, None] * params[2][None, :]).reshape(-1, HIDDEN)
            dz = da * ((z > 0) & (z < 1))
            grads = [features.T @ dz + 1e-5 * params[0], dz.sum(axis=0),
                     combined.T @ err, np.array([err.sum()], dtype="float32")]
            step += 1
            for j, g in enumerate(grads):
                m[j] *= .9
                m[j] += .1 * g
                v[j] *= .999
                v[j] += .001 * g * g
                params[j] -= lr * (m[j] / (1 - .9 ** step)) / (
                    np.sqrt(v[j] / (1 - .999 ** step)) + 1e-8)
        errors = []
        for start in range(0, len(valid), args.batch):
            ids = valid[start:start + args.batch]
            pred, _ = forward(x[ids], params)
            errors.extend((pred - y[ids]).tolist())
        rmse = float(np.sqrt(np.mean(np.square(errors))) * 400)
        mae = float(np.mean(np.abs(errors)) * 400)
        print(f"epoch {epoch + 1} validation RMSE {rmse:.1f} cp MAE {mae:.1f} cp", flush=True)
        if rmse < best:
            best = rmse
            export(args.out, params)
    print(f"best validation RMSE {best:.1f} cp", flush=True)


if __name__ == "__main__":
    main()
