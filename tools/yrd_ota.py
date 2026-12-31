"""Upload an ESP32-C3 YRD0400 application to a specified board and verify its reboot."""
import argparse
import asyncio
import binascii
import hashlib
import secrets
import struct
import time
from pathlib import Path

from bleak import BleakClient, BleakScanner

OLD = '7b4d'
NEW = '7b46'
SLOT_SIZE = 0x160000


def uuid(prefix, index):
    return f'{prefix}{index:04x}-6a6c-4c61-9f20-65706463616c'


def image_info(image):
    if (not 320 <= len(image) <= SLOT_SIZE or image[0] != 0xe9 or image[12:14] != b'\x05\0'
            or image[32:36] != b'\x32\x54\xcd\xab' or image[23] != 1
            or hashlib.sha256(image[:-32]).digest() != image[-32:]):
        raise ValueError('Invalid ESP32-C3 application or image checksum')
    if b'\0' not in image[48:80] or b'\0' not in image[80:112]:
        raise ValueError('Unterminated application identity')
    version = image[48:80].split(b'\0')[0].decode('ascii')
    project = image[80:112].split(b'\0')[0].decode('ascii')
    migration = project == 'C3FN4_3.98_A0_BLE' and version.startswith('YRD0400-')
    if not migration and (project != 'YRD0400_Photo' or version in ('', '1.0.0')):
        raise ValueError('Expected a YRD0400 application with OTA boot confirmation')
    return version, image[176:184], migration


class Link:
    def __init__(self, client, prefix):
        self.client = client
        self.prefix = prefix
        self.seq = secrets.randbelow(65536)
        self.pending = asyncio.Queue()
        self.buf = bytearray()
        self.step = min(512, client.mtu_size - 3)

    def notify(self, _, data):
        self.buf.extend(data)
        while len(self.buf) >= 8:
            if not self.buf.startswith(b'EP\x01'):
                del self.buf[0]
                continue
            size = int.from_bytes(self.buf[6:8], 'little')
            if size > 1024:
                del self.buf[0]
                continue
            if len(self.buf) < 10 + size:
                return
            packet = bytes(self.buf[:10 + size])
            del self.buf[:10 + size]
            if binascii.crc_hqx(packet[:-2], 0xffff) == int.from_bytes(packet[-2:], 'little'):
                self.pending.put_nowait(packet)

    async def command(self, cmd, payload=b''):
        self.seq = (self.seq + 1) & 0xffff or 1
        body = struct.pack('<2sBBHH', b'EP', 1, cmd, self.seq, len(payload)) + payload
        packet = body + struct.pack('<H', binascii.crc_hqx(body, 0xffff))
        char = uuid(self.prefix, 4 if cmd == 0x21 else 2)
        for attempt in range(3):
            for i in range(0, len(packet), self.step):
                await asyncio.wait_for(self.client.write_gatt_char(
                    char, packet[i:i + self.step], response=True), 20)
            try:
                while True:
                    reply = await asyncio.wait_for(self.pending.get(), 25 if cmd in (0x20, 0x22) else 8)
                    if reply[3] == (cmd | 128) and reply[4:6] == packet[4:6]:
                        break
            except asyncio.TimeoutError:
                if attempt == 2 or not self.client.is_connected:
                    raise
                print(f'Retrying {cmd:#04x} seq={self.seq} after missing response', flush=True)
                continue
            if len(reply) < 11 or reply[8]:
                raise RuntimeError(f'Command {cmd:#04x} failed, response={reply[8:-2].hex()}')
            return reply[9:-2]

    async def check_board(self):
        if not self.client.services.get_service(uuid(self.prefix, 1)):
            raise RuntimeError('Device service does not match the selected firmware family')
        await self.client.start_notify(uuid(self.prefix, 3), self.notify)
        status = await self.client.read_gatt_char(uuid(self.prefix, 5), use_cached=False)
        protocol, state, _, ink, _, length, width, height, _ = struct.unpack('<BBBBIIHHI', status)
        print(f'BLE {self.client.address} MTU={self.client.mtu_size} status={status.hex()}', flush=True)
        if (protocol, width, height) != (1, 768, 552) or state not in (0, 3, 4):
            raise RuntimeError('Wrong panel or device currently busy')
        info = await self.command(1)
        if self.prefix == OLD:
            if length != 105984 or len(info) < 45 or info[0] != 1 or info[-14]:
                raise RuntimeError('Not an idle, compatible 3.98 BLE board')
        elif (ink, length) != (6, 211968) or len(info) != 6 or info[:2] != b'\x02\0':
            raise RuntimeError('Not an idle YRD0400 board')

    async def upload(self, image, write_size=244):
        crc = binascii.crc32(image)
        start = time.monotonic()
        result = await self.command(0x20, struct.pack('<II', len(image), crc))
        try:
            offset, capacity = struct.unpack('<II', result)
            if offset != 0 or capacity != SLOT_SIZE:
                raise RuntimeError(f'Unexpected OTA slot size or offset: {capacity}, {offset}')
            print(f'OTA_BEGIN accepted, capacity={capacity}, CRC32={crc:08x}', flush=True)
            # One acknowledged ATT write per frame. With 251-byte BLE data
            # packets, 244 value bytes fit together with the L2CAP/ATT headers.
            chunk = min(self.step, write_size) - 14
            progress = 0
            last_report = start
            while offset < len(image):
                part = image[offset:offset + chunk]
                result = await self.command(0x21, struct.pack('<I', offset) + part)
                if result != struct.pack('<I', offset + len(part)):
                    raise RuntimeError(f'Wrong acknowledged offset at {offset}')
                offset += len(part)
                now = time.monotonic()
                if offset * 10 // len(image) > progress or now - last_report >= 30:
                    progress = offset * 10 // len(image)
                    last_report = now
                    print(f'{offset * 100 // len(image)}% {offset}/{len(image)} ({now-start:.1f}s)', flush=True)
        except Exception:
            if self.client.is_connected:
                try:
                    await self.command(0x23)
                except Exception as exc:
                    print(f'OTA_ABORT not confirmed: {exc}', flush=True)
            raise
        await self.command(0x22)
        print('OTA_END acknowledged. Waiting for reboot.', flush=True)


async def locate(address, prefix, timeout):
    return await BleakScanner.find_device_by_filter(
        lambda d, a: d.address.upper() == address.upper() and uuid(prefix, 1) in a.service_uuids,
        timeout=timeout)


async def run(args):
    image = args.image.read_bytes()
    version, ident, migration = image_info(image)
    print(f'Image {version}, {len(image)} bytes, ELF ID {ident.hex()}', flush=True)
    if not args.verify:
        if args.from_398 and not migration:
            raise ValueError('Use the YRD_BLE_MIGRATION build for a 3.98 board')
        prefix = OLD if args.from_398 else NEW
        device = await locate(args.address, prefix, 15)
        if not device:
            raise RuntimeError('Selected device is not advertising the expected service')
        async with BleakClient(device, winrt={'use_cached_services': False}, timeout=20) as client:
            link = Link(client, prefix)
            await link.check_board()
            if prefix == NEW:
                old = await link.command(0x24)
                if len(old) != 9 or old[0] not in (0, 1):
                    raise RuntimeError('Unrecognized OTA_INFO response')
                if old == b'\x01' + ident:
                    print('Verified: already running the selected image')
                    return
            await link.upload(image, args.write_size)
        await asyncio.sleep(4)
    for attempt in range(3):
        device = await locate(args.address, NEW, 12)
        if not device:
            continue
        try:
            async with BleakClient(device, winrt={'use_cached_services': False}, timeout=15) as client:
                link = Link(client, NEW)
                await link.check_board()
                found = await link.command(0x24)
                print(f'Running image state + ELF ID: {found.hex()}', flush=True)
                if found == b'\x01' + ident:
                    print(f'VERIFIED {client.address} YRD0400-Photo {version} boot=VALID')
                    return
        except Exception as exc:
            print(f'Verification attempt {attempt + 1}: {exc}', flush=True)
        await asyncio.sleep(2)
    raise RuntimeError('Could not confirm the running image. Recheck with --verify.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('address', help='Target BLE address')
    parser.add_argument('image', type=Path)
    parser.add_argument('--write-size', type=int, default=244, choices=(128, 244, 512),
                        help='Cap each ATT write in bytes (default: 244)')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--from-398', action='store_true', help='Migrate an existing EPD-Calendar board')
    mode.add_argument('--verify', action='store_true', help='Only check the running image')
    asyncio.run(run(parser.parse_args()))
