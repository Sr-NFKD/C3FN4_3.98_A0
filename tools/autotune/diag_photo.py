"""Offline error breakdown of a photoAB run: per-variant bias (dL, da, db) by target lightness band,
and prediction-vs-panel error (how well the ditherer's own colour model predicted the panel)."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np

import cam
import run_photoAB as P


def lab_blur(lin, sigma=2.5):
    return cam.linear_to_oklab(np.clip(cv2.GaussianBlur(lin.astype(np.float32), (0, 0), sigma), 1e-5, 1.3))


def main(out: Path):
    rep = json.load(open(out / "report.json", encoding="utf-8"))
    x0, y0, x1, y1 = P.PHOTO
    crop = lambda a: a[y0 + 6:y1 - 6, x0 + 6:x1 - 6]
    tgt = crop(lab_blur(cam.srgb_to_linear(cv2.imread(str(out / "target.png"))[:, :, ::-1])))
    bands = [(0, 0.45), (0.45, 0.65), (0.65, 0.85), (0.85, 1.01)]
    for name in rep:
        pan = crop(lab_blur(cam.srgb_to_linear(cv2.imread(str(out / f"{name}_normalized.png"))[:, :, ::-1])))
        pre = crop(lab_blur(cam.srgb_to_linear(cv2.imread(str(out / f"{name}_predicted.png"))[:, :, ::-1])))
        d = pan - tgt
        print(f"== {name}: panel vs target mean dE {np.linalg.norm(d, axis=-1).mean():.4f}; "
              f"prediction vs panel {np.linalg.norm(pan - pre, axis=-1).mean():.4f}; prediction vs target {np.linalg.norm(pre - tgt, axis=-1).mean():.4f}")
        for lo, hi in bands:
            m = (tgt[..., 0] >= lo) & (tgt[..., 0] < hi)
            if m.sum() < 100:
                continue
            dd, pp = d[m], (pan - pre)[m]
            print(f"   L {lo:.2f}-{hi:.2f} ({m.mean() * 100:4.1f}%): dE {np.linalg.norm(dd, axis=-1).mean():.3f}  "
                  f"bias dL {dd[:, 0].mean():+.3f} da {dd[:, 1].mean():+.3f} db {dd[:, 2].mean():+.3f} | "
                  f"model err dL {pp[:, 0].mean():+.3f} da {pp[:, 1].mean():+.3f} db {pp[:, 2].mean():+.3f}")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
