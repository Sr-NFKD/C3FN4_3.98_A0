#include <assert.h>
#include <stdio.h>

#include "../components/bsp/clock_waveform.h"

static uint32_t fnv1a(uint32_t hash, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) hash = (hash ^ data[i]) * UINT32_C(16777619);
    return hash;
}

int main(void)
{
    const uint32_t seed = UINT32_C(2166136261);
    uint8_t lut[CLOCK_WAVEFORM_BYTES], pll, scans;
    assert(clock_waveform_build_r27(lut, sizeof(lut)));
    assert(fnv1a(seed, lut, sizeof(lut)) == UINT32_C(0x587dc122));

    /* Fingerprint every LUT byte, its recipe ID, PLL and scan count against
     * the supplied R39 reference, including recipes with an empty image mask. */
    uint32_t hash = seed;
    unsigned count = 0;
    for (unsigned recipe = 0; recipe < 64; ++recipe) {
        bool built = color_waveform_build_r39(lut, sizeof(lut), recipe, &pll, &scans);
        assert(built == ((recipe & 15u) != 0));
        if (!built) continue;
        uint8_t profile[] = {recipe, pll, scans};
        hash = fnv1a(fnv1a(hash, profile, sizeof(profile)), lut, sizeof(lut));
        ++count;
    }
    assert(count == 60 && hash == UINT32_C(0xa3063672));
    puts("R27 and 60 R39 waveform profiles passed");
    return 0;
}
