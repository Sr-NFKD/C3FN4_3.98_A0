"""Camera response calibration (Debevec) with manual exposure via DirectShow.

python camcal.py  -> runs/<ts>-camcal/response.npy (256x3, ln exposure units) + plot vs sRGB
"""
import json
import time
from pathlib import Path

import cv2
import numpy as np


def open_manual(exposure=-6, wb=4600, size=(1920, 1080)):
    c = cv2.VideoCapture(0, cv2.CAP_DSHOW)
    c.set(cv2.CAP_PROP_FRAME_WIDTH, size[0])
    c.set(cv2.CAP_PROP_FRAME_HEIGHT, size[1])
    c.set(cv2.CAP_PROP_AUTO_EXPOSURE, 0.25)  # manual
    c.set(cv2.CAP_PROP_AUTO_WB, 0)
    c.set(cv2.CAP_PROP_WB_TEMPERATURE, wb)
    c.set(cv2.CAP_PROP_GAIN, 0)
    c.set(cv2.CAP_PROP_EXPOSURE, exposure)
    return c


def grab(c, exposure=None, settle=25, n=8):
    if exposure is not None:
        c.set(cv2.CAP_PROP_EXPOSURE, exposure)
    for _ in range(settle):
        c.read()
    acc = None
    for _ in range(n):
        ok, f = c.read()
        if ok:
            acc = f.astype(np.float32) if acc is None else acc + f
    return np.clip(acc / n + 0.5, 0, 255).astype(np.uint8)


def main():
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-camcal")
    out.mkdir(parents=True, exist_ok=True)
    c = open_manual()
    exps = [-10, -9, -8, -7, -6, -5]
    imgs, times = [], []
    for e in exps:
        f = grab(c, e)
        cv2.imwrite(str(out / f"exp{e}.jpg"), f)
        imgs.append(f)
        times.append(2.0 ** e)
        print(e, "mean", round(float(f.mean()), 1), "sat%", round(float((f >= 250).mean() * 100), 2), flush=True)
    c.release()
    # drop exposures that did not change the image (driver clamps)
    keep = [0]
    for i in range(1, len(imgs)):
        if abs(float(imgs[i].mean()) - float(imgs[keep[-1]].mean())) > 3:
            keep.append(i)
    imgs = [imgs[i] for i in keep]
    times = np.array([times[i] for i in keep], np.float32)
    print("using exposures", [exps[i] for i in keep])
    cal = cv2.createCalibrateDebevec(samples=200, lambda_=10.0)
    resp = cal.process(imgs, times)  # 256x1x3, linear radiance per value (BGR)
    resp = resp[:, 0, :]
    resp = resp / resp[230]  # normalise near top
    np.save(out / "response.npy", resp)
    v = np.arange(256) / 255.0
    srgb = np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)
    srgb = srgb / srgb[230]
    rows = {int(k): dict(camera_BGR=resp[k].round(4).tolist(), srgb=round(float(srgb[k]), 4)) for k in (20, 40, 64, 96, 128, 160, 192, 220, 240)}
    json.dump(dict(exposures=[exps[i] for i in keep], samples=rows), open(out / "response.json", "w"), indent=1)
    for k, r in rows.items():
        print(k, r)
    # plot
    plot = np.full((300, 512, 3), 255, np.uint8)
    for ch, col in enumerate([(255, 0, 0), (0, 160, 0), (0, 0, 255)]):
        pts = np.array([[int(i * 2), int(299 - min(1.2, resp[i, ch]) / 1.2 * 299)] for i in range(256)], np.int32)
        cv2.polylines(plot, [pts], False, col, 1)
    pts = np.array([[int(i * 2), int(299 - min(1.2, srgb[i]) / 1.2 * 299)] for i in range(256)], np.int32)
    cv2.polylines(plot, [pts], False, (0, 0, 0), 2)
    cv2.imwrite(str(out / "response.png"), plot)
    print("saved", out)


if __name__ == "__main__":
    main()
