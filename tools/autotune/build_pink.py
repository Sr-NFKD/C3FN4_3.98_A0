"""Optional pink-priority mapping for the default 60-pass A1 waveform order.

Use the original profile outside the pink region. Within it, use the adjacent
black-start recipes 17, 18 and 21. Reserve black and white for the two ends.
"""
import argparse
from pathlib import Path
import numpy as np

import cam
import r39_pairs


def build_pink(base):
    if len(base) != r39_pairs.PROFILE_BYTES:
        raise ValueError("Expected the calibrated 33-cube")
    size = r39_pairs.TILE ** 2
    lut = np.frombuffer(base[size:], np.uint8).reshape(-1, 2).copy()
    grid = np.minimum(np.arange(33) * 8, 255)
    rgb = np.stack(np.meshgrid(grid, grid, grid, indexing="ij"), -1).reshape(-1, 3)
    r, g, b = rgb.T
    # A warm rose still has some blue. Preserve neutral, primary red, and orange.
    pink = ((r >= 64) & (r - g >= 15) & (r >= b) & (b >= g - 12)
            & (b >= np.minimum(52, r * 0.30)))
    lab = cam.linear_to_oklab(cam.srgb_to_linear(rgb[pink]))
    tone = lab[:, 0] - 0.12 * (lab[:, 1] - .075)
    # Keep the midtones on the two pale black-start recipes. Black and
    # paper white are only needed near the ends of the range.
    level = np.interp(tone,
                      [0, 0.27, 0.33, 0.4, 0.46, 0.5, 0.55, 0.61, 0.67, 0.715, 0.805, 0.87, 0.925, 0.98, 1],
                      [0, 0, 0.43, 0.83, 1, 1.8, 2, 2.66, 2.93, 3, 3, 3.045, 3.21, 3.67, 4])
    keys = np.array([1, 2, 3, 4, 0], dtype=int)
    i = np.minimum(level.astype(int), 3)
    threshold = np.rint((level - i) * 256).astype(int)
    a = np.where(threshold == 256, keys[i+1], keys[i])
    b = np.where(threshold == 0, a, keys[i+1])
    lut[pink, 0] = 16 * a + b
    lut[pink, 1] = threshold % 256
    return base[:size] + lut.tobytes()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("base", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    if args.base.resolve() == args.out.resolve():
        parser.error("Keep the base LUT and pink LUT separate")
    args.out.write_bytes(build_pink(args.base.read_bytes()))


