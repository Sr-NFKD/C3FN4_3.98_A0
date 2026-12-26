"""Round 1: show the 16 current R39 recipes as solid patches, photograph and measure."""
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

OUT = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-calib16")
OUT.mkdir(parents=True, exist_ok=True)


def log(*a):
    msg = " ".join(str(x) for x in a)
    print(msg, flush=True)
    with open(OUT / "log.txt", "a", encoding="utf-8") as f:
        f.write(time.strftime("%H:%M:%S ") + msg + "\n")


async def main(skip_upload=False, skip_capture=False):
    img, cells = r39.calib_layout()
    cv2.imwrite(str(OUT / "calib_preview.png"), r39.preview(img)[:, :, ::-1])
    data = r39.pack(img)
    log("frame bytes", len(data))
    if not skip_capture:
        await asyncio.to_thread(cam.capture, OUT / "before.jpg")  # keep COM/STA off the main thread (bleak)
    if not skip_upload:
        c = await EpdClient().connect()
        log("connected, mtu payload", c.mtu_payload)
        t0 = time.time()
        last = [0]

        def prog(o, n):
            if o - last[0] > 40000 or o == n:
                last[0] = o
                log(f"upload {o}/{n}")

        await c.upload_photo(data, slot=0, progress=prog)
        log(f"upload done {time.time() - t0:.1f}s")
        st, dt = await c.wait_refresh(timeout=1200)
        log("refresh", st, f"{dt:.0f}s")
        await c.close()
    if skip_capture:
        log("capture skipped")
        return
    time.sleep(2)
    after = await asyncio.to_thread(cam.capture, OUT / "after.jpg")
    corners = cam.find_panel(after)
    log("corners", None if corners is None else corners.tolist())
    if corners is not None:
        wp = cam.warp(after, corners)
        cv2.imwrite(str(OUT / "warped.png"), wp)
        res = []
        for r, cc, k, pat in cells:
            med, spread = cam.patch_stats(wp, r39.cell_rect(r, cc))
            res.append(dict(r=r, c=cc, idx=k, recipe=r39.RECIPES[k], desc=r39.describe(r39.RECIPES[k]),
                            rgb=med.tolist(), spread=spread.tolist()))
        json.dump(res, open(OUT / "patches.json", "w"), indent=1, ensure_ascii=False)
        log("saved", OUT)


if __name__ == "__main__":
    asyncio.run(main(skip_upload="--no-upload" in sys.argv, skip_capture="--no-capture" in sys.argv))

