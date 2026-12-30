#include "bsp/yrd_frame.h"

_Static_assert(sizeof(yrd_frame_t) == 158976, "YRD0400 packed image size");

static bool valid_ink(unsigned code)
{
    return code <= 3 || code == 5 || code == 6;
}

bool yrd_frame_write(yrd_frame_t *frame, size_t offset, const uint8_t *src, size_t count)
{
    if (!frame || !src || !count || offset >= YRD_FRAME_BYTES || count > YRD_FRAME_BYTES - offset)
        return false;
    for (size_t i = 0; i < count; ++i) {
        if (!valid_ink(src[i] >> 4) || !valid_ink(src[i] & 15)) return false;
    }
    for (size_t i = 0; i < count; ++i) {
        const size_t pos = offset + i;
        const unsigned a = src[i] >> 4, b = src[i] & 15;
        const unsigned lo = ((a & 3) << 2) | (b & 3);
        const unsigned hi = ((a >> 2) << 1) | (b >> 2);
        const unsigned shift_lo = 4 - (pos % 2) * 4;
        const unsigned shift_hi = 6 - (pos % 4) * 2;
        uint8_t *l = &frame->low[pos / 2], *h = &frame->high[pos / 4];
        *l = (*l & ~(15u << shift_lo)) | (lo << shift_lo);
        *h = (*h & ~(3u << shift_hi)) | (hi << shift_hi);
    }
    return true;
}

void yrd_frame_pass(const yrd_frame_t *frame, unsigned pass, size_t offset, uint8_t *out, size_t count)
{
    /* YRD0400-C DisplayE6PIC: the panel accepts two distinct 2-bpp images.
     * Index 4 is reserved and never accepted on the BLE input. */
    static const uint8_t map[2][8] = {
        {1, 1, 2, 3, 0, 1, 0, 1},
        {0, 1, 1, 3, 1, 2, 1, 1},
    };
    for (size_t i = 0; i < count; ++i) {
        const size_t pos = offset + i;
        const unsigned lo = frame->low[pos];
        const unsigned hi = frame->high[pos / 2] >> (pos % 2 ? 0 : 4);
        unsigned packed = 0;
        for (int j = 3; j >= 0; --j) {
            unsigned ink = (((hi >> j) & 1) << 2) | ((lo >> (2 * j)) & 3);
            packed = (packed << 2) | map[pass][ink];
        }
        out[i] = packed;
    }
}

/* The sample omits exactly 5 C. Include it in the first interval. */
uint8_t yrd_temperature_band(uint8_t temperature)
{
    if (temperature <= 5) return 2;
    if (temperature <= 10) return 12;
    if (temperature <= 20) return 22;
    if (temperature <= 30) return 32;
    return 42;
}
