"""USB Serial framing for the existing device command and ACK protocol."""
import asyncio
import binascii
import contextlib
import logging
import os
import secrets
import struct
import threading
import time

from ble_car import DeviceCar, ProtocolError

HELLO, CHALLENGE, CONFIG, CONFIG_ACK, COMMAND, ACK, PULSE, PULSE_ACK, BENCH_STOP, BENCH_STOPPED = range(1, 11)
HEADER = struct.Struct("<BQI")
TOKEN = struct.Struct("<Q")
CRC = struct.Struct("<H")
SIZES = {HELLO: 0, CHALLENGE: 8, CONFIG: 1, CONFIG_ACK: 1, COMMAND: 7, ACK: 5,
         PULSE: 7, PULSE_ACK: 7, BENCH_STOP: 0, BENCH_STOPPED: 0}
HEX = b"0123456789abcdef"
MAX_HEX = 2 * (HEADER.size + max(SIZES.values()) + CRC.size)
WRITE_TIMEOUT = 0.05
POLL_S = 0.005
LOG = logging.getLogger(__name__)


def frame(kind, identity, request, payload=b""):
    if len(payload) != SIZES[kind]:
        raise ValueError("invalid USB payload size")
    raw = HEADER.pack(kind, identity, request) + payload
    return b"!" + (raw + CRC.pack(binascii.crc_hqx(raw, 0xffff))).hex().encode("ascii") + b"\n"


class Parser:
    def __init__(self):
        self.line = None

    def feed(self, chunk):
        for byte in chunk:
            if self.line is None and byte == ord("!"):
                self.line = bytearray()
            elif self.line is not None and byte == ord("\n"):
                line, self.line = self.line, None
                if len(line) < 2 * (HEADER.size + CRC.size) or len(line) % 2:
                    raise ProtocolError("invalid USB frame length")
                raw = binascii.unhexlify(line)
                kind, identity, request = HEADER.unpack_from(raw)
                payload = raw[HEADER.size:-CRC.size]
                if SIZES.get(kind) != len(payload):
                    raise ProtocolError("invalid USB frame type/length")
                if CRC.unpack(raw[-CRC.size:])[0] != binascii.crc_hqx(raw[:-CRC.size], 0xffff):
                    raise ProtocolError("invalid USB frame CRC")
                yield kind, identity, request, payload
            elif self.line is not None and byte in HEX and len(self.line) < MAX_HEX:
                self.line.append(byte)
            else:
                raise ProtocolError("malformed USB stream")


class UsbLink:
    def __init__(self, port, mode):
        self.port, self.mode = port, mode
        self.write_task = None
        self.reader = None

    @property
    def is_connected(self):
        return self.port.is_open

    async def write(self, data):
        # Windows pyserial uses overlapped writes. Never reuse its write handle
        # until the previous OS write has finished, even after cancellation.
        await self._join_write()
        cancelled = threading.Event()
        deadline = time.monotonic() + WRITE_TIMEOUT

        def send():
            if cancelled.is_set() or time.monotonic() >= deadline:
                raise TimeoutError("USB write missed its dispatch deadline")
            if self.port.write(data) != len(data):
                raise OSError("short USB write")

        self.write_task = asyncio.get_running_loop().run_in_executor(None, send)
        try:
            await asyncio.shield(self.write_task)
        except asyncio.CancelledError:
            cancelled.set()
            raise

    async def _join_write(self):
        if self.write_task is not None:
            await asyncio.shield(asyncio.gather(self.write_task, return_exceptions=True))

    async def disconnect(self):
        if self.reader is not None:
            self.reader.cancel()
            await asyncio.gather(self.reader, return_exceptions=True)
        await self._join_write()
        await asyncio.to_thread(self.port.close)


class UsbCar(DeviceCar):
    allow_abandoned_reply = False

    def __init__(self, client):
        super().__init__(client)
        self.session = 0
        self.request = 1
        self.waiter = None
        self.abandoned_reply = None
        self.rx_bytes = 0
        self.poll_gap = 0.0
        self.startup_stopped = False
        self.last_exchange = None

    async def start(self, *, on_startup_stop=None):
        self.client.reader = asyncio.create_task(self._read())
        nonce = secrets.randbits(64) or 1
        raw = await asyncio.wait_for(self._round_trip(HELLO, CHALLENGE, nonce, 0), self.ack_timeout)
        self.session, = TOKEN.unpack(raw)
        if not self.session:
            raise ProtocolError("invalid USB session identity")
        mode = self.client.mode.encode("ascii")
        selected = await asyncio.wait_for(
            self._round_trip(CONFIG, CONFIG_ACK, self.session, 1, mode), self.ack_timeout)
        if selected != mode:
            raise ProtocolError("incorrect USB motor mode confirmation")
        self.request = 2
        if on_startup_stop is not None:
            on_startup_stop()
        await self.stop()
        self.startup_stopped = True

    async def _read(self):
        parser = Parser()
        last_poll = time.monotonic()
        try:
            while True:
                # pyserial timeout=0; each poll consumes at most 256 bytes.
                now = time.monotonic()
                if self.waiter is not None:
                    self.poll_gap = max(self.poll_gap, now - last_poll)
                last_poll = now
                chunk = self.client.port.read(256)
                self.rx_bytes += len(chunk)
                for kind, identity, request, data in parser.feed(chunk):
                    if (kind, identity, request) == self.abandoned_reply:
                        self.abandoned_reply = None
                        continue
                    if self.waiter is None or self.waiter.done():
                        raise ProtocolError("unexpected additional USB reply")
                    self.waiter.set_result((kind, identity, request, data))
                await asyncio.sleep(POLL_S)
        except Exception as exc:
            LOG.debug("USB read failed (rx_bytes=%d): %s", self.rx_bytes, exc)
            self.failed = True
            self.link_error = exc
            self.armed = False
            if self.waiter is not None and not self.waiter.done():
                self.waiter.set_exception(exc)
            if self.on_link_lost is not None:
                self.on_link_lost()

    async def _round_trip(self, kind, expected, identity, request, data=b""):
        if self.link_error is not None:
            raise ProtocolError("USB receive path failed") from self.link_error
        self.waiter = asyncio.get_running_loop().create_future()
        expected_reply = (expected, identity, request)
        started = time.monotonic()
        received_before_write = self.rx_bytes
        self.poll_gap = 0.0
        self.last_exchange = None
        phase = "write"
        try:
            await self.client.write(frame(kind, identity, request, data))
            phase = "reply"
            # Leave the real waiter pending until the cancellation handler
            # records the one correlation a bench STOP may leave behind.
            reply_kind, reply_id, reply_request, payload = await asyncio.shield(self.waiter)
            if self.link_error is not None:
                raise ProtocolError("USB receive path failed") from self.link_error
            if (reply_kind, reply_id, reply_request) != expected_reply:
                raise ProtocolError(f"invalid USB reply: expected type={expected} request={request}, "
                                    f"got type={reply_kind} request={reply_request}, "
                                    f"identity_match={reply_id == identity}")
            self.last_exchange = None
            return payload
        except asyncio.CancelledError:
            if self.allow_abandoned_reply and kind in (PULSE, COMMAND) and not self.waiter.done():
                self.abandoned_reply = expected_reply
            detail = (f"type={kind} request={request} phase={phase} "
                      f"ms={(time.monotonic() - started) * 1000:.1f} "
                      f"rx_bytes={self.rx_bytes - received_before_write} "
                      f"poll_gap_ms={self.poll_gap * 1000:.1f}")
            self.last_exchange = detail
            LOG.debug("USB exchange interrupted: %s", detail)
            raise
        except Exception as exc:
            detail = f"type={kind} request={request} phase={phase}: {str(exc) or type(exc).__name__}"
            self.last_exchange = detail
            LOG.debug("USB exchange failed: %s", detail)
            raise
        finally:
            if self.waiter.done() and not self.waiter.cancelled():
                self.waiter.exception()  # a simultaneous write error may win the race
            self.waiter.cancel()
            self.waiter = None

    def _command_frame_id(self):
        request = self.request
        if request > 0xffffffff:
            raise ProtocolError("USB request IDs exhausted")
        self.request += 1
        return request

    async def _transact(self, payload):
        return await self._round_trip(COMMAND, ACK, self.session, self._command_frame_id(), payload)

    async def _send_stop(self, payload):
        # STOP must still reach the firmware on an uncertain sequence; the
        # firmware cuts motion before checking the token or counters.
        if self.session:
            await self.client.write(frame(COMMAND, self.session, min(self.request, 0xffffffff), payload))

    async def emergency_stop(self):
        if not self.startup_stopped:
            self.failed = True
        await super().emergency_stop()


def client_factory(port_name, mode, serial):
    def open_port():
        exclusive = {"exclusive": True} if os.name == "posix" else {}
        port = serial.Serial(port=None, baudrate=115200, timeout=0, write_timeout=WRITE_TIMEOUT, **exclusive)
        port.port = port_name
        port.dtr = port.rts = False
        try:
            port.open()
            port.reset_output_buffer()
            port.reset_input_buffer()
        except BaseException:
            port.close()
            raise
        return UsbLink(port, mode)

    async def factory():
        loop = asyncio.get_running_loop()
        opening = loop.run_in_executor(None, open_port)
        try:
            return await asyncio.shield(opening)
        except asyncio.CancelledError:
            # An OS open that completes after startup expires cannot send anything.
            def close_late(result):
                with contextlib.suppress(Exception):
                    loop.run_in_executor(None, result.result().port.close)

            opening.add_done_callback(close_late)
            raise

    return factory
