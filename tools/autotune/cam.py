"""Webcam capture + panel localisation + patch colour measurement."""
import time

import cv2
import numpy as np

from r39 import W, H


def capture(path=None, n=8, warm=15, index=0, size=(1920, 1080)):
    cap = cv2.VideoCapture(index, cv2.CAP_MSMF)
    cap.set(cv2.CAP_PROP_FRAME_WIDTH, size[0])
    cap.set(cv2.CAP_PROP_FRAME_HEIGHT, size[1])
    for _ in range(warm):
        cap.read()
    acc = None
    got = 0
    for _ in range(n):
        ok, f = cap.read()
        if not ok:
            continue
        acc = f.astype(np.float32) if acc is None else acc + f
        got += 1
        time.sleep(0.03)
    cap.release()
    if not got:
        raise RuntimeError("camera read failed")
    img = np.clip(acc / got, 0, 255).astype(np.uint8)
    if path:
        cv2.imwrite(str(path), img)
    return img


def find_panel(img):
    """Return 4 corners (tl, tr, br, bl) of the bright active area inside the dark bezel."""
    g = cv2.cvtColor(img, cv2.COLOR_BGR2GRAY)
    g = cv2.GaussianBlur(g, (5, 5), 0)
    _, th = cv2.threshold(g, 0, 255, cv2.THRESH_BINARY + cv2.THRESH_OTSU)
    cnts, _ = cv2.findContours(th, cv2.RETR_LIST, cv2.CHAIN_APPROX_SIMPLE)
    best = None
    for c in sorted(cnts, key=cv2.contourArea, reverse=True)[:10]:
        peri = cv2.arcLength(c, True)
        ap = cv2.approxPolyDP(c, 0.02 * peri, True)
        if len(ap) == 4 and cv2.isContourConvex(ap):
            best = ap.reshape(4, 2).astype(np.float32)
            break
    if best is None:
        return None
    s, d = best.sum(1), np.diff(best, axis=1).ravel()
    return np.array([best[s.argmin()], best[d.argmin()], best[s.argmax()], best[d.argmax()]], np.float32)


def _order(pts):
    pts = np.asarray(pts, np.float32)
    s, d = pts.sum(1), np.diff(pts, axis=1).ravel()
    return np.array([pts[s.argmin()], pts[d.argmin()], pts[s.argmax()], pts[d.argmax()]], np.float32)


def find_window(img, dark=80):
    """Inner edge of the black bezel (the visible window), as 4 ordered corners."""
    g = cv2.GaussianBlur(cv2.cvtColor(img, cv2.COLOR_BGR2GRAY), (5, 5), 0)
    m = (g < dark).astype(np.uint8) * 255
    m = cv2.morphologyEx(m, cv2.MORPH_CLOSE, np.ones((7, 7), np.uint8))
    cnts, hier = cv2.findContours(m, cv2.RETR_CCOMP, cv2.CHAIN_APPROX_NONE)
    if hier is None:
        return None
    hier = hier[0]
    best, best_area = None, 0
    for i, c in enumerate(cnts):
        if hier[i][3] < 0:
            continue  # want holes (children)
        a = cv2.contourArea(c)
        if a > best_area:
            best, best_area = c, a
    if best is None or best_area < 0.02 * img.shape[0] * img.shape[1]:
        return None
    hull = cv2.convexHull(best)
    for eps in np.linspace(0.01, 0.1, 30):
        ap = cv2.approxPolyDP(hull, eps * cv2.arcLength(hull, True), True)
        if len(ap) == 4:
            return _order(ap.reshape(4, 2))
    rect = cv2.boxPoints(cv2.minAreaRect(best))
    return _order(rect)


def refine_by_patches(img, corners, cells, rect_fn, min_frac=0.3):
    """Warp with rough corners, detect non-white patches, then fit an exact homography
    camera -> native using detected patch centroids vs expected centres."""
    dst = np.array([[0, 0], [W - 1, 0], [W - 1, H - 1], [0, H - 1]], np.float32)
    M0 = cv2.getPerspectiveTransform(corners, dst)
    wp = cv2.warpPerspective(img, M0, (W, H), flags=cv2.INTER_AREA)
    lab = cv2.cvtColor(wp, cv2.COLOR_BGR2LAB).astype(np.float32)
    bg = np.median(lab[H // 2 - 5:H // 2 + 5, :20].reshape(-1, 3), 0)  # left margin ~ white
    diff = np.linalg.norm(lab - bg, axis=2)
    mask = (diff > 18).astype(np.uint8)
    mask = cv2.morphologyEx(mask, cv2.MORPH_OPEN, np.ones((5, 5), np.uint8))
    n, lbl, stats, cent = cv2.connectedComponentsWithStats(mask)
    exp = []
    for r, c, k, _ in cells:
        x0, y0, x1, y1 = rect_fn(r, c)
        exp.append(((x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) * (y1 - y0)))
    src_pts, dst_pts = [], []
    for i in range(1, n):
        area = stats[i, cv2.CC_STAT_AREA]
        cx, cy = cent[i]
        j = int(np.argmin([(cx - e[0]) ** 2 + (cy - e[1]) ** 2 for e in exp]))
        ex, ey, ea = exp[j]
        if min_frac * ea < area < 1.6 * ea and abs(cx - ex) < 80 and abs(cy - ey) < 80:
            # use the component's bounding-box corners too: keeps the fit 2-D even for a single row
            l, t, w, h = stats[i, :4]
            x0, y0, x1, y1 = rect_fn(*cells[j][:2])
            src_pts += [(cx, cy), (l, t), (l + w, t), (l + w, t + h), (l, t + h)]
            dst_pts += [(ex, ey), (x0, y0), (x1, y1 - (y1 - y0)), (x1, y1), (x0, y1)]
    if len(src_pts) < 6 * 5 // 2:
        return M0, len(src_pts) // 5
    src = cv2.perspectiveTransform(np.array([src_pts], np.float32), np.linalg.inv(M0))[0]
    M, _ = cv2.findHomography(src, np.array(dst_pts, np.float32), cv2.RANSAC, 4.0)
    if M is None:
        return M0, 0
    return M, len(src_pts) // 5


def flat_field(warped_bgr, rects, pad=8, border=14, deg=3):
    """Fit a smooth illumination map (linear RGB) to the white gaps between patches."""
    lin = srgb_to_linear(warped_bgr[:, :, ::-1])
    m = np.ones((H, W), bool)
    for x0, y0, x1, y1 in rects:
        m[max(0, y0 - pad):y1 + pad, max(0, x0 - pad):x1 + pad] = False
    m[:border, :] = m[-border:, :] = False
    m[:, :border] = m[:, -border:] = False
    # drop dark outliers (bezel shadow / rounded corners)
    gl = lin[..., 1]
    thr = np.percentile(gl[m], 20) * 0.85
    m &= gl > thr
    ys, xs = np.nonzero(m)
    sel = np.random.default_rng(0).choice(len(xs), min(20000, len(xs)), replace=False)
    xs, ys = xs[sel], ys[sel]
    u, v = xs / W * 2 - 1, ys / H * 2 - 1
    terms = [(i, j) for i in range(deg + 1) for j in range(deg + 1 - i)]
    A = np.stack([u ** i * v ** j for i, j in terms], 1)
    yy, xx = np.mgrid[0:H, 0:W]
    U, V = xx / W * 2 - 1, yy / H * 2 - 1
    Afull = np.stack([U ** i * V ** j for i, j in terms], -1)
    illum = np.empty_like(lin)
    resid = []
    for ch in range(3):
        b = lin[ys, xs, ch]
        coef, *_ = np.linalg.lstsq(A, b, rcond=None)
        illum[..., ch] = Afull @ coef
        resid.append(float(np.std(b - A @ coef) / np.mean(b)))
    return np.clip(illum, 1e-4, None), [round(r, 4) for r in resid]


def warp_h(img, M):
    return cv2.warpPerspective(img, M, (W, H), flags=cv2.INTER_AREA)


def warp(img, corners, rotate180=False):
    dst = np.array([[0, 0], [W - 1, 0], [W - 1, H - 1], [0, H - 1]], np.float32)
    if rotate180:
        dst = dst[[2, 3, 0, 1]]
    M = cv2.getPerspectiveTransform(corners, dst)
    return cv2.warpPerspective(img, M, (W, H), flags=cv2.INTER_AREA)


def srgb_to_linear(v):
    v = np.asarray(v, np.float64) / 255.0
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(v):
    v = np.clip(np.asarray(v, np.float64), 0, 1)
    return 255.0 * np.where(v <= 0.0031308, v * 12.92, 1.055 * v ** (1 / 2.4) - 0.055)


def linear_to_oklab(rgb):
    r, g, b = np.moveaxis(np.asarray(rgb, np.float64), -1, 0)
    l = 0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b
    m = 0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b
    s = 0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b
    l, m, s = np.cbrt(l), np.cbrt(m), np.cbrt(s)
    return np.stack([0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
                     1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
                     0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s], -1)


def patch_stats(warped_bgr, rect, inset=0.25):
    x0, y0, x1, y1 = rect
    dx, dy = int((x1 - x0) * inset), int((y1 - y0) * inset)
    roi = warped_bgr[y0 + dy:y1 - dy, x0 + dx:x1 - dx].reshape(-1, 3)[:, ::-1]  # -> RGB
    med = np.median(roi, 0)
    spread = np.percentile(roi, 90, 0) - np.percentile(roi, 10, 0)
    return med, spread

