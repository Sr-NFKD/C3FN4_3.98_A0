"""Start-of-day check: show white + fiducials, photograph, compare lighting with a reference white shot."""
import asyncio
import sys
import time
from pathlib import Path

import cv2
import numpy as np

import cam
import r39
import run_photoAB as P
from epd_ble import EpdClient


def stats(shot):
    win = cam.find_window(shot)[[2, 3, 0, 1]]
    M0 = cv2.getPerspectiveTransform(win, np.array([[0, 0], [r39.W - 1, 0], [r39.W - 1, r39.H - 1], [0, r39.H - 1]], np.float32))
    wp = cam.warp_h(shot, M0)
    g = cam.srgb_to_linear(wp[:, :, ::-1])[60:-60, 60:-60]
    q = g.reshape(-1, 3)
    left, right = g[:, :80].reshape(-1, 3).mean(0), g[:, -80:].reshape(-1, 3).mean(0)
    top, bot = g[:80].reshape(-1, 3).mean(0), g[-80:].reshape(-1, 3).mean(0)
    rgb = q.mean(0)
    return dict(win=win.round(0).tolist(), mean=rgb.round(4).tolist(), wb_rg=round(float(rgb[0] / rgb[1]), 3),
                wb_bg=round(float(rgb[2] / rgb[1]), 3), lr=round(float(right[1] / left[1]), 3), tb=round(float(bot[1] / top[1]), 3))


async def main():
    ref = Path(sys.argv[1]) if len(sys.argv) > 1 else None
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-lightcheck")
    out.mkdir(parents=True, exist_ok=True)
    c = await EpdClient().connect(timeout=30)
    print("connected; table", await c.set_r39_table(), flush=True)
    idx = P.add_fiducials(np.zeros((r39.H, r39.W), np.uint8))
    await c.set_r39_table(list(r39.RECIPES), skip_empty=False)
    await c.upload_photo(r39.pack(idx), slot=0)
    st, dt = await c.wait_refresh(timeout=1200)
    await c.close()
    await asyncio.sleep(3)
    shot = await asyncio.to_thread(cam.capture, out / "white.jpg")
    now = stats(shot)
    print("today    ", now)
    if ref:
        print("reference", stats(cv2.imread(str(ref))))


if __name__ == "__main__":
    asyncio.run(main())
