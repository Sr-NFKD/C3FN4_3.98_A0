package com.sr.nfkd;

import org.junit.Test;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.Random;
import java.util.zip.CRC32;
import static org.junit.Assert.*;

public class EpaperTransferTest {
    @Test public void inkDepthControlsPreserveEndpointsAndPreviewMatchesFrame() {
        int[] source = new int[32 * 16];
        Random random = new Random(42);
        for (int i = 0; i < source.length; i++) source[i] = 0xff000000 | random.nextInt(0x1000000);
        for (boolean invert : new boolean[] {false, true}) {
            assertArrayEquals(FrameCodec.encode(source.clone(), 32, 16, true, invert),
                    FrameCodec.encode(source.clone(), 32, 16, true, invert, 100, 100, 100));
        }
        int[] codes = {3, 0, 2}; // red, black, yellow
        for (int ink = 0; ink < codes.length; ink++) {
            for (boolean dither : new boolean[] {false, true}) {
                int previous = -1;
                for (int amount : new int[] {0, 50, 100, 200}) {
                    int[] depths = {100, 100, 100}; depths[ink] = amount;
                    int[] pixels = new int[512]; Arrays.fill(pixels, FrameCodec.COLORS[codes[ink]]);
                    byte[] frame = FrameCodec.encode(pixels, 32, 16, dither, false, depths[0], depths[1], depths[2]);
                    int count = 0;
                    for (int i = 0; i < pixels.length; i++) {
                        int code = (frame[i / 2] >> (4 - 4 * (i % 2))) & 15;
                        assertTrue(code <= 3 || code == 5 || code == 6);
                        assertEquals(FrameCodec.COLORS[code < 4 ? code : code - 1], pixels[i]);
                        // The upstream dark red/yellow palette can mix other inks at intermediate depths.
                        if (code == codes[ink]) count++;
                    }
                    assertTrue(count >= previous); previous = count;
                    if (amount == 0) assertEquals(0, count);
                    if (amount >= 100) assertEquals(512, count);
                    if (amount == 50 && dither) assertTrue(count > 0 && count < 512);
                }
                int[] depths = {100, 100, 100}; depths[(ink + 1) % 3] = 0;
                int[] pixels = new int[512]; Arrays.fill(pixels, FrameCodec.COLORS[codes[ink]]);
                FrameCodec.encode(pixels, 32, 16, dither, false, depths[0], depths[1], depths[2]);
                for (int pixel : pixels) assertEquals(FrameCodec.COLORS[codes[ink]], pixel);
            }
        }
        assertThrows(IllegalArgumentException.class,
                () -> FrameCodec.encode(source, 32, 16, true, false, -1, 100, 100));
        assertThrows(IllegalArgumentException.class,
                () -> FrameCodec.encode(source, 32, 16, true, false, 100, 201, 100));
    }
    @Test public void panelColorsAndBitOrderMatchFirmware() {
        int[] pixels = {0xff000000, 0xffffffff, 0xffffff00, 0xffff0000, 0xff0000ff, 0xff00ff00};
        assertArrayEquals(new byte[] {0x01, 0x23, 0x56}, FrameCodec.encode(pixels, 6, 1, true, false));
        int[] white = new int[EpaperProtocol.WIDTH * EpaperProtocol.HEIGHT];
        Arrays.fill(white, 0xffffffff);
        byte[] frame = FrameCodec.encode(white, EpaperProtocol.WIDTH, EpaperProtocol.HEIGHT, true, false);
        assertEquals(211968, frame.length);
        for (byte value : frame) assertEquals(0x11, value & 255);
    }
    @Test public void atkinsonDitheringPacksTheSamePixelsAsPreview() {
        int[] pixels = new int[8 * 8];
        Random random = new Random(42);
        for (int i = 0; i < pixels.length; i++) pixels[i] = 0xff000000 | random.nextInt(0x1000000);
        byte[] frame = FrameCodec.encode(pixels, 8, 8, true, false);
        for (int i = 0; i < pixels.length; i++) {
            int code = (frame[i / 2] >> (4 - 4 * (i % 2))) & 15;
            assertTrue(code <= 3 || code == 5 || code == 6);
            assertEquals(FrameCodec.COLORS[code < 4 ? code : code - 1], pixels[i]);
        }
        int[] white = {0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff};
        assertArrayEquals(new byte[] {0, 0}, FrameCodec.encode(white, 4, 1, true, true));
    }
    @Test public void completeFrameRoundTripsAtMinimumAndLargeMtu() {
        byte[] frame = new byte[EpaperProtocol.FRAME_SIZE];
        new Random(7).nextBytes(frame);
        CRC32 crc = new CRC32(); crc.update(frame);
        ByteBuffer begin = ByteBuffer.wrap(EpaperProtocol.begin(frame, 123, 0)).order(ByteOrder.LITTLE_ENDIAN);
        assertEquals(123, begin.getInt()); assertEquals(0, begin.get()); assertEquals(frame.length, begin.getInt());
        assertEquals(crc.getValue(), Integer.toUnsignedLong(begin.getInt()));
        for (int mtu : new int[] {23, 185, 247, 517}) {
            byte[] received = new byte[frame.length];
            CRC32 streamed = new CRC32();
            int offset = 0;
            while (offset < frame.length) {
                byte[] packet = EpaperProtocol.chunk(frame, offset, mtu);
                assertTrue(EpaperProtocol.encode(11, 7, packet).length <= Math.min(mtu - 3, 512));
                assertEquals(offset, ByteBuffer.wrap(packet).order(ByteOrder.LITTLE_ENDIAN).getInt());
                int size = packet.length - 4;
                System.arraycopy(packet, 4, received, offset, size);
                streamed.update(packet, 4, size); offset += size;
            }
            assertArrayEquals(frame, received); assertEquals(crc.getValue(), streamed.getValue());
        }
    }
    @Test public void deviceStatusRejectsWrongProtocolAndDimensions() {
        byte[] status = ByteBuffer.allocate(20).order(ByteOrder.LITTLE_ENDIAN)
                .put(new byte[] {1, 3, 0, 6}).putInt(EpaperProtocol.FRAME_SIZE)
                .putInt(EpaperProtocol.FRAME_SIZE).putShort((short)768).putShort((short)552)
                .putInt(0xcbf43926).array();
        EpaperProtocol.Status decoded = new EpaperProtocol.Status(status);
        assertEquals(3, decoded.state); assertEquals(0xcbf43926L, decoded.crc);
        status[0] = 2;
        assertThrows(IllegalArgumentException.class, () -> new EpaperProtocol.Status(status));
        status[0] = 1; status[12] = 0;
        status[13] = 2;
        assertThrows(IllegalArgumentException.class, () -> new EpaperProtocol.Status(status));
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.begin(new byte[4], 1, 0));
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.chunk(new byte[4], 4, 23));
    }
    @Test public void protocolMatchesUpstreamGoldenFrameAndCrc() {
        assertEquals(0x29b1, EpaperProtocol.crc16("123456789".getBytes(java.nio.charset.StandardCharsets.US_ASCII), 9));
        assertArrayEquals(new byte[] {0x45, 0x50, 1, 1, 0x34, 0x12, 0, 0, 0x2d, 0x41},
                EpaperProtocol.encode(1, 0x1234, new byte[0]));
        assertEquals("7b460004-6a6c-4c61-9f20-65706463616c", EpaperProtocol.DATA.toString());
    }
    @Test public void notificationsCanSplitCombineAndRecoverAfterCorruption() {
        byte[] good = EpaperProtocol.encode(0x8b, 42, new byte[] {0, 20, 0, 0, 0});
        byte[] bad = good.clone(); bad[8] ^= 1;
        EpaperProtocol.Stream parser = new EpaperProtocol.Stream();
        java.util.List<EpaperProtocol.Packet> packets = new java.util.ArrayList<>();
        parser.feed(new byte[] {0, 1, 0x45}, packets::add); parser.feed(bad, packets::add);
        for (byte value : good) parser.feed(new byte[] {value}, packets::add);
        byte[] combined = new byte[good.length * 2];
        System.arraycopy(good, 0, combined, 0, good.length);
        System.arraycopy(good, 0, combined, good.length, good.length);
        parser.feed(combined, packets::add);
        assertEquals(3, packets.size()); assertEquals(42, packets.get(0).sequence);
        assertEquals(20, EpaperProtocol.readInt(packets.get(0).payload, 1));
        parser.feed(Arrays.copyOf(good, 5), packets::add); parser.reset();
        parser.feed(good, packets::add); assertEquals(4, packets.size());
    }
    @Test public void rejectsLegacyFramesAndRecognizesResumableImages() {
        byte[] info = EpaperProtocol.buffer(7).put(new byte[]{0, 2, 1}).putInt(123).array();
        EpaperProtocol.Info parsed = new EpaperProtocol.Info(info);
        assertTrue(parsed.uploadActive);
        assertEquals(123, parsed.photoId);
        assertThrows(IllegalArgumentException.class, () -> new EpaperProtocol.Info(new byte[46]));
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.begin(new byte[105984], 123, 0));
        byte[] frame = new byte[211968];
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.begin(frame, 123, 1));
        assertEquals(EpaperProtocol.crc32(frame), Integer.toUnsignedLong(EpaperProtocol.readInt(EpaperProtocol.end(frame), 0)));
    }
}
