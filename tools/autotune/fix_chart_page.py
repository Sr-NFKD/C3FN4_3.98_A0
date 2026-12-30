"""Re-measure a chart page that failed registration using the homography of a well-registered page
(camera and panel did not move within one run)."""
import json
import sys
from pathlib import Path

import cv2
import numpy as np

import cam
import run_charz as CZ
import run_mix as MX

run = Path(sys.argv[1])
good, bad = int(sys.argv[2]), int(sys.argv[3])
pages = CZ.pages()
shot_g = cv2.imread(str(run / f"chart{good}.jpg"))
win = cam.find_window(shot_g)[[2, 3, 0, 1]]
cells = [(divmod(n, MX.COLS)[0], divmod(n, MX.COLS)[1], 1, "p") for n in range(len(pages[good]))]
M, n = cam.refine_by_patches(shot_g, win, cells, MX.rect, min_frac=0.4)
print("homography from page", good, "matches", n)
wp = cam.warp_h(cv2.imread(str(run / f"chart{bad}.jpg")), M)
cv2.imwrite(str(run / f"chart{bad}_warped_fixed.png"), wp)
lin = cam.srgb_to_linear(wp[:, :, ::-1])
res = json.load(open(run / "chart.json"))
start = sum(len(p) for p in pages[:bad])
for k, col in enumerate(pages[bad]):
    r, c = divmod(k, MX.COLS)
    x0, y0, x1, y1 = MX.rect(r, c)
    dx, dy = int((x1 - x0) * 0.22), int((y1 - y0) * 0.22)
    patch = np.mean(lin[y0 + dy:y1 - dy, x0 + dx:x1 - dx].reshape(-1, 3), 0)
    oy0, ox0 = max(0, y0 - 13), max(0, x0 - 13)
    outer = lin[oy0:y1 + 13, ox0:x1 + 13]
    m = np.ones(outer.shape[:2], bool)
    m[max(0, y0 - 5 - oy0):y1 + 5 - oy0, max(0, x0 - 5 - ox0):x1 + 5 - ox0] = False
    ring = outer[m]
    ring = ring[ring[:, 1] >= np.percentile(ring[:, 1], 40)]
    old = res[start + k]["lin"]
    res[start + k]["lin"] = (patch / np.median(ring, 0)).tolist()
    print(col, "old", np.round(old, 3), "new", np.round(res[start + k]["lin"], 3))
json.dump(res, open(run / "chart.json", "w"), indent=1)
