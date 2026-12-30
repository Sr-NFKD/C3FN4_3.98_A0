"""Characterise the whole pipeline (fixed 16-recipe table + measured-solid FS dither) with a 5x5x5 RGB chart,
then build an inverse 3D LUT (target colour -> colour to feed the ditherer).

python run_charz.py <palette64.json> <table csv>          # measure chart (5 pages) + build LUT
python run_charz.py build <run_dir>                         # rebuild LUT offline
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
import dither
import r39
import run_mix as MX
from epd_ble import EpdClient

LEVELS = [0, 64, 128, 192, 255]


def chart_colors():
    return [list(c) for c in itertools.product(LEVELS, repeat=3)]  # r slowest


def pages():
    cols = chart_colors()
    per = MX.COLS * MX.ROWS
    return [cols[i:i + per] for i in range(0, len(cols), per)]


def page_rgb(colors):
    img = np.full((r39.H, r39.W, 3), 255, np.uint8)
    for n, col in enumerate(colors):
        r, c = divmod(n, MX.COLS)
        x0, y0, x1, y1 = MX.rect(r, c)
        img[y0:y1, x0:x1] = col
    return img


def measure(shot, colors, out, tag):
    fake = [(1, 2)] * len(colors)
    res = MX.measure(shot, fake, out, tag)
    return [dict(input=colors[i], lin=res[i]["lin"]) for i in range(len(colors))]


def trilinear(grid, pts):
    """grid: (5,5,5,3) values at LEVELS (in input sRGB/255 units); pts: (...,3) in [0,1] sRGB units."""
    g = np.array(LEVELS) / 255.0
    p = np.clip(pts, 0, 1)
    idx = [np.clip(np.searchsorted(g, p[..., a], side="right") - 1, 0, len(g) - 2) for a in range(3)]
    t = [(p[..., a] - g[idx[a]]) / (g[idx[a] + 1] - g[idx[a]]) for a in range(3)]
    out = 0
    for dr, dg, db in itertools.product((0, 1), repeat=3):
        w = (t[0] if dr else 1 - t[0]) * (t[1] if dg else 1 - t[1]) * (t[2] if db else 1 - t[2])
        out = out + w[..., None] * grid[idx[0] + dr, idx[1] + dg, idx[2] + db]
    return out


def build(run: Path, n_lut=17, search=41):
    res = json.load(open(run / "chart.json"))
    grid = np.zeros((5, 5, 5, 3))
    L = {v: i for i, v in enumerate(LEVELS)}
    for x in res:
        r, g, b = x["input"]
        grid[L[r], L[g], L[b]] = x["lin"]
    np.save(run / "forward_grid.npy", grid)
    # forward model sanity: predicted vs target at chart points
    tgt = cam.srgb_to_linear(np.array([x["input"] for x in res], float))
    disp = np.array([x["lin"] for x in res])
    de0 = np.linalg.norm(cam.linear_to_oklab(np.clip(disp, 1e-5, None)) - cam.linear_to_oklab(tgt), axis=1)
    print(f"uncorrected chart dE mean {de0.mean():.4f} p90 {np.percentile(de0, 90):.4f}")
    # dense input candidates and their predicted displayed colour
    s = np.linspace(0, 1, search)
    cand = np.stack(np.meshgrid(s, s, s, indexing="ij"), -1).reshape(-1, 3)
    cand_lab = cam.linear_to_oklab(np.clip(trilinear(grid, cand), 1e-5, None))
    # LUT over target sRGB
    t = np.linspace(0, 1, n_lut)
    tg = np.stack(np.meshgrid(t, t, t, indexing="ij"), -1).reshape(-1, 3)
    tg_lab = cam.linear_to_oklab(cam.srgb_to_linear(tg * 255))
    lut = np.zeros_like(tg)
    best_d = np.zeros(len(tg))
    for i0 in range(0, len(tg), 512):
        d = ((tg_lab[i0:i0 + 512, None, :] - cand_lab[None]) ** 2)
        d = d[..., 0] * 1.0 + d[..., 1] + d[..., 2]
        j = d.argmin(1)
        lut[i0:i0 + 512] = cand[j]
        best_d[i0:i0 + 512] = np.sqrt(d[np.arange(len(j)), j])
    lut = lut.reshape(n_lut, n_lut, n_lut, 3)
    np.save(run / "inverse_lut.npy", lut)
    print(f"LUT built: residual (gamut) dE mean {best_d.mean():.4f}; saved", run / "inverse_lut.npy")
    return lut


def apply_lut(rgb_u8, lut):
    """rgb uint8 -> corrected uint8 using the inverse LUT (trilinear in target sRGB)."""
    n = lut.shape[0]
    p = rgb_u8.astype(np.float64) / 255 * (n - 1)
    i = np.clip(np.floor(p).astype(int), 0, n - 2)
    f = p - i
    out = 0
    for dr, dg, db in itertools.product((0, 1), repeat=3):
        w = (f[..., 0] if dr else 1 - f[..., 0]) * (f[..., 1] if dg else 1 - f[..., 1]) * (f[..., 2] if db else 1 - f[..., 2])
        out = out + w[..., None] * lut[i[..., 0] + dr, i[..., 1] + dg, i[..., 2] + db]
    return np.clip(out * 255 + 0.5, 0, 255).astype(np.uint8)


async def main():
    pal = dither.load_palette(sys.argv[1])
    table = [int(x) for x in sys.argv[2].split(",")]
    inks = [pal[r] for r in table]
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-charz")
    out.mkdir(parents=True, exist_ok=True)
    json.dump(dict(table=table, levels=LEVELS), open(out / "setup.json", "w"))
    c = await EpdClient().connect(timeout=30)
    await c.set_r39_table(table, skip_empty=False)
    res = []
    for n, cols in enumerate(pages()):
        idx = dither.dither(cam.srgb_to_linear(page_rgb(cols)), inks)
        x0, y0, x1, y1 = MX.MARK
        idx[y0:y1, x0:x1] = table.index(16)
        await c.upload_photo_retry(r39.pack(idx), slot=0)
        st, dt = await c.wait_refresh_retry(timeout=1200)
        await asyncio.sleep(3)
        shot = await asyncio.to_thread(cam.capture, out / f"chart{n}.jpg")
        print(f"page {n}: refresh {st['state']} {dt:.0f}s", flush=True)
        res += measure(shot, cols, out, f"chart{n}")
        json.dump(res, open(out / "chart.json", "w"), indent=1)
    await c.close()
    build(out)
    print("done", out)


if __name__ == "__main__":
    if sys.argv[1] == "build":
        build(Path(sys.argv[2]))
    else:
        asyncio.run(main())
