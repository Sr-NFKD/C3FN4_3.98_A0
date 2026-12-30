"""PC-side BLE client for EPD-Calendar (EP frame protocol v1, see BLE_PROTOCOL.md)."""
import asyncio
import struct
import zlib

from bleak import BleakClient, BleakScanner

BASE = "-6a6c-4c61-9f20-65706463616c"
SVC = "7b4d0001" + BASE
CTRL = "7b4d0002" + BASE
NOTIFY = "7b4d0003" + BASE
IMAGE = "7b4d0004" + BASE
STATUS = "7b4d0005" + BASE

GET_INFO, REFRESH, PHOTO_BEGIN, PHOTO_DATA, PHOTO_END, PHOTO_ABORT = 0x01, 0x04, 0x0A, 0x0B, 0x0C, 0x0D


def crc16(data: bytes) -> int:
    c = 0xFFFF
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def frame(cmd: int, seq: int, payload: bytes = b"") -> bytes:
    head = b"EP" + bytes([1, cmd]) + struct.pack("<HH", seq & 0xFFFF, len(payload))
    body = head + payload
    return body + struct.pack("<H", crc16(body))


class EpdClient:
    def __init__(self, name="EPD-Calendar"):
        self.name = name
        self.client = None
        self.seq = 1
        self.buf = bytearray()
        self.pending = {}
        self.mtu_payload = 20

    async def connect(self, timeout=15.0):
        dev = await BleakScanner.find_device_by_name(self.name, timeout=timeout)
        if dev is None:
            raise RuntimeError(f"{self.name} not found")
        self.client = BleakClient(dev)
        await self.client.connect()
        try:
            self.mtu_payload = max(20, min(self.client.mtu_size - 3, 512))
        except Exception:
            pass
        await self.client.start_notify(NOTIFY, self._on_notify)
        return self

    async def close(self):
        if self.client and self.client.is_connected:
            await self.client.disconnect()

    def _on_notify(self, _h, data: bytearray):
        self.buf += data
        while True:
            i = self.buf.find(b"EP")
            if i < 0:
                self.buf.clear()
                return
            if i:
                del self.buf[:i]
            if len(self.buf) < 10:
                return
            n = struct.unpack_from("<H", self.buf, 6)[0]
            if len(self.buf) < 10 + n:
                return
            fr = bytes(self.buf[: 10 + n])
            del self.buf[: 10 + n]
            if crc16(fr[:-2]) != struct.unpack_from("<H", fr, 8 + n)[0]:
                continue
            seq = struct.unpack_from("<H", fr, 4)[0]
            fut = self.pending.pop(seq, None)
            if fut and not fut.done():
                fut.set_result((fr[3] & 0x7F, fr[8 : 8 + n]))

    async def request(self, cmd, payload=b"", char=CTRL, timeout=10.0, retries=3):
        seq = self.seq
        self.seq = (self.seq + 1) & 0xFFFF or 1
        data = frame(cmd, seq, payload)
        for attempt in range(retries):
            fut = asyncio.get_running_loop().create_future()
            self.pending[seq] = fut
            step = self.mtu_payload
            for off in range(0, len(data), step):
                await self.client.write_gatt_char(char, data[off : off + step], response=True)
            try:
                _cmd, resp = await asyncio.wait_for(fut, timeout)
            except asyncio.TimeoutError:
                if attempt == retries - 1:
                    raise
                continue  # same seq -> device replays cached response
            status = resp[0] if resp else 0xFF
            if status == 0x05:  # busy -> new seq
                await asyncio.sleep(1.0)
                return await self.request(cmd, payload, char, timeout, retries)
            return status, resp[1:]

    async def get_info(self):
        return await self.request(GET_INFO)

    async def read_status(self):
        raw = await self.client.read_gatt_char(STATUS)
        ver, state, err, _r, length, size, w, h, crc = struct.unpack_from("<BBBBIIHHI", raw)
        return dict(ver=ver, state=state, err=err, length=length, size=size, w=w, h=h, crc=crc)

    async def upload_photo(self, data: bytes, slot=0, photo_id=None, progress=None, show=True):
        crc = zlib.crc32(data) & 0xFFFFFFFF
        photo_id = photo_id if photo_id is not None else crc
        st, r = await self.request(PHOTO_BEGIN, struct.pack("<IBII", photo_id, slot, len(data), crc))
        if st:
            raise RuntimeError(f"PHOTO_BEGIN status {st}")
        off = struct.unpack_from("<I", r, 1)[0]
        chunk = self.mtu_payload - 14
        while off < len(data):
            part = data[off : off + chunk]
            st, r = await self.request(PHOTO_DATA, struct.pack("<I", off) + part, char=IMAGE)
            if st:
                raise RuntimeError(f"PHOTO_DATA status {st} at {off}")
            off = struct.unpack_from("<I", r)[0]
            if progress:
                progress(off, len(data))
        # [crc, 01] = commit + switch to photo mode + enable colour gray for R39 frames (fw 2.4.1)
        end = struct.pack("<IB", crc, 1) if show else struct.pack("<I", crc)
        st, r = await self.request(PHOTO_END, end, timeout=30.0)
        if st:
            raise RuntimeError(f"PHOTO_END status {st}")
        return r

    async def set_r39_table(self, table=None, skip_empty=True):
        """cmd 0x16 (autotune fw): 16 recipe ids + flags; None just reads back."""
        payload = b"" if table is None else bytes(list(table) + [1 if skip_empty else 0])
        st, r = await self.request(0x16, payload)
        if st:
            raise RuntimeError(f"SET_R39_TABLE status {st}")
        return list(r[:16]), r[16]

    async def refresh(self):
        st, _ = await self.request(REFRESH)
        if st:
            raise RuntimeError(f"REFRESH status {st}")

    async def ota(self, image: bytes, chunk=1000, progress=None):
        """BLE OTA (cmds 0x20-0x23). Data must be sequential; device reboots ~2 s after END."""
        crc = zlib.crc32(image) & 0xFFFFFFFF
        st, r = await self.request(0x20, struct.pack("<II", len(image), crc), timeout=30.0)
        if st:
            raise RuntimeError(f"OTA_BEGIN status {st}")
        off = struct.unpack_from("<I", r)[0]
        while off < len(image):
            part = image[off : off + chunk]
            st, r = await self.request(0x21, struct.pack("<I", off) + part, char=IMAGE, timeout=15.0)
            if st:
                await self.request(0x23)
                raise RuntimeError(f"OTA_DATA status {st} at {off}")
            off = struct.unpack_from("<I", r)[0]
            if progress:
                progress(off, len(image))
        st, _ = await self.request(0x22, timeout=60.0)
        if st:
            raise RuntimeError(f"OTA_END status {st}")

    async def reconnect(self, timeout=30.0):
        try:
            if self.client:
                await self.client.disconnect()
        except Exception:
            pass
        self.buf.clear()
        self.pending.clear()
        await asyncio.sleep(2)
        await self.connect(timeout=timeout)

    async def upload_photo_retry(self, data: bytes, attempts=5, **kw):
        """upload_photo with reconnect; PHOTO_BEGIN with identical params resumes at the device offset."""
        for a in range(attempts):
            try:
                return await self.upload_photo(data, **kw)
            except Exception as e:
                if a == attempts - 1:
                    raise
                print(f"  upload attempt {a + 1} failed: {e!r}; reconnecting", flush=True)
                await self.reconnect()

    async def wait_refresh_retry(self, attempts=5, **kw):
        for a in range(attempts):
            try:
                return await self.wait_refresh(**kw)
            except Exception as e:
                if a == attempts - 1:
                    raise
                print(f"  status poll failed: {e!r}; reconnecting", flush=True)
                await self.reconnect()

    async def wait_refresh(self, timeout=900.0, poll=3.0):
        """Wait for extended status: 2 = queued/refreshing, 3 = done, 4 = failed."""
        loop = asyncio.get_running_loop()
        t0 = loop.time()
        seen_busy = False
        while loop.time() - t0 < timeout:
            s = await self.read_status()
            if s["state"] == 2:
                seen_busy = True
            elif s["state"] in (3, 4) and (seen_busy or loop.time() - t0 > 20):
                return s, loop.time() - t0
            await asyncio.sleep(poll)
        raise TimeoutError("refresh timeout")


async def _ota(path, attempts=4):
    import time
    img = open(path, "rb").read()
    for attempt in range(1, attempts + 1):
        c = None
        t0, last = time.time(), [0]

        def prog(o, n):
            if o - last[0] >= 100000 or o == n:
                last[0] = o
                print(f"OTA {o}/{n} {time.time() - t0:.0f}s", flush=True)

        try:
            c = await EpdClient().connect(timeout=30)
            print(f"attempt {attempt}: connected, mtu payload {c.mtu_payload}", flush=True)
            await c.ota(img, progress=prog)
            print("OTA_END ok, rebooting", flush=True)
            await c.close()
            return
        except Exception as e:
            print(f"attempt {attempt} failed after {time.time() - t0:.0f}s at {last[0]}: {e!r}", flush=True)
            try:
                if c:
                    await c.close()
            except Exception:
                pass
            await asyncio.sleep(8)
    raise SystemExit("OTA failed")


async def _demo():
    c = await EpdClient().connect()
    print("MTU payload", c.mtu_payload)
    print("GET_INFO", await c.get_info())
    print("STATUS", await c.read_status())
    await c.close()


if __name__ == "__main__":
    import sys
    if len(sys.argv) > 2 and sys.argv[1] == "ota":
        asyncio.run(_ota(sys.argv[2]))
    else:
        asyncio.run(_demo())
