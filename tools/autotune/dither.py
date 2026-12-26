"""Per-image R39 palette selection + Floyd-Steinberg dithering with the measured palette.

Usage (as module): frame, table, preview = render(rgb_image_HxWx3_uint8, palette64)
"""
import json
from pathlib import Path

import numpy as np

import cam
import r39

FACTORY = [0, 16, 32, 48]  # white, black, yellow, red: always kept (hull extremes)


def load_palette(path):
    rows = json.load(open(path, encoding="utf-8"))["palette"]
    return {r["recipe"]: np.array(r["linear"], float) for r in rows}


def fit_image(img, W=r39.W, H=r39.H):
    """Letterbox an RGB uint8 image into W x H on white."""
    import cv2
    h, w = img.shape[:2]
    s = min(W / w, H / h)
    nw, nh = max(1, int(round(w * s))), max(1, int(round(h * s)))
    small = cv2.resize(img, (nw, nh), interpolation=cv2.INTER_AREA)
    out = np.full((H, W, 3), 255, np.uint8)
    y0, x0 = (H - nh) // 2, (W - nw) // 2
    out[y0:y0 + nh, x0:x0 + nw] = small
    return out


def choose_table(lin_img, pal, k=16, min_sep=0.012, sample=40000, fixed=FACTORY):
    """Greedy: start from factory colours, add the recipe that most reduces mean Oklab
    nearest-colour error over (a sample of) image pixels. Near-duplicate recipes skipped."""
    rng = np.random.default_rng(0)
    px = lin_img.reshape(-1, 3)
    px = px[rng.choice(len(px), min(sample, len(px)), replace=False)]
    lab_px = cam.linear_to_oklab(px)
    cand = sorted(pal)
    lab_c = {r: cam.linear_to_oklab(pal[r]) for r in cand}
    chosen = [r for r in fixed if r in pal]
    best_d = np.min([np.linalg.norm(lab_px - lab_c[r], axis=1) for r in chosen], axis=0)
    while len(chosen) < k:
        best = None
        for r in cand:
            if r in chosen or min(np.linalg.norm(lab_c[r] - lab_c[c]) for c in chosen) < min_sep:
                continue
            d = np.minimum(best_d, np.linalg.norm(lab_px - lab_c[r], axis=1))
            score = d.mean()
            if best is None or score < best[0]:
                best = (score, r, d)
        if best is None:
            break
        chosen.append(best[1])
        best_d = best[2]
    while len(chosen) < k:  # pad with duplicates of white (never used twice by the ditherer)
        chosen.append(0)
    return chosen, float(best_d.mean())


def dither(lin_img, inks_lin, levels=64):
    """Serpentine Floyd-Steinberg; error diffused in linear RGB, nearest ink chosen in Oklab
    (via a levels^3 lookup table over linear RGB)."""
    H, W, _ = lin_img.shape
    inks_lin = np.asarray(inks_lin, float)
    inks_lab = cam.linear_to_oklab(inks_lin)
    g = (np.arange(levels) + 0.5) / levels
    grid = np.stack(np.meshgrid(g, g, g, indexing="ij"), -1).reshape(-1, 3)
    glab = cam.linear_to_oklab(grid)
    lut = np.argmin(((glab[:, None, :] - inks_lab[None]) ** 2).sum(-1), 1).astype(np.uint8)
    lut = lut.reshape(levels, levels, levels).tolist()
    ink = inks_lin.tolist()
    work = lin_img.astype(np.float64).tolist()
    idx = np.zeros((H, W), np.uint8)
    L1 = levels - 1
    for y in range(H):
        fwd = y % 2 == 0
        step = 1 if fwd else -1
        row = work[y]
        nxt = work[y + 1] if y + 1 < H else None
        out = idx[y]
        for x in (range(W) if fwd else range(W - 1, -1, -1)):
            r, gg, b = row[x]
            r = 0.0 if r < 0 else 1.0 if r > 1 else r
            gg = 0.0 if gg < 0 else 1.0 if gg > 1 else gg
            b = 0.0 if b < 0 else 1.0 if b > 1 else b
            k = lut[min(L1, int(r * levels))][min(L1, int(gg * levels))][min(L1, int(b * levels))]
            out[x] = k
            c = ink[k]
            er, eg, eb = r - c[0], gg - c[1], b - c[2]
            xn = x + step
            if 0 <= xn < W:
                p = row[xn]; p[0] += er * 0.4375; p[1] += eg * 0.4375; p[2] += eb * 0.4375
            if nxt is not None:
                xp = x - step
                if 0 <= xp < W:
                    p = nxt[xp]; p[0] += er * 0.1875; p[1] += eg * 0.1875; p[2] += eb * 0.1875
                p = nxt[x]; p[0] += er * 0.3125; p[1] += eg * 0.3125; p[2] += eb * 0.3125
                if 0 <= xn < W:
                    p = nxt[xn]; p[0] += er * 0.0625; p[1] += eg * 0.0625; p[2] += eb * 0.0625
    return idx


def dither_mbed(lin_img, solid_lin, eff_lin, levels=5):
    """Model-based error diffusion. A pixel's displayed colour is modelled as
    solid*(1-w) + effective*w, w = share of its causal neighbours (left, up-left, up, up-right)
    holding a different ink. Ink choice and diffused error both use that modelled colour."""
    H, W, _ = lin_img.shape
    solid_lin = np.asarray(solid_lin, float)
    eff_lin = np.asarray(eff_lin, float)
    K = len(solid_lin)
    ws = np.linspace(0, 1, levels)
    mix_lin = np.array([[solid_lin[k] * (1 - w) + eff_lin[k] * w for w in ws] for k in range(K)])  # K x L x 3
    mix_lab = cam.linear_to_oklab(np.clip(mix_lin, 1e-5, None))
    mix_lin, mix_lab = mix_lin.tolist(), mix_lab.tolist()
    work = lin_img.astype(np.float64).tolist()
    idx = np.zeros((H, W), np.int16)
    prev = [-1] * W
    cbrt = lambda v: v ** (1 / 3) if v > 0 else 0.0
    for y in range(H):
        fwd = y % 2 == 0
        step = 1 if fwd else -1
        row = work[y]
        nxt = work[y + 1] if y + 1 < H else None
        cur = [-1] * W
        for x in (range(W) if fwd else range(W - 1, -1, -1)):
            r, g, b = row[x]
            r = 0.0 if r < 0 else 1.0 if r > 1 else r
            g = 0.0 if g < 0 else 1.0 if g > 1 else g
            b = 0.0 if b < 0 else 1.0 if b > 1 else b
            l_ = cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b)
            m_ = cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b)
            s_ = cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b)
            L = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_
            A = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_
            B = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_
            nb = [cur[x - step] if 0 <= x - step < W else -1,
                  prev[x - 1] if x > 0 else -1, prev[x], prev[x + 1] if x + 1 < W else -1]
            nb = [n for n in nb if n >= 0]
            nn = len(nb)
            best, bk, bl = 1e9, 0, 0
            for k in range(K):
                lvl = 0 if nn == 0 else round((sum(1 for n in nb if n != k) / nn) * (levels - 1))
                c = mix_lab[k][lvl]
                d = (L - c[0]) ** 2 + (A - c[1]) ** 2 + (B - c[2]) ** 2
                if d < best:
                    best, bk, bl = d, k, lvl
            cur[x] = bk
            idx[y, x] = bk
            c = mix_lin[bk][bl]
            er, eg, eb = r - c[0], g - c[1], b - c[2]
            xn = x + step
            if 0 <= xn < W:
                p = row[xn]; p[0] += er * 0.4375; p[1] += eg * 0.4375; p[2] += eb * 0.4375
            if nxt is not None:
                xp = x - step
                if 0 <= xp < W:
                    p = nxt[xp]; p[0] += er * 0.1875; p[1] += eg * 0.1875; p[2] += eb * 0.1875
                p = nxt[x]; p[0] += er * 0.3125; p[1] += eg * 0.3125; p[2] += eb * 0.3125
                if 0 <= xn < W:
                    p = nxt[xn]; p[0] += er * 0.0625; p[1] += eg * 0.0625; p[2] += eb * 0.0625
        prev = cur
    return idx.astype(np.uint8)


def render(rgb, pal, table=None):
    lin = cam.srgb_to_linear(fit_image(rgb))
    if table is None:
        table, err = choose_table(lin, pal)
    inks = [pal.get(r, np.ones(3)) for r in table]
    idx = dither(lin, inks)
    preview = np.clip(cam.linear_to_srgb(np.array(inks)[idx]), 0, 255).astype(np.uint8)
    return idx, table, preview
