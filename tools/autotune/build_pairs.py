"""Build the A1 fixed-table colour-pair profile from measurements.

Each row in the JSON is one pair of firmware palette indices with 17 samples
from 0 through 100% coverage of the second ink. The recorded rank tile is
part of the measurement. Changing the dot placement requires a new chart.
"""
import argparse
import json
from pathlib import Path

import numpy as np

import cam
import r39


def build(data, lift=0.015, chroma=1.15):
    pairs = np.asarray(data["pairs"], dtype=int)
    linear = np.clip(data["linear"], 0, 1)
    if (data["table"] != list(r39.RECIPES) or pairs.shape != (14, 2)
            or linear.shape != (14, 17, 3) or not np.isfinite(linear).all()
            or pairs[0].tolist() != [1, 0] or pairs.min() < 0 or pairs.max() > 15):
        raise ValueError("Invalid A1 14 x 17 measurements")

    # Share the same solid endpoints across all measured mixing curves.
    for ink in np.unique(pairs):
        ends = [(i, side * 16) for i, side in zip(*np.where(pairs == ink))]
        solid = np.median([linear[i, j] for i, j in ends], axis=0)
        for i, j in ends:
            linear[i, j] = solid if ink else 1.0
    lab = cam.linear_to_oklab(linear)
    lab[:, 1:-1] = 0.6 * lab[:, 1:-1] + 0.2 * (lab[:, :-2] + lab[:, 2:])

    # Interpolate each measured curve at 1/64 steps. Full coverage is encoded
    # as two identical indices because 256 cannot be stored in one byte.
    codes = np.arange(0, 256, 4)
    row = np.arange(len(pairs)).repeat(len(codes))
    cutoff = np.tile(codes, len(pairs))
    first, second = pairs[row].T
    s = cutoff // 16
    weight = ((cutoff % 16) / 16.0)[:, None]
    curves = lab[row, s] * (1 - weight) + lab[row, s + 1] * weight
    curves = np.vstack((curves, lab[:, -1]))
    first = np.r_[first, pairs[:, 1]]
    second = np.r_[second, pairs[:, 1]]
    spread = np.linalg.norm(lab[:, 0] - lab[:, -1], axis=1)
    frac = cutoff / 256
    penalty = np.r_[(spread[row] * 0.055) ** 2 * frac * (1 - frac), np.zeros(len(pairs))]
    cutoff = np.r_[cutoff, np.zeros(len(pairs), int)]

    grid = np.minimum(np.arange(33) * 8, 255)
    points = np.stack(np.meshgrid(grid, grid, grid, indexing="ij"), -1).reshape(-1, 3)
    goal = cam.linear_to_oklab(cam.srgb_to_linear(points))
    floor = lab[0, 0, 0]
    goal[:, 0] = np.interp(goal[:, 0], [0, .19, .30, .43, .65, .86, 1],
                           [floor, floor, floor + .024, .438, .65 + lift, .86 + lift * .7, 1])
    goal[:, 1:] *= chroma
    warm = np.isin(first, [6, 9]) | np.isin(second, [6, 9])
    best = []
    for i in range(0, len(points), 1024):
        d = sum((factor * (goal[i:i+1024, ch, None] - curves[None, :, ch])) ** 2
                for ch, factor in enumerate((1., 1.18, 1.35)))
        # Suppress yellow/orange dots in pink and neutral areas.
        part = points[i:i+1024]
        warmth = np.clip((part[:, 1] - part[:, 2] - 2) / 42, 0, 1)
        d[:, warm] += ((1 - warmth[:, None]) * .16) ** 2
        best.append(np.argmin(d + penalty, axis=1))
    j = np.concatenate(best)
    lut = np.stack([first[j] * 16 + second[j], cutoff[j]], -1).astype(np.uint8)

    # The neutral diagonal follows only the measured black/white curve.
    neutral = np.ptp(points, axis=1) == 0
    gray = np.interp(points[neutral, 0], [0, 51, 102, 170, 221, 255],
                     [floor, floor + .092, .515, .744, .901, 1.])
    coverage = np.interp(gray, np.maximum.accumulate(lab[0, :, 0]), np.linspace(0, 256, 17))
    lut[neutral, 0] = 0x10
    lut[neutral, 1] = np.rint(coverage).clip(0, 255).astype(np.uint8)
    lut[0] = [0x11, 0]
    lut[-1] = [0, 0]
    return lut


def profile_bytes(path):
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    tile = bytes.fromhex(data["rank_hex"])
    if len(tile) != 4096 or not np.all(np.bincount(np.frombuffer(tile, np.uint8), minlength=256) == 16):
        raise ValueError("Expected a balanced 64 x 64 rank tile")
    return tile + build(data).tobytes()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("measurement", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    args.out.write_bytes(profile_bytes(args.measurement))

