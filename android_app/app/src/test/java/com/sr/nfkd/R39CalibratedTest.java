package com.sr.nfkd;

import static org.junit.Assert.*;
import java.io.*;
import java.util.zip.CRC32;
import org.junit.Test;

public class R39CalibratedTest {
    private byte[] profile() throws IOException {
        return R39Calibrated.load(new FileInputStream("src/main/assets/a1_pairs.lut"));
    }

    @Test public void sameNativeBytesAsPython() throws IOException {
        int[] pixels = new int[768 * 552];
        for (int i = 0; i < pixels.length; i++) {
            int rgb = 0xff000000;
            for (int c = 0; c < 3; c++) {
                rgb |= ((i * (17 + 2 * c) + i / 31 + 37 * c) & 255) << (16 - c * 8);
            }
            pixels[i] = rgb;
        }
        int mode = FrameCodec.MODE_R39_CALIBRATED;
        assertEquals(mode, FrameCodec.uploadStyle(mode, true));
        assertEquals(ReinkRaster.MODE_GOLD, FrameCodec.uploadStyle(mode, false));
        byte[] data = FrameCodec.encode(pixels, 768, 552, mode, false, 100, 100, 100, profile());
        assertEquals(211968, data.length);
        CRC32 crc = new CRC32();
        crc.update(data);
        assertEquals(1776589589L, crc.getValue());
        for (int i = 0; i < pixels.length; ++i) {
            int code = (data[i / 2] >>> (i % 2 == 0 ? 4 : 0)) & 15;
            assertEquals(R39Calibrated.INKS[code], pixels[i]);
        }
    }

    @Test public void alphaEndpointsAndNeutralRamp() throws IOException {
        int[] pixels = { 0xff000000, 0xffffffff, 0x00000000, 0xff000000 };
        int mode = FrameCodec.MODE_R39_CALIBRATED;
        assertArrayEquals(new byte[]{0x10, 0x01},
                FrameCodec.encode(pixels, 4, 1, mode, false, 100, 100, 100, profile()));
        byte[] values = profile();
        int last = -1;
        for (int level = 0; level < 16; ++level) {
            int[] gray = new int[64 * 64];
            java.util.Arrays.fill(gray, 0xff000000 | (level * 17 * 0x010101));
            FrameCodec.encode(gray, 64, 64, mode, false, 100, 100, 100, values);
            int white = 0;
            for (int pixel : gray) {
                assertTrue(pixel == R39Calibrated.INKS[0] || pixel == R39Calibrated.INKS[1]);
                if (pixel == R39Calibrated.INKS[0]) white++;
            }
            assertTrue(white > last);
            last = white;
        }
    }

    @Test public void pinkModeUsesPinkRecipesForDarkBands() throws IOException {
        int mode = FrameCodec.MODE_R39_PINK;
        assertEquals(mode, FrameCodec.uploadStyle(mode, true));
        assertEquals(ReinkRaster.MODE_GOLD, FrameCodec.uploadStyle(mode, false));
        assertEquals("a1_pink.lut", R39Calibrated.assetFor(mode));
        assertEquals("a1_pairs.lut", R39Calibrated.assetFor(FrameCodec.MODE_R39_CALIBRATED));
        assertNull(R39Calibrated.assetFor(FrameCodec.MODE_R39_NATIVE));
        byte[] profile = R39Calibrated.load(new FileInputStream("src/main/assets/" + R39Calibrated.assetFor(mode)));
        for (int rgb : new int[]{0xfff8a5b8, 0xfff08caa, 0xffe57399, 0xffd94f86}) {
            int[] pixels = new int[4096];
            java.util.Arrays.fill(pixels, rgb);
            byte[] frame = FrameCodec.encode(pixels, 64, 64, mode, false, 100, 100, 100, profile);
            int pink = 0;
            for (int i = 0; i < pixels.length; ++i) {
                int ink = (frame[i / 2] >>> (i % 2 == 0 ? 4 : 0)) & 15;
                assertTrue(ink >= 1 && ink <= 4);
                if (ink >= 2) pink++;
            }
            assertTrue(pink > 0.9 * pixels.length);
        }
    }

    @Test(expected = IOException.class) public void rejectsShortProfile() throws IOException {
        R39Calibrated.load(new ByteArrayInputStream(new byte[128]));
    }
}
