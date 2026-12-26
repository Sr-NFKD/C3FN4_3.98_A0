"""Round 2: measure all 64 R39 recipes in 5 pages with one uploaded index image.

Needs autotune firmware (cmd 0x16 SET_R39_TABLE).  The index image is uploaded once; each page
only rewrites the 16-entry recipe table and triggers REFRESH, then the webcam photographs it.
"""
import asyncio
import json
import sys
import time
from pathlib import Path

import cv2
import numpy as np

import cam
import r39
from epd_ble import EpdClient

COLS, ROWS = 6, 5
MX, MY, PAD = 40, 36, 12
SKIP = "--all-passes" not in sys.argv
REFS = {1: 16, 2: 32, 3: 48}  # index -> factory black / yellow / red (index 0 = white background)


def rect(r, c):
    cw, ch = (r39.W - 2 * MX) // COLS, (r39.H - 2 * MY) // ROWS
    x0, y0 = MX + c * cw, MY + r * ch
    return x0 + PAD, y0 + PAD, x0 + cw - PAD, y0 + ch - PAD


def layout():
    order = list(range(1, 16))
    pos = order + order[::-1][7:] + order[::-1][:7]  # second copy shifted -> different neighbours/positions
    img = np.zeros((r39.H, r39.W), np.uint8)
    cells = []
    for n, k in enumerate(pos):
        r, c = divmod(n, COLS)
        x0, y0, x1, y1 = rect(r, c)
        img[y0:y1, x0:x1] = k
        cells.append((r, c, k, "solid"))
    return img, cells


def pages():
    tests = [x for x in range(64) if x % 16]  # 60 non-factory recipes
    out = []
    for p in range(5):
        table = [0, 16, 32, 48] + tests[p * 12:(p + 1) * 12]
        out.append(table)
    return out


def measure_page(img_bgr, cells, table, out: Path, tag: str, rotate=None):
    """rotate=None: try 0/180 degrees and keep the one where duplicate patches agree best."""
    if rotate is None:
        best = None
        for rot in (False, True):
            res, n = measure_page(img_bgr, cells, table, out, tag, rotate=rot)
            by = {}
            for x in res:
                by.setdefault(x["idx"], []).append(cam.linear_to_oklab(np.array(x["lin_lw"])))
            score = sum(float(np.linalg.norm(v[0] - v[-1])) for v in by.values())
            if best is None or score < best[0]:
                best = (score, res, n, rot)
        print(f"  {tag}: rotate180={best[3]} dup-score {best[0]:.3f}")
        measure_page(img_bgr, cells, table, out, tag, rotate=best[3])  # rewrite warped image
        return best[1], best[2]
    win = cam.find_window(img_bgr)
    if win is None:
        raise RuntimeError("bezel window not found")
    if rotate:
        win = win[[2, 3, 0, 1]]
    M, n = cam.refine_by_patches(img_bgr, win, cells, rect)
    wp = cam.warp_h(img_bgr, M)
    cv2.imwrite(str(out / f"{tag}_warped.png"), wp)
    lin_raw = cam.srgb_to_linear(wp[:, :, ::-1])
    res = []
    for r, c, k, pat in cells:
        x0, y0, x1, y1 = rect(r, c)
        dx, dy = int((x1 - x0) * 0.25), int((y1 - y0) * 0.25)
        patch = np.median(lin_raw[y0 + dy:y1 - dy, x0 + dx:x1 - dx].reshape(-1, 3), 0)
        g = 8  # ring 5..13 px outside the patch, inside the 24 px gap
        oy0, oy1, ox0, ox1 = max(0, y0 - 13), y1 + 13, max(0, x0 - 13), x1 + 13
        outer = lin_raw[oy0:oy1, ox0:ox1]
        m = np.ones(outer.shape[:2], bool)
        m[max(0, y0 - 5 - oy0):y1 + 5 - oy0, max(0, x0 - 5 - ox0):x1 + 5 - ox0] = False
        ring = outer[m]
        ring = ring[ring[:, 1] >= np.percentile(ring[:, 1], 40)]
        lw = patch / np.median(ring, 0)
        res.append(dict(r=r, c=c, idx=k, recipe=table[k], desc=r39.describe(table[k]),
                        lin_lw=lw.tolist(), lin_raw=patch.tolist(), page=tag))
    return res, n


def summarize(all_res, out: Path):
    by = {}
    for p in all_res:
        by.setdefault(p["recipe"], []).append(np.array(p["lin_lw"]))
    white = np.mean([v for v in by.get(0, [np.ones(3)])], 0) if 0 in by else np.ones(3)
    rows = []
    for rec in sorted(by):
        v = np.array(by[rec]) / white
        lab = cam.linear_to_oklab(v)
        mean = v.mean(0)
        L, a, b = cam.linear_to_oklab(mean)
        srgb = cam.linear_to_srgb(mean)
        rows.append(dict(recipe=rec, desc=r39.describe(rec), n=len(v),
                         srgb_hex="#%02x%02x%02x" % tuple(int(round(x)) for x in srgb),
                         linear=mean.round(4).tolist(), oklab=[round(L, 4), round(a, 4), round(b, 4)],
                         spread_dE=round(float(np.max(np.linalg.norm(lab - lab.mean(0), axis=1))), 4)))
    rows.insert(0, dict(recipe=0, desc=r39.describe(0), n=0, srgb_hex="#ffffff", linear=[1.0, 1.0, 1.0],
                        oklab=[1.0, 0.0, 0.0], spread_dE=0.0))
    json.dump(dict(palette=rows), open(out / "palette64.json", "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    # swatch sheet 4 families x 16 steps
    sw = np.full((4 * 70, 16 * 70, 3), 255, np.uint8)
    for r in rows:
        f, s = divmod(r["recipe"], 16)
        h = r["srgb_hex"]
        sw[f * 70 + 4:f * 70 + 66, s * 70 + 4:s * 70 + 66] = [int(h[5:7], 16), int(h[3:5], 16), int(h[1:3], 16)]
    cv2.imwrite(str(out / "palette64.png"), sw)
    for r in rows:
        print(f"{r['recipe']:>3} {r['desc']:<26} {r['srgb_hex']} n={r['n']} spread={r['spread_dE']:.3f}")
    return rows


def remeasure(out: Path):
    lay = json.load(open(out / "layout.json"))
    cells = [tuple(c) for c in lay["cells"]]
    plist = lay["pages"]
    all_res = []
    shots = sorted(out.glob("p*_page*.jpg"), key=lambda p: int(p.stem.split("_")[0][1:]))
    for f in shots:
        n, p = int(f.stem.split("_")[0][1:]), int(f.stem.split("page")[1])
        res, _ = measure_page(cv2.imread(str(f)), cells, plist[p], out, f.stem)
        for x in res:
            x["shot"] = n
        all_res += res
    json.dump(all_res, open(out / "patches.json", "w"), indent=1, ensure_ascii=False)
    last = max(x["shot"] for x in all_res)
    rep = [x for x in all_res if x["shot"] == last]
    base = [x for x in all_res if x["shot"] == 0]
    d = [np.linalg.norm(cam.linear_to_oklab(np.array(a["lin_lw"])) - cam.linear_to_oklab(np.array(b["lin_lw"])))
         for a, b in zip(base, rep)]
    print(f"repeatability page0: mean dE {np.mean(d):.4f}  max {np.max(d):.4f}")
    return summarize([x for x in all_res if x["shot"] < last], out)


async def main(args):
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-pages64") if SKIP else Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-pages64-all60")
    out.mkdir(parents=True, exist_ok=True)
    logf = open(out / "log.txt", "a", encoding="utf-8")

    def log(*a):
        s = " ".join(map(str, a))
        print(s, flush=True)
        logf.write(time.strftime("%H:%M:%S ") + s + "\n")
        logf.flush()

    img, cells = layout()
    json.dump(dict(cols=COLS, rows=ROWS, mx=MX, my=MY, pad=PAD, cells=cells, pages=pages()),
              open(out / "layout.json", "w"), indent=1)
    c = await EpdClient().connect(timeout=30)
    log("connected")
    if "--no-upload" not in args:
        await c.set_r39_table(pages()[0], skip_empty=SKIP)
        await c.upload_photo(r39.pack(img), slot=0)
        st, dt = await c.wait_refresh(timeout=1200)
        log("page0 via upload", st["state"], f"{dt:.0f}s")
        first_done = True
    else:
        first_done = False
    all_res = []
    plist = pages()
    seq = list(range(5)) + [0]  # repeat page 0 at the end for repeatability
    for n, p in enumerate(seq):
        table = plist[p]
        if not (n == 0 and first_done):
            await c.set_r39_table(table, skip_empty=SKIP)
            await c.refresh()
            st, dt = await c.wait_refresh(timeout=1200)
            log(f"page{p} refresh state={st['state']} {dt:.0f}s")
        await asyncio.sleep(3)
        shot = await asyncio.to_thread(cam.capture, out / f"p{n}_page{p}.jpg")
        res, matches = measure_page(shot, cells, table, out, f"p{n}_page{p}")
        log(f"page{p} measured, patch matches {matches}")
        for x in res:
            x["shot"] = n
        all_res += res
        json.dump(all_res, open(out / "patches.json", "w"), indent=1, ensure_ascii=False)
    await c.close()
    rep = [x for x in all_res if x["shot"] == len(seq) - 1]
    base = [x for x in all_res if x["shot"] == 0]
    d = [np.linalg.norm(cam.linear_to_oklab(np.array(a["lin_lw"])) - cam.linear_to_oklab(np.array(b["lin_lw"])))
         for a, b in zip(base, rep)]
    log(f"repeatability page0: mean dE {np.mean(d):.4f}  max {np.max(d):.4f}")
    summarize([x for x in all_res if x["shot"] < len(seq) - 1], out)
    log("done", out)


if __name__ == "__main__":
    if len(sys.argv) > 2 and sys.argv[1] == "remeasure":
        remeasure(Path(sys.argv[2]))
    else:
        asyncio.run(main(sys.argv[1:]))

