"""Is the 1x1 'mixing' effect real or a camera tone-curve artefact?
Shows black/brown/pink/red checkerboards with white at 1, 2, 4, 8 px periods, captures them with the
camera's gamma control at several settings (fixed exposure / WB), and compares fine vs coarse averages.
A panel-physics effect is independent of camera gamma; a tone-curve artefact is not."""
import asyncio
import json
import time
from pathlib import Path

import cv2
import numpy as np

import cam
import camcal
import r39
import run_mix as MX
from epd_ble import EpdClient

TABLE = [0, 16, 32, 48, 17, 44, 19, 18, 43, 47, 15, 45, 46, 20, 14, 41]
INKS = {"black": 1, "brown44": 5, "pink17": 4, "red": 3}
SCALES = [1, 2, 4, 8]


def page():
    img = np.zeros((r39.H, r39.W), np.uint8)
    yy, xx = np.mgrid[0:r39.H, 0:r39.W]
    cells = []
    n = 0
    for name, k in INKS.items():
        for s in SCALES + ["solid"]:
            if n >= MX.COLS * MX.ROWS:
                break
            r, c = divmod(n, MX.COLS)
            x0, y0, x1, y1 = MX.rect(r, c)
            if s == "solid":
                img[y0:y1, x0:x1] = k
            else:
                chk = ((xx // s + yy // s) % 2 == 0)[y0:y1, x0:x1]
                img[y0:y1, x0:x1] = np.where(chk, k, 0)
            cells.append((name, s))
            n += 1
    x0, y0, x1, y1 = MX.MARK
    img[y0:y1, x0:x1] = 1
    return img, cells


def measure(shot, cells):
    fake_page = [(1, 1)] * len(cells)
    res = MX.measure(shot, fake_page, Path("."), "_tmp")
    return [dict(ink=cells[i][0], scale=cells[i][1], lin=res[i]["lin"]) for i in range(len(cells))]


async def main():
    out = Path(__file__).parent / "runs" / time.strftime("%Y%m%d-%H%M%S-gammatest")
    out.mkdir(parents=True, exist_ok=True)
    img, cells = page()
    c = await EpdClient().connect(timeout=30)
    await c.set_r39_table(TABLE, skip_empty=False)
    await c.upload_photo(r39.pack(img), slot=0)
    st, dt = await c.wait_refresh(timeout=1200)
    await c.close()
    print("refresh", st["state"], f"{dt:.0f}s", flush=True)
    cap = camcal.open_manual(exposure=-6)
    report = {}
    for g in (110, 100, 72, 160, 220):
        ok = cap.set(cv2.CAP_PROP_GAMMA, g)
        f = camcal.grab(cap, settle=30)
        got = cap.get(cv2.CAP_PROP_GAMMA)
        cv2.imwrite(str(out / f"gamma{g}.jpg"), f)
        try:
            res = measure(f, cells)
        except Exception as e:
            print("gamma", g, "measure failed", e)
            continue
        by = {(r["ink"], r["scale"]): np.array(r["lin"]) for r in res}
        line = {}
        for ink in INKS:
            solid = by[(ink, "solid")]
            add = (solid + 1.0) / 2  # additive prediction with white = 1
            Ladd = cam.linear_to_oklab(add)
            line[ink] = {str(s): round(float(cam.linear_to_oklab(by[(ink, s)])[0] - Ladd[0]), 4) for s in SCALES}
            line[ink]["solid_L"] = round(float(cam.linear_to_oklab(solid)[0]), 4)
        report[g] = dict(set_ok=ok, readback=got, mean=round(float(f.mean()), 1), dL_vs_additive=line)
        print("gamma", g, "readback", got, "mean", round(float(f.mean()), 1), json.dumps(line), flush=True)
    cap.release()
    json.dump(report, open(out / "report.json", "w"), indent=1)
    print("done", out)


if __name__ == "__main__":
    asyncio.run(main())
