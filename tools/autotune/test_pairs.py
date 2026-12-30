"""Offline parity, packing and calibration checks. No BLE or camera access."""
import unittest
from pathlib import Path
import zlib

import numpy as np

import build_pairs
import build_pink
import r39
import r39_pairs


class PairTests(unittest.TestCase):
    def test_reference_native_bytes(self):
        rgb = np.fromfunction(lambda i, c: (i * (17 + 2 * c) + i // 31 + 37 * c) % 256,
                              (768 * 552, 3), dtype=int).astype(np.uint8).reshape(552, 768, 3)
        packed = r39.pack(r39_pairs.render(rgb))
        self.assertEqual(len(packed), 211968)
        self.assertEqual(zlib.crc32(packed), 1776589589)

    def test_monotone_gray(self):
        blocks = [np.full((64, 64, 3), i * 17, np.uint8) for i in range(16)]
        idx = r39_pairs.render(np.hstack(blocks))
        self.assertEqual(set(np.unique(idx)), {0, 1})
        coverage = (idx == 0).reshape(64, 16, 64).mean((0, 2))
        self.assertEqual(coverage[0], 0)
        self.assertEqual(coverage[-1], 1)
        self.assertTrue((np.diff(coverage) > 0).all())

    def test_pink_mode(self):
        base = r39_pairs.default_path().read_bytes()
        path = r39_pairs.default_path(pink=True)
        self.assertEqual(build_pink.build_pink(base), path.read_bytes())
        # Use identical 64 x 64 areas so the full ordered tile is tested.
        samples = [[248, 165, 184], [240, 140, 170], [229, 115, 153], [217, 79, 134]]
        for rgb in samples:
            area = np.full((64, 64, 3), rgb, np.uint8)
            idx = r39_pairs.render(area, path)
            self.assertFalse(np.any(idx == 13))
            self.assertGreater(np.mean(np.isin(idx, [2, 3, 4])), .90)
        neutral = np.repeat(np.arange(256, dtype=np.uint8)[:, None, None], 3, axis=2)
        self.assertTrue(np.array_equal(r39_pairs.render(neutral), r39_pairs.render(neutral, path)))

    def test_rebuild(self):
        data = build_pairs.profile_bytes(Path(__file__).with_name("pairs_a1.json"))
        self.assertEqual(data, r39_pairs.default_path().read_bytes())


if __name__ == "__main__":
    unittest.main()

