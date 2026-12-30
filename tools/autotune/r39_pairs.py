"""A1 colour-pair rendering, matching the optional Android mode pixel for pixel.

    python r39_pairs.py photo.jpg output.r39
    python r39_pairs.py photo.jpg blossom.r39 --pink
    python r39_pairs.py photo.jpg output.r39 --send --slot 0

The --send form replaces a photo in the explicitly chosen slot. Native R39
uses 211968 bytes. Use the firmware default table with all 60 passes enabled.
"""
import argparse
import asyncio
from pathlib import Path
import zlib

import cv2
import numpy as np

import dither
import r39

TILE = 64
LEVELS = 33
PROFILE_BYTES = TILE * TILE + 2 * LEVELS ** 3


def default_path(pink=False):
    asset = "a1_pink.lut" if pink else "a1_pairs.lut"
    here = Path(__file__).resolve().parent
    local = here / asset
    return local if local.is_file() else here.parents[1] / "android_app/app/src/main/assets" / asset


def render(rgb, profile=None):
    """Opaque uint8 RGB to 4-bit indices. The same tile repeats in native coordinates."""
    if rgb.dtype != np.uint8 or rgb.ndim != 3 or rgb.shape[2] != 3:
        raise ValueError("Expected H x W x 3 uint8 RGB")
    data = np.fromfile(profile or default_path(), dtype=np.uint8)
    if data.size != PROFILE_BYTES:
        raise ValueError("Invalid A1 colour-pair profile")
    tile = data[:TILE*TILE].reshape(TILE, TILE)
    lut = data[TILE*TILE:].reshape(-1, 2)
    r, g, b = np.moveaxis((rgb.astype(np.int32) + 4) >> 3, -1, 0)
    pair, cutoff = np.moveaxis(lut[(r * LEVELS + g) * LEVELS + b], -1, 0)
    h, w = pair.shape
    rank = tile[np.arange(h)[:, None] % TILE, np.arange(w) % TILE]
    return np.where(rank < cutoff, pair & 15, pair >> 4).astype(np.uint8)


def read_rgb(path):
    img = cv2.imdecode(np.fromfile(path, dtype=np.uint8), cv2.IMREAD_UNCHANGED)
    if img is None or img.dtype != np.uint8:
        raise ValueError("Use an 8-bit PNG or JPEG")
    if img.ndim == 2:
        return cv2.cvtColor(img, cv2.COLOR_GRAY2RGB)
    if img.shape[-1] == 4:
        alpha = img[:, :, 3:4].astype(np.uint32)
        img = ((img[:, :, :3] * alpha + 255 * (255 - alpha) + 127) // 255).astype(np.uint8)
    return img[:, :, ::-1]


async def upload(frame, slot):
    from epd_ble import EpdClient
    client = await EpdClient().connect(timeout=25)
    try:
        status, info = await asyncio.wait_for(client.request(1, b"\x01"), timeout=20)
        if status or len(info) < 15 or info[-15] or not (info[-1] & 64):
            raise RuntimeError("Need idle EPD-Calendar with extended PHOTO_END support")
        device = await client.read_status()
        if (device["w"], device["h"]) != (r39.W, r39.H) or device["state"] == 2:
            raise RuntimeError("Unexpected panel geometry or display busy")
        # The tuning build can override the table in RAM. Restore stock mode
        # only on firmware supporting 0x16. Older 2.4.1 uses this order already.
        status, reply = await asyncio.wait_for(client.request(0x16), timeout=15)
        if status == 0:
            if len(reply) != 17:
                raise RuntimeError("Unexpected palette response")
            if await client.set_r39_table(r39.RECIPES, skip_empty=False) != (r39.RECIPES, 0):
                raise RuntimeError("Failed to restore default R39 table")
        elif status != 4:
            raise RuntimeError(f"Unexpected command status {status}")
        ack = await asyncio.wait_for(client.upload_photo_retry(frame, slot=slot, attempts=3), timeout=240)
        if not ack or ack[0] != slot:
            raise RuntimeError("Unexpected photo acknowledgement")
        state, dt = await client.wait_refresh_retry(timeout=180, attempts=2)
        if state["state"] != 3 or state["err"] or state["crc"] != zlib.crc32(frame):
            raise RuntimeError(f"Refresh or CRC mismatch: {state}")
        print(f"Slot {slot} verified, refresh {dt:.1f}s")
    finally:
        await client.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("out", type=Path)
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--profile", type=Path)
    selection.add_argument("--pink", action="store_true", help="light cherry blossom preset for A1")
    parser.add_argument("--slot", type=int, choices=range(4))
    parser.add_argument("--send", action="store_true", help="replace the specified photo on the connected A1")
    args = parser.parse_args()
    if args.send != (args.slot is not None):
        parser.error("use --slot and --send together")
    if args.out.suffix.lower() != ".r39" or args.out.resolve() == args.image.resolve():
        parser.error("choose a separate .r39 output file")
    rgb = dither.fit_image(read_rgb(args.image))
    frame = r39.pack(render(rgb, args.profile or default_path(args.pink)))
    args.out.write_bytes(frame)
    print(args.out, len(frame), f"CRC32 {zlib.crc32(frame):08x}")
    if args.send:
        asyncio.run(upload(frame, args.slot))


if __name__ == "__main__":
    main()

