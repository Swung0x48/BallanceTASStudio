#!/usr/bin/env python3
"""Compare two PNGs of the same size (render spike, docs/render-spike.md): byte equality, mean absolute difference,
the share of pixels that differ by more than a threshold, and optionally a difference image.

    python engine/spike/compare_png.py A.png B.png [--diff OUT.png] [--threshold 24]
"""
import argparse

import numpy as np
from PIL import Image


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    ap.add_argument("--diff")
    ap.add_argument("--threshold", type=int, default=24, help="per-pixel max channel difference counted as differing")
    x = ap.parse_args()
    a = np.asarray(Image.open(x.a).convert("RGB"), dtype=np.int16)
    b = np.asarray(Image.open(x.b).convert("RGB"), dtype=np.int16)
    if a.shape != b.shape:
        print(f"size differs: {a.shape} / {b.shape}")
        return 1
    d = np.abs(a - b)
    per_pixel = d.max(axis=2)
    print(f"equal={bool((d == 0).all())} mean_abs={d.mean():.3f} "
          f"pixels_over_{x.threshold}={100.0 * (per_pixel > x.threshold).mean():.2f}% max={int(d.max())}")
    if x.diff:
        Image.fromarray(np.clip(per_pixel * 4, 0, 255).astype(np.uint8)).save(x.diff)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
