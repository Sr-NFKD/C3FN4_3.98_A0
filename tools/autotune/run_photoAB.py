"""Photo A/B on the panel: flat-field (white) frame, then each variant; scores blurred Oklab error.

python run_photoAB.py <palette64.json> <image> [variants...]
variants: A (app palette, default table), B (measured palette, greedy table), C (B without near-grays)
"""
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

M_ = 50          # white margin around the photo
FID = 20         # fiducial square size
FIDS = [(15, 15), (r39.W - 15 - FID, 15), (r39.W - 15 - FID, r39.H - 15 - FID), (15, r39.H - 15 - FID)]
PHOTO = (M_, M_, r39.W - M_, r39.H - M_)


def fid_rect(r, c):
    x, y = FIDS[c]
    return x, y, x + FID, y + FID


FID_CELLS = [(0, i, 1, "fid") for i in range(4)]


def compose(photo_rgb):
    """Native-size RGB target: white page, letterboxed photo in PHOTO box."""
    x0, y0, x1, y1 = PHOTO
    page = np.full((r39.H, r39.W, 3), 255, np.uint8)
    page[y0:y1, x0:x1] = dither.fit_image(photo_rgb, x1 - x0, y1 - y0)
    return page


def add_fiducials(idx):
    for c in range(4):
        x0, y0, x1, y1 = fid_rect(0, c)
        idx[y0:y1, x0:x1] = 1  # index 1 -> factory black in every table we use
    return idx


def register(shot):
    win = cam.find_window(shot)[[2, 3, 0, 1]]  # panel mounted 180 deg in camera view
    M, n = cam.refine_by_patches(shot, win, FID_CELLS, fid_rect, min_frac=0.4)
    return cam.warp_h(shot, M), n


def lin_of(wp):
    return cam.srgb_to_linear(wp[:, :, ::-1])


def score(norm_lin, target_rgb, sigma=2.5):
    x0, y0, x1, y1 = PHOTO
    a = cv2.GaussianBlur(norm_lin.astype(np.float32), (0, 0), sigma)[y0 + 6:y1 - 6, x0 + 6:x1 - 6]
    t = cv2.GaussianBlur(cam.srgb_to_linear(target_rgb).astype(np.float32), (0, 0), sigma)[y0 + 6:y1 - 6, x0 + 6:x1 - 6]
    de = np.linalg.norm(cam.linear_to_oklab(np.clip(a, 0, 1.2)) - cam.linear_to_oklab(t), axis=-1)
    return float(de.mean()), float(np.percentile(de, 90)), de


def variant(name, page_rgb, pal, app_pal, mix=None):
    lin = cam.srgb_to_linear(page_rgb)
    if name in ("D", "F"):  # fixed table from the mixing fit
        table = list(mix["table"])
        eff = [np.clip(np.array(r["effective"]), 0.0, 1.0) for r in mix["inks"]]
        solid = [np.array(r["solid"]) for r in mix["inks"]]
        if name == "D":  # dither with effective (checkerboard-fitted) colours only
            idx = dither.dither(lin, eff)
            return add_fiducials(idx), table, eff
        idx = dither.dither_mbed(lin, solid, eff)  # F: neighbourhood model solid<->effective
        return add_fiducials(idx), table, [(s + e) / 2 for s, e in zip(solid, eff)]
    if name == "A":
        table = list(r39.RECIPES)
        inks = [app_pal[r] for r in table]
    else:
        excl = set()
        if name == "C":  # drop near-neutral light greys that steal pastel pixels
            excl = {r for r in pal if r % 16 and cam.linear_to_oklab(pal[r])[0] > 0.9
                    and np.hypot(*cam.linear_to_oklab(pal[r])[1:]) < 0.012}
        cand = {r: v for r, v in pal.items() if r not in excl}
        table, _ = dither.choose_table(lin, cand)
        inks = [pal[r] for r in table]
    # factory black must sit at index 1 for the fiducials
    if table[1] != 16:
        j = table.index(16)
        table[1], table[j] = table[j], table[1]
        inks[1], inks[j] = inks[j], inks[1]
    idx = dither.dither(lin, inks)
    return add_fiducials(idx), table, inks


def ecc_align(wp, template_rgb):
    """Refine registration of a window-warped capture against the expected picture (ECC homography)."""
    g = lambda im: cv2.GaussianBlur(cv2.cvtColor(im, cv2.COLOR_BGR2GRAY).astype(np.float32) / 255, (0, 0), 2)
    warp = np.eye(3, dtype=np.float32)
    crit = (cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_COUNT, 200, 1e-6)
    cc, warp = cv2.findTransformECC(g(template_rgb[:, :, ::-1].copy()), g(wp), warp, cv2.MOTION_HOMOGRAPHY, crit, None, 5)
    return warp, cc


def apply_align(wp, warp):
    return cv2.warpPerspective(wp, warp, (r39.W, r39.H), flags=cv2.INTER_LINEAR + cv2.WARP_INVERSE_MAP)


def rescore(out: Path, ref="B"):
    """Offline: one ECC homography (camera is fixed) from the ref shot, applied to every capture."""
    page = cv2.imread(str(out / "target.png"))[:, :, ::-1]
    win_shots = {}
    for f in out.glob("*.jpg"):
        shot = cv2.imread(str(f))
        win = cam.find_window(shot)[[2, 3, 0, 1]]
        M0 = cv2.getPerspectiveTransform(win, np.array([[0, 0], [r39.W - 1, 0], [r39.W - 1, r39.H - 1], [0, r39.H - 1]], np.float32))
        win_shots[f.stem] = cam.warp_h(shot, M0)
    pred = cv2.imread(str(out / f"{ref}_predicted.png"))[:, :, ::-1]
    warp, cc = ecc_align(win_shots[ref], pred)
    print(f"ECC on {ref}: cc={cc:.3f}")
    white = apply_align(win_shots["white"], warp)
    wl = lin_of(white)
    for x0, y0, x1, y1 in [fid_rect(0, i) for i in range(4)]:
        wl[max(0, y0 - 6):y1 + 6, max(0, x0 - 6):x1 + 6] = np.nan
    wl = np.where(np.isnan(wl), np.nanmedian(wl, axis=(0, 1)), wl)
    white_map = cv2.GaussianBlur(wl.astype(np.float32), (0, 0), 6)
    rep = json.load(open(out / "report.json", encoding="utf-8"))
    for name in rep:
        al = apply_align(win_shots[name], warp)
        norm = lin_of(al) / white_map
        cv2.imwrite(str(out / f"{name}_normalized.png"), np.clip(cam.linear_to_srgb(norm), 0, 255).astype(np.uint8)[:, :, ::-1])
        m, p90, de = score(norm, page)
        rep[name].update(mean_dE=round(m, 4), p90_dE=round(p90, 4))
        cv2.imwrite(str(out / f"{name}_error.png"), np.clip(de / 0.3 * 255, 0, 255).astype(np.uint8))
        print(name, f"mean dE {m:.4f}  p90 {p90:.4f}")
    json.dump(rep, open(out / "report.json", "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    return rep


async def main():
    pal = dither.load_palette(sys.argv[1])
    src = cv2.imread(sys.argv[2])[:, :, ::-1]
    opts = [a for a in sys.argv[3:] if a.startswith("--")]
    names = [a for a in sys.argv[3:] if not a.startswith("--")] or ["A", "B", "C"]
    mix = None
    for o in opts:
        if o.startswith("--mix="):
            mix = json.load(open(o[6:], encoding="utf-8"))
    app_pal = {r: cam.srgb_to_linear([(c >> 16) & 255, (c >> 8) & 255, c & 255]) for r, c in zip(r39.RECIPES, r39.APP_PALETTE)}
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-photoAB")
    out.mkdir(parents=True, exist_ok=True)
    page = compose(src)
    cv2.imwrite(str(out / "target.png"), page[:, :, ::-1])
    c = await EpdClient().connect(timeout=30)

    async def show(idx, table, tag):
        await c.set_r39_table(table, skip_empty=False)
        await c.upload_photo(r39.pack(idx), slot=0)
        st, dt = await c.wait_refresh(timeout=1200)
        await asyncio.sleep(3)
        shot = await asyncio.to_thread(cam.capture, out / f"{tag}.jpg")
        wp, n = register(shot)
        cv2.imwrite(str(out / f"{tag}_warped.png"), wp)
        print(f"{tag}: refresh {st['state']} {dt:.0f}s, fiducials {n}", flush=True)
        return wp

    # flat field: all white + fiducials
    white_idx = add_fiducials(np.zeros((r39.H, r39.W), np.uint8))
    wp_white = await show(white_idx, list(r39.RECIPES), "white")
    wl = lin_of(wp_white)
    for x0, y0, x1, y1 in [fid_rect(0, i) for i in range(4)]:
        wl[max(0, y0 - 6):y1 + 6, max(0, x0 - 6):x1 + 6] = np.nan
    wl = np.where(np.isnan(wl), np.nanmedian(wl, axis=(0, 1)), wl)
    white_map = cv2.GaussianBlur(wl.astype(np.float32), (0, 0), 6)
    np.save(out / "white_map.npy", white_map)
    report = {}
    for name in names:
        t0 = time.time()
        idx, table, inks = variant(name, page, pal, app_pal, mix)
        print(name, "table", table, f"{time.time() - t0:.1f}s", flush=True)
        prev = np.clip(cam.linear_to_srgb(np.array(inks)[idx]), 0, 255).astype(np.uint8)
        cv2.imwrite(str(out / f"{name}_predicted.png"), prev[:, :, ::-1])
        wp = await show(idx, table, name)
        if name == names[0]:
            ecc_warp, cc = ecc_align(wp, prev)
            print(f"ECC cc={cc:.3f}", flush=True)
            wl = lin_of(apply_align(wp_white, ecc_warp))
            for x0, y0, x1, y1 in [fid_rect(0, i) for i in range(4)]:
                wl[max(0, y0 - 6):y1 + 6, max(0, x0 - 6):x1 + 6] = np.nan
            wl = np.where(np.isnan(wl) | (wl <= 0), np.nanmedian(wl, axis=(0, 1)), wl)
            white_map = cv2.GaussianBlur(wl.astype(np.float32), (0, 0), 6)
        wp = apply_align(wp, ecc_warp)
        norm = lin_of(wp) / white_map
        cv2.imwrite(str(out / f"{name}_normalized.png"), np.clip(cam.linear_to_srgb(norm), 0, 255).astype(np.uint8)[:, :, ::-1])
        m, p90, _ = score(norm, page)
        report[name] = dict(table=table, desc=[r39.describe(r) for r in table], mean_dE=round(m, 4), p90_dE=round(p90, 4))
        print(name, f"mean dE {m:.4f}  p90 {p90:.4f}", flush=True)
        json.dump(report, open(out / "report.json", "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    await c.close()
    print("done", out)


if __name__ == "__main__":
    if sys.argv[1] == "rescore":
        rescore(Path(sys.argv[2]), *(sys.argv[3:4]))
    else:
        asyncio.run(main())
