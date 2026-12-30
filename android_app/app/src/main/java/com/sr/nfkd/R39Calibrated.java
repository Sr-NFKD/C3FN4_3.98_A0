package com.sr.nfkd;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;

/** Panel-calibrated colour pairs for the default A1 60-pass profile. */
final class R39Calibrated {
    static final String ASSET = "a1_pairs.lut";
    static final String PINK_ASSET = "a1_pink.lut";

    static String assetFor(int mode) {
        if (mode == FrameCodec.MODE_R39_PINK) return PINK_ASSET;
        if (mode == FrameCodec.MODE_R39_CALIBRATED) return ASSET;
        return null;
    }

    static final int TILE_SIZE = 64 * 64;
    static final int FILE_SIZE = TILE_SIZE + 33 * 33 * 33 * 2;
    // Solid patch approximations in default firmware index order.
    static final int[] INKS = {
        0xffffffff, 0xff45393b, 0xffc993a0, 0xffe5b8be, 0xffffd8d1, 0xffffeed9,
        0xffffc945, 0xffffba36, 0xffffb13d, 0xffc48939, 0xffad7635, 0xff73563b,
        0xff5e4336, 0xffeb5049, 0xffff7054, 0xffffaf4f
    };

    static byte[] load(InputStream stream) throws IOException {
        byte[] data = new byte[FILE_SIZE];
        try (DataInputStream in = new DataInputStream(stream)) {
            in.readFully(data);
            if (in.read() != -1) throw new IOException("灰阶校正表长度错误");
        }
        return data;
    }

    private static int channel(int c, int alpha) {
        int opaque = ((c & 255) * alpha + 255 * (255 - alpha) + 127) / 255;
        return (opaque + 4) >>> 3;
    }

    // source and preview may alias. Read each pixel before replacing it.
    static byte[] encode(int[] source, int[] preview, int width, byte[] data) {
        if (data == null || data.length != FILE_SIZE)
            throw new IllegalArgumentException("未加载 A1 灰阶校正表");
        byte[] frame = new byte[source.length / 2];
        for (int i = 0; i < source.length; ++i) {
            int p = source[i], alpha = p >>> 24;
            int r = channel(p >>> 16, alpha), g = channel(p >>> 8, alpha), b = channel(p, alpha);
            int offset = TILE_SIZE + 2 * ((r * 33 + g) * 33 + b);
            int pair = data[offset] & 255, cutoff = data[offset + 1] & 255;
            int rank = data[((i / width & 63) << 6) + (i % width & 63)] & 255;
            int index = rank < cutoff ? (pair & 15) : (pair >>> 4);
            frame[i >>> 1] |= (byte)(index << ((i & 1) == 0 ? 4 : 0));
            preview[i] = INKS[index];
        }
        return frame;
    }

    private R39Calibrated() {}
}
