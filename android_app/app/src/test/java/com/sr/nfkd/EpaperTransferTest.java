package com.sr.nfkd;

import org.junit.Test;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.Random;
import java.util.zip.CRC32;
import static org.junit.Assert.*;

public class EpaperTransferTest {
    @Test public void clockWifiUsesUtf8ByteLengthsAndAcceptsOpenNetworks() {
        assertArrayEquals(new byte[]{3, 0, 'E', 'P', 'D'}, EpaperProtocol.wifiCredentials("EPD", ""));
        byte[] wifi = EpaperProtocol.wifiCredentials("设备", "密 码");
        assertEquals(6, wifi[0]); assertEquals(7, wifi[1]);
        assertEquals("设备密 码", new String(wifi, 2, 13, java.nio.charset.StandardCharsets.UTF_8));
        assertEquals(98, EpaperProtocol.wifiCredentials("s".repeat(32), "p".repeat(64)).length);
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.wifiCredentials("", ""));
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.wifiCredentials("屏".repeat(11), ""));
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.wifiCredentials("s", "密".repeat(22)));
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.wifiCredentials("s", "a\nb"));
    }
    @Test public void nativeR39MatchesReferenceFrameAndPreview() throws Exception {
        int[] pixels = new int[768 * 552];
        Random random = new Random(398);
        for (int i = 0; i < pixels.length; i++) pixels[i] = 0xff000000 | random.nextInt(0x1000000);
        byte[] frame = FrameCodec.encode(pixels, 768, 552, FrameCodec.MODE_R39_NATIVE, false, 100, 100, 100);
        assertEquals(211968, frame.length);
        byte[] digest = java.security.MessageDigest.getInstance("SHA-256").digest(frame);
        StringBuilder hash = new StringBuilder();
        for (byte b : digest) hash.append(String.format(java.util.Locale.ROOT, "%02x", b & 255));
        // Same sample through the supplied R39Photo.convert at rotation zero.
        assertEquals("69fb1e5e7866a191883eaefc243b1ca94d9f06136346365e4c7d111406e1facc", hash.toString());
        for (int i = 0; i < pixels.length; i++) {
            int ink = (frame[i / 2] >>> ((i & 1) == 0 ? 4 : 0)) & 15;
            assertEquals(R39Photo.PALETTE[ink], pixels[i]);
        }
    }
    @Test public void compactR39PacksRecipeNibblesAndPreviewsEachPhysicalBlock() {
        int[] pixels = new int[768 * 552];
        for (int i = 0; i < pixels.length; i++)
            pixels[i] = R39Photo.PALETTE[(i % 768 / 4 + i / 768 / 4) % 16];
        int[] original = pixels.clone();
        byte[] frame = FrameCodec.encode(pixels, 768, 552, FrameCodec.MODE_R39_COMPACT, false, 100, 100, 100);
        assertEquals(13248, frame.length);
        assertArrayEquals(original, pixels);
        for (int i = 0; i < frame.length * 2; i++) {
            int ink = (frame[i / 2] >>> ((i & 1) == 0 ? 4 : 0)) & 15;
            assertEquals((i % 192 + i / 192) % 16, ink);
        }
    }
    @Test public void extendedInfoStatusAndBeginAcceptR39Lengths() {
        for (int size : new int[]{EpaperProtocol.R39_SIZE, EpaperProtocol.R39_COMPACT_SIZE}) {
            ByteBuffer b = EpaperProtocol.buffer(47);
            b.put(new byte[]{0, 1, 5, 0, 0}); b.position(32);
            b.put((byte)1).put((byte)0).putInt(42).putInt(size).putInt(size - 1).put((byte)0x77);
            EpaperProtocol.Info info = new EpaperProtocol.Info(b.array());
            assertEquals(5, info.mode); assertEquals(0x77, info.settings); assertEquals(size - 1, info.offset);
            assertTrue(info.canShowAtCommit());
            b.array()[46] = 0x37;
            assertFalse(new EpaperProtocol.Info(b.array()).canShowAtCommit());
            byte[] status = EpaperProtocol.buffer(20).put(new byte[]{1, 3, 0, 0}).putInt(size)
                    .putInt(EpaperProtocol.FRAME_SIZE).putShort((short)768).putShort((short)552).putInt(42).array();
            assertEquals(size, new EpaperProtocol.Status(status).received);
            byte[] frame = new byte[size];
            assertEquals(size, EpaperProtocol.readInt(EpaperProtocol.begin(frame, 42, 0), 5));
            byte[] end = EpaperProtocol.end(frame, true);
            assertEquals(5, end.length); assertEquals(1, end[4]);
            assertEquals(EpaperProtocol.crc32(frame), Integer.toUnsignedLong(EpaperProtocol.readInt(end, 0)));
            assertArrayEquals(Arrays.copyOf(end, 4), EpaperProtocol.end(frame, false));
        }
        assertArrayEquals(new byte[]{1, 1, 1, 0}, EpaperProtocol.displayOptions(0x37));
    }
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
                        int code = (frame[i / 4] >> (6 - 2 * (i % 4))) & 3;
                        assertEquals(FrameCodec.COLORS[code], pixels[i]);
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
    @Test public void firmwareRejectsWrongChipProjectAndContainer() {
        byte[] firmware = new byte[1024];
        firmware[0] = (byte)0xe9; firmware[12] = 5;
        ByteBuffer.wrap(firmware).order(ByteOrder.LITTLE_ENDIAN).putInt(32, 0xabcd5432);
        byte[] project = "C3FN4_3.98_A0_BLE".getBytes(java.nio.charset.StandardCharsets.US_ASCII);
        System.arraycopy(project, 0, firmware, 80, project.length);
        assertEquals("C3FN4_3.98_A0_BLE", EpaperProtocol.validateFirmware(firmware));
        Arrays.fill(firmware,80,112,(byte)0);
        byte[] wifi="C3FN4_3.98_A0".getBytes(java.nio.charset.StandardCharsets.US_ASCII);
        System.arraycopy(wifi,0,firmware,80,wifi.length);
        assertEquals("C3FN4_3.98_A0", EpaperProtocol.validateFirmware(firmware));
        assertTrue(EpaperProtocol.firmwareConnection("C3FN4_3.98_A0").contains("192.168.4.1"));
        assertTrue(EpaperProtocol.firmwareConnection("C3FN4_3.98_A0_BLE").contains("EPD-Calendar"));
        firmware[12] = 9;
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.validateFirmware(firmware));
        firmware[12] = 5; firmware[80] = 'X';
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.validateFirmware(firmware));
        firmware[80] = 'C'; firmware[32] = 0;
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.validateFirmware(firmware));
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.validateFirmware(new byte[287]));
        assertThrows(IllegalArgumentException.class, () -> EpaperProtocol.validateFirmware(new byte[EpaperProtocol.FIRMWARE_MAX_SIZE + 1]));
    }
    @Test public void firmwareChunksRoundTripAndHaveCorrectCommandAndCrc() {
        byte[] firmware = new byte[65539]; new Random(11).nextBytes(firmware);
        for (int mtu : new int[] {23, 247, 517}) {
            byte[] received = new byte[firmware.length];
            for (int offset = 0; offset < firmware.length;) {
                byte[] chunk = EpaperProtocol.chunk(firmware, offset, mtu);
                byte[] encoded = EpaperProtocol.encode(EpaperProtocol.OTA_DATA, offset & 65535, chunk);
                assertTrue(encoded.length <= Math.min(mtu - 3, 512));
                EpaperProtocol.Stream parser = new EpaperProtocol.Stream();
                java.util.List<EpaperProtocol.Packet> packets = new java.util.ArrayList<>();
                parser.feed(encoded, packets::add);
                assertEquals(1, packets.size()); assertEquals(0x21, packets.get(0).command);
                assertEquals(offset, EpaperProtocol.readInt(packets.get(0).payload, 0));
                System.arraycopy(chunk, 4, received, offset, chunk.length - 4);
                offset += chunk.length - 4;
            }
            assertArrayEquals(firmware, received); assertEquals(EpaperProtocol.crc32(firmware), EpaperProtocol.crc32(received));
        }
    }
    @Test public void panelColorsAndBitOrderMatchFirmware() {
        int[] pixels = {0xff000000, 0xffffffff, 0xffffff00, 0xffff0000};
        assertArrayEquals(new byte[] {0x1b}, FrameCodec.encode(pixels, 4, 1, false, false));
        int[] white = new int[EpaperProtocol.WIDTH * EpaperProtocol.HEIGHT];
        Arrays.fill(white, 0xffffffff);
        byte[] frame = FrameCodec.encode(white, EpaperProtocol.WIDTH, EpaperProtocol.HEIGHT, true, false);
        assertEquals(105984, frame.length);
        for (byte value : frame) assertEquals(0x55, value & 255);
    }
    @Test public void atkinsonDitheringPacksTheSamePixelsAsPreview() {
        int[] pixels = new int[8 * 8];
        Random random = new Random(42);
        for (int i = 0; i < pixels.length; i++) pixels[i] = 0xff000000 | random.nextInt(0x1000000);
        byte[] frame = FrameCodec.encode(pixels, 8, 8, true, false);
        for (int i = 0; i < pixels.length; i++) {
            int code = (frame[i / 4] >> (6 - 2 * (i % 4))) & 3;
            assertEquals(FrameCodec.COLORS[code], pixels[i]);
        }
        int[] white = {0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff};
        assertArrayEquals(new byte[] {0}, FrameCodec.encode(white, 4, 1, true, true));
    }
    @Test public void completeFrameRoundTripsAtMinimumAndLargeMtu() {
        byte[] frame = new byte[EpaperProtocol.FRAME_SIZE];
        new Random(7).nextBytes(frame);
        CRC32 crc = new CRC32(); crc.update(frame);
        ByteBuffer begin = ByteBuffer.wrap(EpaperProtocol.begin(frame, 123, 2)).order(ByteOrder.LITTLE_ENDIAN);
        assertEquals(123, begin.getInt()); assertEquals(2, begin.get()); assertEquals(frame.length, begin.getInt());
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
                .put(new byte[] {1, 3, 0, 0}).putInt(EpaperProtocol.FRAME_SIZE)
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
        assertEquals("7b4d0004-6a6c-4c61-9f20-65706463616c", EpaperProtocol.DATA.toString());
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
    @Test public void infoReadsVariableStringsAndResumeTail() {
        byte[] timezone = "Asia/Shanghai".getBytes(java.nio.charset.StandardCharsets.UTF_8);
        byte[] plan = "无".getBytes(java.nio.charset.StandardCharsets.UTF_8);
        ByteBuffer b = ByteBuffer.allocate(46 + timezone.length + plan.length).order(ByteOrder.LITTLE_ENDIAN);
        b.put(new byte[] {0, 1, 1, 0, 2, 0, 0, 6}); b.position(30);
        b.put((byte)timezone.length).put(timezone).put((byte)plan.length).put(plan);
        b.put((byte)1).put((byte)2).putInt(123).putInt(EpaperProtocol.FRAME_SIZE).putInt(1000);
        EpaperProtocol.Info info = new EpaperProtocol.Info(b.array());
        assertEquals(-1, info.settings);
        assertFalse(info.canShowAtCommit());
        assertTrue(info.uploadActive); assertEquals(123, info.photoId); assertEquals(1000, info.offset);
        assertEquals(2, info.slot); assertEquals(2, info.uploadSlot);
        byte[] broken = b.array().clone(); broken[30] = (byte)255;
        assertThrows(IllegalArgumentException.class, () -> new EpaperProtocol.Info(broken));
    }
}
