"""Turn patches.json from a calibration run into a measured palette (white-normalised linear RGB)."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np

import cam
import r39


def analyze(run_dir: Path, key=None):
    pts = json.load(open(run_dir / "patches.json", encoding="utf-8"))
    key = key or ("lin_lw" if "lin_lw" in pts[0] else "lin_ff" if "lin_ff" in pts[0] else None)
    print("normalisation:", key or "global white")
    lin = {}
    for p in pts:
        v = np.array(p[key]) if key else cam.srgb_to_linear(p["rgb"])
        lin.setdefault(p["idx"], []).append(v)
    white = np.mean(lin[r39.WHITE], 0)
    rows, pal_srgb = [], []
    for k in range(16):
        v = np.array(lin[k]) / white  # von Kries: factory white -> (1,1,1)
        mean = v.mean(0)
        lab = cam.linear_to_oklab(v)
        pos_de = float(np.linalg.norm(lab[0] - lab[-1])) if len(v) > 1 else 0.0
        srgb = cam.linear_to_srgb(mean)
        pal_srgb.append(srgb)
        L, a, b = cam.linear_to_oklab(mean)
        rows.append(dict(idx=k, recipe=r39.RECIPES[k], desc=r39.describe(r39.RECIPES[k]),
                         srgb_hex="#%02x%02x%02x" % tuple(int(round(x)) for x in srgb),
                         app_hex="#%06x" % r39.APP_PALETTE[k],
                         linear=mean.round(4).tolist(), oklab=[round(L, 4), round(a, 4), round(b, 4)],
                         position_dE=round(pos_de, 4)))
    out = dict(source=str(run_dir), white_linear_raw=white.round(4).tolist(), palette=rows)
    json.dump(out, open(run_dir / "palette.json", "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    # swatch sheet: top = app estimate, bottom = measured
    sw = np.zeros((160, 16 * 60, 3), np.uint8)
    for k in range(16):
        c = r39.APP_PALETTE[k]
        sw[:80, k * 60:(k + 1) * 60] = [c & 255, (c >> 8) & 255, (c >> 16) & 255]
        sw[80:, k * 60:(k + 1) * 60] = np.clip(pal_srgb[k][::-1], 0, 255)
    cv2.imwrite(str(run_dir / "swatches.png"), sw)
    print(f"{'idx':>3} {'recipe':>6} {'desc':<26} {'app':>8} {'measured':>8}  posdE")
    for r in rows:
        print(f"{r['idx']:>3} {r['recipe']:>6} {r['desc']:<26} {r['app_hex']:>8} {r['srgb_hex']:>8}  {r['position_dE']:.3f}")
    return out


if __name__ == "__main__":
    run = Path(sys.argv[1]) if len(sys.argv) > 1 else sorted((Path(__file__).parent / "runs").glob("*"))[-1]
    analyze(run, sys.argv[2] if len(sys.argv) > 2 else None)
