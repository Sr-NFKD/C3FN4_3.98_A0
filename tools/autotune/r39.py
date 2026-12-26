"""R39 colour-gray frame helpers (768x552 native, 4bpp, high nibble first)."""
import numpy as np

W, H = 768, 552
RECIPES = [0, 16, 17, 18, 21, 25, 32, 34, 37, 40, 41, 44, 46, 48, 49, 60]
# Representative colours currently used by the Android app (estimated, 4x4 dots).
APP_PALETTE = [
    0xFFFFFF, 0x2C2A34, 0xFFC3C2, 0xFFD7CB, 0xFFE5D3, 0xFFEFD6,
    0xFFBF00, 0xF8A600, 0xD48D00, 0x805D16, 0x664C09, 0x625049,
    0x504040, 0xB63139, 0xFA5125, 0xFFAF00,
]
WHITE, BLACK, YELLOW, RED = 0, 1, 6, 13  # palette indices with zero-scan factory recipes

POS = [0, 4, 8, 12, 16, 20, 24, 28, 32, 40, 48, 56, 64, 80, 96, 128]
NEG = [0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 16, 20, 24, 32, 48]
WEAK = [0, 4, 6, 8, 10, 12, 16, 20, 24, 28, 32, 40, 48, 56, 72, 96]
FAMILY = {0: ("white", "pos", 2, POS), 1: ("black", "neg", 7, NEG),
          2: ("yellow", "weak", 2, WEAK), 3: ("red", "neg", 7, NEG)}


def describe(recipe: int) -> str:
    fam, step = divmod(recipe, 16)
    start, kind, pll, table = FAMILY[fam]
    if step == 0:
        return f"{start} factory"
    return f"{start}+{kind} {table[step]}sc@{'50' if pll == 2 else '120'}Hz"


def pack(indices: np.ndarray) -> bytes:
    a = np.asarray(indices, dtype=np.uint8)
    assert a.shape == (H, W) and a.max() < 16
    flat = a.reshape(-1)
    return bytes((flat[0::2] << 4) | flat[1::2])


def preview(indices: np.ndarray, palette=APP_PALETTE) -> np.ndarray:
    pal = np.array([[(c >> 16) & 255, (c >> 8) & 255, c & 255] for c in palette], np.uint8)
    return pal[indices]


# ---- calibration layout -------------------------------------------------------------
COLS, ROWS = 8, 4
MX, MY = 24, 24  # outer margin (white)


def cell_rect(r, c):
    cw = (W - 2 * MX) // COLS
    ch = (H - 2 * MY) // ROWS
    x0, y0 = MX + c * cw, MY + r * ch
    pad = 6
    return x0 + pad, y0 + pad, x0 + cw - pad, y0 + ch - pad


def calib_layout():
    """Cols 0-3: indices 0..15 row-major; cols 4-7: same set in reverse (position check).
    Returns (indices image, list of (r, c, palette_index, pattern))."""
    img = np.full((H, W), WHITE, np.uint8)
    cells = []
    for r in range(ROWS):
        for c in range(COLS):
            k = r * 4 + c if c < 4 else 15 - (r * 4 + (c - 4))
            x0, y0, x1, y1 = cell_rect(r, c)
            img[y0:y1, x0:x1] = k
            cells.append((r, c, k, "solid"))
    # orientation markers: big black square top-left, small at top-right
    img[2:18, 2:18] = BLACK
    img[2:8, W - 8:W - 2] = BLACK
    return img, cells
