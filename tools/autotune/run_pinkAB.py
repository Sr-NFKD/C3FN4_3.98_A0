"""A/B test: pink bands rendered with (A) the app's estimated palette and default table vs
(B) measured palette + per-image recipe table. Photographs both and scores band colour error."""
import asyncio
import json
import sys
import time
from pathlib import Path

import cv2
import numpy as np

import cam
import dither
import r39
from epd_ble import EpdClient

PINKS = ["#fff0f5", "#ffe4ec", "#ffd1dc", "#ffb6c8", "#f8a5b8", "#f08caa", "#e57399", "#d94f86"]
BX0, BY0, BW, BH, GAP = 40, 40, 70, 250, 16


def hex2rgb(h):
    return [int(h[i:i + 2], 16) for i in (1, 3, 5)]


def band_rect(i):
    x0 = BX0 + i * (BW + GAP)
    return x0, BY0, x0 + BW, BY0 + BH


def make_test():
    img = np.full((r39.H, r39.W, 3), 255, np.uint8)
    for i, h in enumerate(PINKS):
        x0, y0, x1, y1 = band_rect(i)
        img[y0:y1, x0:x1] = hex2rgb(h)
    # gradient white -> deep pink
    a = np.linspace(0, 1, r39.W - 80)[None, :, None]
    lo, hi = cam.srgb_to_linear([255, 255, 255]), cam.srgb_to_linear(hex2rgb("#c2185b"))
    grad = cam.linear_to_srgb(lo * (1 - a) + hi * a)
    img[340:500, 40:r39.W - 40] = np.clip(grad, 0, 255).astype(np.uint8)
    return img


def measure_bands(shot, out, tag):
    win = cam.find_window(shot)
    win = win[[2, 3, 0, 1]]  # panel is mounted 180 deg relative to camera (found in pages64)
    cells = [(0, i, i, "band") for i in range(len(PINKS))]
    M, n = cam.refine_by_patches(shot, win, cells, lambda r, c: band_rect(c), min_frac=0.5)
    print(f"  {tag}: band matches {n}")
    wp = cam.warp_h(shot, M)
    cv2.imwrite(str(out / f"{tag}_warped.png"), wp)
    lin = cam.srgb_to_linear(wp[:, :, ::-1])
    res = []
    for i, h in enumerate(PINKS):
        x0, y0, x1, y1 = band_rect(i)
        patch = np.mean(lin[y0 + 40:y1 - 40, x0 + 12:x1 - 12].reshape(-1, 3), 0)  # mean: dithered texture
        ring = np.concatenate([lin[y0 + 40:y1 - 40, x0 - 12:x0 - 4].reshape(-1, 3),
                               lin[y0 + 40:y1 - 40, x1 + 4:x1 + 12].reshape(-1, 3)])
        ring = ring[ring[:, 1] >= np.percentile(ring[:, 1], 40)]
        v = patch / np.median(ring, 0)
        target = cam.srgb_to_linear(hex2rgb(h))
        de = float(np.linalg.norm(cam.linear_to_oklab(v) - cam.linear_to_oklab(target)))
        res.append(dict(target=h, measured="#%02x%02x%02x" % tuple(int(round(x)) for x in cam.linear_to_srgb(v)), dE=round(de, 4)))
    return res


async def show(c, idx, table, skip=False):
    await c.set_r39_table(table, skip_empty=skip)
    await c.upload_photo(r39.pack(idx), slot=0)
    return await c.wait_refresh(timeout=1200)


async def main():
    pal_path = Path(sys.argv[1])
    pal = dither.load_palette(pal_path)
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-pinkAB")
    out.mkdir(parents=True, exist_ok=True)
    test = make_test()
    cv2.imwrite(str(out / "target.png"), test[:, :, ::-1])
    # A: app estimate palette, default table
    app_pal = {r: cam.srgb_to_linear(hex2rgb("#%06x" % c)) for r, c in zip(r39.RECIPES, r39.APP_PALETTE)}
    idxA, tabA, prevA = dither.render(test, app_pal, table=r39.RECIPES)
    # B: measured palette, chosen table
    t0 = time.time()
    idxB, tabB, prevB = dither.render(test, pal)
    print("B table", tabB, [r39.describe(r) for r in tabB], f"{time.time() - t0:.0f}s", flush=True)
    cv2.imwrite(str(out / "A_preview.png"), prevA[:, :, ::-1])
    cv2.imwrite(str(out / "B_preview.png"), prevB[:, :, ::-1])
    # predicted (measured-palette) view of A
    predA = np.clip(cam.linear_to_srgb(np.array([pal.get(r, np.ones(3)) for r in tabA])[idxA]), 0, 255).astype(np.uint8)
    cv2.imwrite(str(out / "A_predicted_real.png"), predA[:, :, ::-1])
    c = await EpdClient().connect(timeout=30)
    report = {}
    for tag, idx, tab in (("A_app", idxA, tabA), ("B_measured", idxB, tabB)):
        st, dt = await show(c, idx, tab)
        print(tag, "refresh", st["state"], f"{dt:.0f}s", flush=True)
        await asyncio.sleep(3)
        shot = await asyncio.to_thread(cam.capture, out / f"{tag}.jpg")
        res = measure_bands(shot, out, tag)
        report[tag] = dict(table=tab, bands=res, mean_dE=round(float(np.mean([r["dE"] for r in res])), 4))
        print(tag, json.dumps(report[tag], ensure_ascii=False), flush=True)
    await c.close()
    json.dump(report, open(out / "report.json", "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print("done", out)


def remeasure(out: Path):
    rep = json.load(open(out / "report.json", encoding="utf-8"))
    for tag in rep:
        res = measure_bands(cv2.imread(str(out / f"{tag}.jpg")), out, tag)
        rep[tag]["bands"] = res
        rep[tag]["mean_dE"] = round(float(np.mean([r["dE"] for r in res])), 4)
        print(tag, rep[tag]["mean_dE"], [(r["target"], r["measured"], r["dE"]) for r in res])
    json.dump(rep, open(out / "report.json", "w", encoding="utf-8"), indent=1, ensure_ascii=False)


if __name__ == "__main__":
    if sys.argv[1] == "remeasure":
        remeasure(Path(sys.argv[2]))
    else:
        asyncio.run(main())
