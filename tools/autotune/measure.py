"""Measure an existing capture: locate panel, refine with patches, sample, analyse."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np

import analyze
import cam
import r39


def measure(run: Path, cells=None, rect_fn=r39.cell_rect):
    img = cv2.imread(str(run / "after.jpg"))
    if cells is None:
        _, cells = r39.calib_layout()
    win = cam.find_window(img)
    if win is None:
        raise RuntimeError("bezel window not found")
    M, n = cam.refine_by_patches(img, win, cells, rect_fn)
    wp = cam.warp_h(img, M)
    cv2.imwrite(str(run / "warped.png"), wp)
    illum, gap_resid = cam.flat_field(wp, [rect_fn(r, c) for r, c, _, _ in cells])
    lin_ff = cam.srgb_to_linear(wp[:, :, ::-1]) / illum
    cv2.imwrite(str(run / "flat_field.png"), (cam.linear_to_srgb(lin_ff)[:, :, ::-1]).clip(0, 255).astype("uint8"))
    print("illumination range (G):", float(illum[..., 1].min()), float(illum[..., 1].max()), "gap residual", gap_resid)
    dbg = wp.copy()
    res = []
    for r, c, k, pat in cells:
        rect = rect_fn(r, c)
        med, spread = cam.patch_stats(wp, rect)
        x0, y0, x1, y1 = rect
        dx, dy = int((x1 - x0) * 0.25), int((y1 - y0) * 0.25)
        ff = np.median(lin_ff[y0 + dy:y1 - dy, x0 + dx:x1 - dx].reshape(-1, 3), 0)
        # local white reference: thin ring in the white gap around the patch
        lin_raw = cam.srgb_to_linear(wp[:, :, ::-1])
        outer = lin_raw[max(0, y0 - 8):y1 + 8, max(0, x0 - 8):x1 + 8]
        ring_mask = np.ones(outer.shape[:2], bool)
        oy, ox = y0 - max(0, y0 - 8), x0 - max(0, x0 - 8)
        ring_mask[max(0, oy - 4):oy + (y1 - y0) + 4, max(0, ox - 4):ox + (x1 - x0) + 4] = False
        ring = outer[ring_mask]
        g = ring[:, 1]
        ring = ring[g >= np.percentile(g, 50)]  # keep the brighter half (true white)
        local_white = np.median(ring, 0)
        patch_raw = np.median(lin_raw[y0 + dy:y1 - dy, x0 + dx:x1 - dx].reshape(-1, 3), 0)
        lw = patch_raw / local_white
        cv2.rectangle(dbg, (x0 + dx, y0 + dy), (x1 - dx, y1 - dy), (0, 255, 0), 1)
        cv2.putText(dbg, str(k), (x0 + 3, y0 + 14), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (255, 0, 255), 1)
        res.append(dict(r=r, c=c, idx=k, recipe=r39.RECIPES[k], desc=r39.describe(r39.RECIPES[k]),
                        rgb=med.tolist(), spread=spread.tolist(), lin_ff=ff.tolist(), lin_lw=lw.tolist(), pattern=pat))
    cv2.imwrite(str(run / "warped_debug.png"), dbg)
    json.dump(res, open(run / "patches.json", "w"), indent=1, ensure_ascii=False)
    print("window", win.tolist(), "patch matches", n)
    return res


if __name__ == "__main__":
    run = Path(sys.argv[1]) if len(sys.argv) > 1 else sorted((Path(__file__).parent / "runs").glob("*-calib16"))[-1]
    measure(run)
    analyze.analyze(run)
