"""Exercise the PC uploader without a Bluetooth adapter or a real flash write."""
import asyncio
import binascii
import contextlib
import hashlib
import io
import struct
import unittest
from unittest.mock import AsyncMock, Mock

from tools.yrd_ota import Link, NEW, OLD, SLOT_SIZE, image_info, uuid


def application(project=b'YRD0400_Photo', version=b'1.0.1'):
    data = bytearray(1024)
    data[0], data[12], data[23] = 0xe9, 5, 1
    data[32:36] = bytes.fromhex('3254cdab')
    data[48:48 + len(version)] = version
    data[80:80 + len(project)] = project
    data[176:184] = b'identity'
    return bytes(data) + hashlib.sha256(data).digest()


class UploaderTests(unittest.IsolatedAsyncioTestCase):
    def test_image_identity(self):
        self.assertEqual(image_info(application()), ('1.0.1', b'identity', False))
        self.assertTrue(image_info(application(b'C3FN4_3.98_A0_BLE', b'YRD0400-1.0.1'))[2])
        for rejected in (application(version=b'1.0.0'), application(b'C3FN4_3.98_A0_BLE', b'2.4.1'),
                         application(b'other'), application()[:-1], application(version=b'x'*32)):
            with self.assertRaises(ValueError):
                image_info(rejected)

    async def test_write_lengths_and_split_notifications(self):
        for prefix, mtu, limit in [(OLD, 517, 244), (NEW, 517, 512), (NEW, 23, 128)]:
            with self.subTest(mtu=mtu, limit=limit):
                image = application()
                client = Mock(mtu_size=mtu)
                link = Link(client, prefix)
                data = bytearray()
                commands = []

                async def write(char, packet, response):
                    self.assertTrue(response)
                    self.assertLessEqual(len(packet), min(mtu - 3, limit))
                    self.assertEqual(binascii.crc_hqx(packet[:-2], 0xffff),
                                     int.from_bytes(packet[-2:], 'little'))
                    magic, version, cmd, seq, size = struct.unpack('<2sBBHH', packet[:8])
                    self.assertEqual((magic, version, size), (b'EP', 1, len(packet) - 10))
                    self.assertEqual(char, uuid(prefix, 4 if cmd == 0x21 else 2))
                    commands.append(cmd)
                    if cmd == 0x20:
                        self.assertEqual(packet[8:-2], struct.pack('<II', len(image), binascii.crc32(image)))
                        result = struct.pack('<II', 0, SLOT_SIZE)
                    elif cmd == 0x21:
                        self.assertEqual(packet[8:12], struct.pack('<I', len(data)))
                        data.extend(packet[12:-2])
                        result = struct.pack('<I', len(data))
                    else:
                        self.assertEqual(cmd, 0x22)
                        self.assertEqual(data, image)
                        result = b''
                    body = struct.pack('<2sBBHHB', b'EP', 1, cmd | 128, seq, 1 + len(result), 0) + result
                    reply = body + struct.pack('<H', binascii.crc_hqx(body, 0xffff))
                    link.notify(None, reply[:5])
                    link.notify(None, reply[5:])

                client.write_gatt_char = write
                with contextlib.redirect_stdout(io.StringIO()):
                    await asyncio.wait_for(link.upload(image, limit), 5)
                self.assertEqual((commands[0], commands[-1]), (0x20, 0x22))

    async def test_bad_offset_aborts_without_committing(self):
        link = Link(Mock(mtu_size=517, is_connected=True), NEW)
        link.command = AsyncMock(side_effect=[struct.pack('<II', 0, SLOT_SIZE), bytes(4), b''])
        with self.assertRaisesRegex(RuntimeError, 'offset'), contextlib.redirect_stdout(io.StringIO()):
            await link.upload(application())
        self.assertEqual([c.args[0] for c in link.command.await_args_list], [0x20, 0x21, 0x23])
