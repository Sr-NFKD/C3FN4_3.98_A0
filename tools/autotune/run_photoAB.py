"""Photo A/B on the panel: flat-field (white) frame, then each variant; scores blurred Oklab error.

python run_photoAB.py <palette64.json> <image> [variants...]
Add --fixed for the local DirectShow camera preset and white-border adjustment.
The live test replaces photo slot 0. Use rescore RUN for offline scoring.
variants: A (app palette, default table), B (measured palette, greedy table), C (B without near-grays),
G (--lut=RUN/inverse_lut.npy with its matching setup.json), H (calibrated fixed-table pairs)
"""
import asyncio
import json
import sys
import time
import zlib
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


def screen_window(shot):
    """Use the bezel only. At this angle some corner markers merge with the bezel."""
    corners = cam.find_window(shot)
    if corners is None:
        raise ValueError("Screen window missing; check the camera")
    return cam.warp(shot, corners, rotate180=True)


def lin_of(wp):
    return cam.srgb_to_linear(wp[:, :, ::-1])


def score(norm_lin, target_rgb, sigma=2.5):
    x0, y0, x1, y1 = PHOTO
    a = cv2.GaussianBlur(norm_lin.astype(np.float32), (0, 0), sigma)[y0 + 6:y1 - 6, x0 + 6:x1 - 6]
    t = cv2.GaussianBlur(cam.srgb_to_linear(target_rgb).astype(np.float32), (0, 0), sigma)[y0 + 6:y1 - 6, x0 + 6:x1 - 6]
    de = np.linalg.norm(cam.linear_to_oklab(np.clip(a, 0, 1.2)) - cam.linear_to_oklab(t), axis=-1)
    return float(de.mean()), float(np.percentile(de, 90)), de


def variant(name, page_rgb, pal, app_pal, mix=None, lut=None, lut_table=None):
    lin = cam.srgb_to_linear(page_rgb)
    if name == "H":
        from r39_pairs import render
        return add_fiducials(render(page_rgb)), list(r39.RECIPES), [pal[i] for i in r39.RECIPES]
    if name == "G":
        import run_charz
        if lut is None or lut_table is None:
            raise ValueError("G requires a calibrated LUT and its own 16-ink table")
        table = list(lut_table)
        if len(table) != 16 or table[:2] != [0, 16]:
            raise ValueError("Expected 16 inks starting with factory white, black")
        inks = [pal[r] for r in table]
        corrected = run_charz.apply_lut(page_rgb, lut)
        idx = dither.dither(cam.srgb_to_linear(corrected), inks)
        return add_fiducials(idx), table, inks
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


def fixed_window():
    """Bench camera only. Restore settings even when capture fails."""
    cap = cv2.VideoCapture(0, cv2.CAP_DSHOW)
    if not cap.isOpened():
        cap.release()
        raise RuntimeError("DirectShow camera 0 not available")
    props = [cv2.CAP_PROP_AUTO_EXPOSURE, cv2.CAP_PROP_AUTO_WB, cv2.CAP_PROP_WB_TEMPERATURE,
             cv2.CAP_PROP_GAIN, cv2.CAP_PROP_GAMMA, cv2.CAP_PROP_EXPOSURE]
    old = []
    try:
        cap.set(cv2.CAP_PROP_FRAME_WIDTH, 1920)
        cap.set(cv2.CAP_PROP_FRAME_HEIGHT, 1080)
        old = [cap.get(prop) for prop in props]
        for prop, value in zip(props, [.25, 0, 4600, 0, 160, -5]):
            cap.set(prop, value)
        for _ in range(24):
            cap.read()
        frames = [img for ok, img in (cap.read() for _ in range(9)) if ok]
        if not frames:
            raise RuntimeError("No camera frames")
        return screen_window(np.rint(np.mean(frames, axis=0)).astype(np.uint8))
    finally:
        for prop, value in reversed(list(zip(props, old))):
            cap.set(prop, value)
        cap.release()


def border_gain(norm):
    """Estimate residual drift on the four white margins, excluding markers."""
    y, x = np.mgrid[:r39.H, :r39.W]
    horizontal = ((y >= 27) & (y < 43)) | ((y >= 509) & (y < 525))
    vertical = ((x >= 27) & (x < 43)) | ((x >= 725) & (x < 741))
    region = (horizontal & (x >= 70) & (x < 698)) | (vertical & (y >= 70) & (y < 482))
    gain = np.median(norm[region], axis=0)
    if not np.isfinite(gain).all() or (gain < .7).any() or (gain > 1.3).any():
        raise ValueError(f"White border changed too much: {gain}")
    return gain


def evaluate(out, name, wp, white_map, page, fixed=False):
    # Each window can have a slightly different fit. Use the same target for
    # every method, never a homography obtained from another exposure.
    warp, cc = ecc_align(wp, page)
    x, y, u, v = PHOTO
    corners = np.array([[[x, y], [u, y], [u, v], [x, v]]], np.float32)
    displaced = cv2.perspectiveTransform(corners, warp)
    if (not np.isfinite(cc) or cc < 0.78 or not np.isfinite(displaced).all()
            or np.abs(displaced - corners).max() > 42
            or (displaced < 0).any() or (displaced >= [r39.W, r39.H]).any()):
        raise ValueError(f"{name}: unreliable registration (ECC {cc:.3f}), not scored")
    light = apply_align(white_map, warp)
    norm = apply_align(lin_of(wp), warp) / np.maximum(light, 0.01)
    gain = border_gain(norm) if fixed else np.ones(3)
    norm /= gain
    m, p90, de = score(norm, page)
    cv2.imwrite(str(out / f"{name}_normalized.png"), np.rint(cam.linear_to_srgb(norm)).astype(np.uint8)[:, :, ::-1])
    cv2.imwrite(str(out / f"{name}_error.png"), np.clip(de / 0.3 * 255, 0, 255).astype(np.uint8))
    print(f"{name}: ECC {cc:.3f} mean dE {m:.4f} p90 {p90:.4f}", flush=True)
    return dict(mean_dE=round(m, 4), p90_dE=round(p90, 4), ecc=round(cc, 4),
                warp=warp.tolist(), fixed=fixed, gain=gain.tolist())


def flat_white(wp):
    return cv2.GaussianBlur(lin_of(wp).astype(np.float32), (0, 0), 8)


def rescore(out: Path, ref=None):
    """Legacy ref argument accepted. Every shot is now fitted to target.png."""
    page = cv2.imread(str(out / "target.png"))[:, :, ::-1]
    def window(name):
        # Old *_warped.png files include unstable marker refinement. Only
        # fixed-preset runs store window-only PNGs, with no room background.
        if (out / "white.jpg").is_file():
            return screen_window(cv2.imread(str(out / f"{name}.jpg")))
        return cv2.imread(str(out / f"{name}_warped.png"))

    white_map = flat_white(window("white"))
    report = out / "report.json"
    rep = json.loads(report.read_text(encoding="utf-8"))
    for name in rep:
        rep[name].update(evaluate(out, name, window(name), white_map, page, rep[name].get("fixed", False)))
    report.write_text(json.dumps(rep, indent=1, ensure_ascii=False), encoding="utf-8")
    return rep


async def main():
    pal = dither.load_palette(sys.argv[1])
    src = cv2.imread(sys.argv[2])[:, :, ::-1]
    opts = [a for a in sys.argv[3:] if a.startswith("--")]
    names = [a for a in sys.argv[3:] if not a.startswith("--")] or ["A", "B", "C"]
    fixed = "--fixed" in opts
    mix = None
    lut = lut_table = None
    for o in opts:
        if o.startswith("--mix="):
            mix = json.load(open(o[6:], encoding="utf-8"))
        if o.startswith("--lut="):
            path = Path(o[6:])
            lut = np.load(path, allow_pickle=False)
            lut_table = json.loads(path.with_name("setup.json").read_text(encoding="utf-8"))["table"]
    if "G" in names and lut_table is None:
        raise ValueError("G requires --lut=RUN/inverse_lut.npy")
    if not set(names) <= set("ABCDFGH"):
        raise ValueError("Unknown variant")
    if ("D" in names or "F" in names) and mix is None:
        raise ValueError("D and F require --mix=FILE")
    app_pal = {r: cam.srgb_to_linear([(c >> 16) & 255, (c >> 8) & 255, c & 255]) for r, c in zip(r39.RECIPES, r39.APP_PALETTE)}
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-photoAB")
    out.mkdir(parents=True, exist_ok=True)
    page = compose(src)
    cv2.imwrite(str(out / "target.png"), page[:, :, ::-1])
    c = await EpdClient().connect(timeout=30)

    async def show(idx, table, tag):
        if await c.set_r39_table(table, skip_empty=False) != (table, 0):
            raise RuntimeError("Palette readback failed")
        frame = r39.pack(idx)
        await c.upload_photo_retry(frame, slot=0)
        st, dt = await c.wait_refresh_retry(timeout=1200)
        if (st["state"] != 3 or st["err"] or st["crc"] != zlib.crc32(frame)
                or await c.set_r39_table() != (table, 0)):
            raise RuntimeError(f"{tag}: refresh or palette failure: {st}")
        await asyncio.sleep(3)
        if fixed:
            wp = await asyncio.to_thread(fixed_window)
        else:
            shot = await asyncio.to_thread(cam.capture, out / f"{tag}.jpg")
            wp = screen_window(shot)
        cv2.imwrite(str(out / f"{tag}_warped.png"), wp)
        print(f"{tag}: refresh {st['state']} {dt:.0f}s", flush=True)
        return wp

    try:
        await c.request(1, b"\x01")  # negotiate actual R39 status length
        white_idx = add_fiducials(np.zeros((r39.H, r39.W), np.uint8))
        white_map = flat_white(await show(white_idx, list(r39.RECIPES), "white"))
        np.save(out / "white_map.npy", white_map)
        report = {}
        for name in names:
            idx, table, inks = variant(name, page, pal, app_pal, mix, lut, lut_table)
            print(name, "table", table, flush=True)
            prev = np.rint(cam.linear_to_srgb(np.array(inks)[idx])).astype(np.uint8)
            cv2.imwrite(str(out / f"{name}_predicted.png"), prev[:, :, ::-1])
            wp = await show(idx, table, name)
            report[name] = dict(table=table, desc=[r39.describe(r) for r in table],
                                **evaluate(out, name, wp, white_map, page, fixed))
            (out / "report.json").write_text(json.dumps(report, indent=1, ensure_ascii=False), encoding="utf-8")
    finally:
        await c.close()
    print("done", out)


if __name__ == "__main__":
    if sys.argv[1] == "rescore":
        rescore(Path(sys.argv[2]), *(sys.argv[3:4]))
    else:
        asyncio.run(main())
