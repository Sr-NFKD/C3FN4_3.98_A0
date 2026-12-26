"""Dither-mixing measurement: 1x1 checkerboards of ink pairs vs solids, for one 16-recipe table.

Fits 'effective' ink colours e_k so that a 50/50 checkerboard of (i, j) ~ (e_i + e_j) / 2 in linear RGB,
which is what an error-diffusion ditherer implicitly assumes.
python run_mix.py <palette64.json> [table recipes comma-separated]
"""
import asyncio
import itertools
import json
import sys
import time
from pathlib import Path

import cv2
import numpy as np

import cam
import r39
from epd_ble import EpdClient

COLS, ROWS, MX, MY, PAD = 6, 5, 40, 36, 12
MARK = (12, 12, 28, 28)  # orientation marker (factory black) in the top-left margin
DEFAULT_TABLE = [0, 16, 32, 48, 17, 18, 19, 20, 22, 25, 36, 40, 44, 47, 52, 58]


def rect(r, c):
    cw, ch = (r39.W - 2 * MX) // COLS, (r39.H - 2 * MY) // ROWS
    x0, y0 = MX + c * cw, MY + r * ch
    return x0 + PAD, y0 + PAD, x0 + cw - PAD, y0 + ch - PAD


def items():
    solids = [(k, k) for k in range(1, 16)]
    pairs = list(itertools.combinations(range(16), 2))
    allit = solids + pairs
    per = COLS * ROWS
    pages = [allit[i:i + per] for i in range(0, len(allit), per)]
    pages[-1] += solids[:per - len(pages[-1])]  # pad last page with repeat solids
    return pages


def page_image(page):
    img = np.zeros((r39.H, r39.W), np.uint8)
    yy, xx = np.mgrid[0:r39.H, 0:r39.W]
    checker = (xx + yy) % 2 == 0
    for n, (i, j) in enumerate(page):
        r, c = divmod(n, COLS)
        x0, y0, x1, y1 = rect(r, c)
        img[y0:y1, x0:x1] = np.where(checker[y0:y1, x0:x1], i, j)
    x0, y0, x1, y1 = MARK
    img[y0:y1, x0:x1] = 1
    return img


def measure(shot, page, out, tag):
    win = cam.find_window(shot)
    cells = [(divmod(n, COLS)[0], divmod(n, COLS)[1], 1, "p") for n in range(len(page))]
    best = None
    for rot in (False, True):
        w = win[[2, 3, 0, 1]] if rot else win
        M, n = cam.refine_by_patches(shot, w, cells, rect, min_frac=0.4)
        wp = cam.warp_h(shot, M)
        x0, y0, x1, y1 = MARK
        dark = float(np.mean(wp[y0 + 3:y1 - 3, x0 + 3:x1 - 3]))
        if best is None or dark < best[0]:
            best = (dark, wp, rot, n)
    _, wp, rot, n = best
    cv2.imwrite(str(out / f"{tag}_warped.png"), wp)
    lin = cam.srgb_to_linear(wp[:, :, ::-1])
    res = []
    for k, (i, j) in enumerate(page):
        r, c = divmod(k, COLS)
        x0, y0, x1, y1 = rect(r, c)
        dx, dy = int((x1 - x0) * 0.22), int((y1 - y0) * 0.22)
        patch = np.mean(lin[y0 + dy:y1 - dy, x0 + dx:x1 - dx].reshape(-1, 3), 0)
        oy0, ox0 = max(0, y0 - 13), max(0, x0 - 13)
        outer = lin[oy0:y1 + 13, ox0:x1 + 13]
        m = np.ones(outer.shape[:2], bool)
        m[max(0, y0 - 5 - oy0):y1 + 5 - oy0, max(0, x0 - 5 - ox0):x1 + 5 - ox0] = False
        ring = outer[m]
        ring = ring[ring[:, 1] >= np.percentile(ring[:, 1], 40)]
        res.append(dict(i=i, j=j, lin=(patch / np.median(ring, 0)).tolist(), page=tag))
    print(f"  {tag}: rotate180={rot} matches={n}", flush=True)
    return res


def fit(res, table, pal):
    solids = {}
    for x in res:
        if x["i"] == x["j"]:
            solids.setdefault(x["i"], []).append(np.array(x["lin"]))
    solid = {k: np.mean(v, 0) for k, v in solids.items()}
    solid[0] = np.ones(3)
    pairs = [x for x in res if x["i"] != x["j"]]
    A = np.zeros((len(pairs), 16))
    B = np.array([x["lin"] for x in pairs])
    for n, x in enumerate(pairs):
        A[n, x["i"]] = A[n, x["j"]] = 0.5
    eff, *_ = np.linalg.lstsq(A, B, rcond=None)
    pred_solid = np.array([(solid[x["i"]] + solid[x["j"]]) / 2 for x in pairs])
    lab = cam.linear_to_oklab
    err_solid = np.linalg.norm(lab(np.clip(pred_solid, 1e-4, None)) - lab(B), axis=1)
    err_eff = np.linalg.norm(lab(np.clip(A @ eff, 1e-4, None)) - lab(B), axis=1)
    rows = []
    for k in range(16):
        rows.append(dict(index=k, recipe=table[k], desc=r39.describe(table[k]),
                         solid_hex="#%02x%02x%02x" % tuple(int(round(v)) for v in cam.linear_to_srgb(solid[k])),
                         effective_hex="#%02x%02x%02x" % tuple(int(round(v)) for v in cam.linear_to_srgb(np.clip(eff[k], 0, 1))),
                         solid=solid[k].round(4).tolist(), effective=eff[k].round(4).tolist()))
    worst = sorted(zip(err_eff, pairs), key=lambda t: -t[0])[:8]
    return dict(table=table, inks=rows,
                pair_dE_with_solid_colours=dict(mean=round(float(err_solid.mean()), 4), p90=round(float(np.percentile(err_solid, 90)), 4)),
                pair_dE_with_effective_colours=dict(mean=round(float(err_eff.mean()), 4), p90=round(float(np.percentile(err_eff, 90)), 4)),
                worst_pairs=[dict(i=p["i"], j=p["j"], recipes=[table[p["i"]], table[p["j"]]], dE=round(float(e), 4)) for e, p in worst])


async def main():
    pal_path = Path(sys.argv[1])
    pal = {r["recipe"]: r for r in json.load(open(pal_path, encoding="utf-8"))["palette"]}
    table = [int(x) for x in sys.argv[2].split(",")] if len(sys.argv) > 2 else DEFAULT_TABLE
    assert len(table) == 16 and table[0] == 0 and table[1] == 16
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-mix")
    out.mkdir(parents=True, exist_ok=True)
    pages = items()
    json.dump(dict(table=table, pages=pages), open(out / "layout.json", "w"), indent=1)
    c = await EpdClient().connect(timeout=30)
    await c.set_r39_table(table, skip_empty=False)
    res = []
    for n, page in enumerate(pages):
        await c.upload_photo(r39.pack(page_image(page)), slot=0)
        st, dt = await c.wait_refresh(timeout=1200)
        await asyncio.sleep(3)
        shot = await asyncio.to_thread(cam.capture, out / f"mix{n}.jpg")
        print(f"page {n}: refresh {st['state']} {dt:.0f}s", flush=True)
        res += measure(shot, page, out, f"mix{n}")
        json.dump(res, open(out / "mix.json", "w"), indent=1)
    await c.close()
    rep = fit(res, table, pal)
    json.dump(rep, open(out / "mix_fit.json", "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print(json.dumps({k: rep[k] for k in ("pair_dE_with_solid_colours", "pair_dE_with_effective_colours", "worst_pairs")}, ensure_ascii=False, indent=1))
    for r in rep["inks"]:
        print(f"{r['index']:>2} {r['recipe']:>2} {r['desc']:<24} solid {r['solid_hex']}  effective {r['effective_hex']}")
    print("done", out)


if __name__ == "__main__":
    asyncio.run(main())
