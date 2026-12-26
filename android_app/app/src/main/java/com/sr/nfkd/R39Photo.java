package com.sr.nfkd;

import java.util.Arrays;

/** R39 recipe order, representative colours and linear-light diffusion from the panel reference. */
final class R39Photo {
    static final int[] PALETTE = {
            0xffffffff, 0xff2c2a34, 0xffffc3c2, 0xffffd7cb, 0xffffe5d3, 0xffffefd6,
            0xffffbf00, 0xfff8a600, 0xffd48d00, 0xff805d16, 0xff664c09, 0xff625049,
            0xff504040, 0xffb63139, 0xfffa5125, 0xffffaf00
    };
    private static final float[] LINEAR = new float[256];
    private static final float[][] INKS = new float[PALETTE.length][3];
    static {
        for (int i = 0; i < LINEAR.length; i++) {
            float v = i / 255f;
            LINEAR[i] = v <= 0.04045f ? v / 12.92f : (float)Math.pow((v + 0.055f) / 1.055f, 2.4);
        }
        for (int i = 0; i < PALETTE.length; i++) {
            INKS[i][0] = LINEAR[(PALETTE[i] >>> 16) & 255];
            INKS[i][1] = LINEAR[(PALETTE[i] >>> 8) & 255];
            INKS[i][2] = LINEAR[PALETTE[i] & 255];
        }
    }

    // Coordinates are already in native panel order. Compact format assigns one recipe per 4×4 block.
    static byte[] encode(int[] source, int[] preview, int width, int height, int dot) {
        if (width % dot != 0 || height % dot != 0 || (width / dot * (height / dot) & 1) != 0)
            throw new IllegalArgumentException("图片尺寸与灰阶色点不匹配");
        int cols = width / dot, rows = height / dot;
        byte[] frame = new byte[cols * rows / 2];
        float[][] errors = new float[2][(cols + 2) * 3];
        for (int y = 0; y < rows; y++) {
            float[] row = errors[y & 1], next = errors[(y + 1) & 1];
            int step = (y & 1) == 0 ? 1 : -1;
            for (int i = 0; i < cols; i++) {
                int x = step == 1 ? i : cols - 1 - i;
                int start = y * dot * width + x * dot;
                float r = 0, g = 0, b = 0;
                for (int dy = 0; dy < dot; dy++) {
                    for (int dx = 0; dx < dot; dx++) {
                        int pixel = source[start + dy * width + dx], alpha = pixel >>> 24;
                        r += linearChannel((pixel >>> 16) & 255, alpha);
                        g += linearChannel((pixel >>> 8) & 255, alpha);
                        b += linearChannel(pixel & 255, alpha);
                    }
                }
                int pos = (x + 1) * 3;
                r = clamp(r / (dot * dot) + row[pos]);
                g = clamp(g / (dot * dot) + row[pos + 1]);
                b = clamp(b / (dot * dot) + row[pos + 2]);
                int ink = nearest(r, g, b), index = y * cols + x;
                frame[index >>> 1] |= (byte)(ink << ((index & 1) == 0 ? 4 : 0));
                for (int dy = 0; dy < dot; dy++) {
                    int from = start + dy * width;
                    Arrays.fill(preview, from, from + dot, PALETTE[ink]);
                }
                r -= INKS[ink][0]; g -= INKS[ink][1]; b -= INKS[ink][2];
                int dx = step * 3;
                spread(row, pos + dx, r, g, b, 7f / 16);
                spread(next, pos - dx, r, g, b, 3f / 16);
                spread(next, pos, r, g, b, 5f / 16);
                spread(next, pos + dx, r, g, b, 1f / 16);
            }
            Arrays.fill(row, 0);
        }
        return frame;
    }

    private static float linearChannel(int value, int alpha) {
        return LINEAR[(value * alpha + 255 * (255 - alpha) + 127) / 255];
    }

    private static float clamp(float v) { return Math.max(0, Math.min(1, v)); }

    private static int nearest(float r, float g, float b) {
        float best = Float.POSITIVE_INFINITY;
        int index = 0;
        for (int i = 0; i < INKS.length; i++) {
            float dr = r - INKS[i][0], dg = g - INKS[i][1], db = b - INKS[i][2];
            float distance = dr * dr + dg * dg + db * db;
            if (distance < best) { best = distance; index = i; }
        }
        return index;
    }

    private static void spread(float[] row, int at, float r, float g, float b, float weight) {
        row[at] += r * weight;
        row[at + 1] += g * weight;
        row[at + 2] += b * weight;
    }
}
