"""Reusable async BLE transport for the tester and a future Windows bridge."""
import asyncio
import struct
import time
from dataclasses import dataclass

NAME = "IT4062-CAR"
SERVICE = "a1f40620-4b12-4a01-8b01-000000000001"
CMD = "a1f40620-4b12-4a01-8b01-000000000002"
ACK = "a1f40620-4b12-4a01-8b01-000000000003"
ARM, DRIVE, STOP, PING = 1, 2, 3, 4
COMMAND = struct.Struct("<BHhh")
REPLY = struct.Struct("<BHBB")
ACK_TIMEOUT = 0.35
ERRORS = {1: "bad frame", 2: "bad sequence", 3: "not ready/faulted", 4: "stale command"}


class ProtocolError(RuntimeError):
    pass


@dataclass(frozen=True)
class Result:
    armed: bool
    rtt_ms: float


def encode(op, seq, left=0, right=0):
    if op not in (ARM, DRIVE, STOP, PING) or not 0 <= seq <= 65535:
        raise ValueError("invalid opcode/sequence")
    if not (-255 <= left <= 255 and -255 <= right <= 255):
        raise ValueError("invalid duty")
    if op != DRIVE and (left or right):
        raise ValueError("non-DRIVE arguments must be zero")
    return COMMAND.pack(op, seq, left, right)


class BleCar:
    """One connection, one in-flight command, no reconnect or queued motion."""
    cmd_uuid = CMD
    ack_uuid = ACK
    ack_timeout = ACK_TIMEOUT
    encode_command = staticmethod(encode)

    def decode_ack(self, raw, op, seq):
        if len(raw) != REPLY.size:
            raise ProtocolError("invalid ACK length")
        return REPLY.unpack(raw)

    def __init__(self, client):
        self.client = client
        self.seq = 1
        self.waiter = None
        self.failed = False
        self.armed = False

    async def start(self, *, on_subscribed=None):
        await self.client.start_notify(self.ack_uuid, self._notification)
        if on_subscribed is not None:
            on_subscribed()
        await self.stop()  # startup fence; never assume the hardware is armed

    def _notification(self, _sender, data):
        if self.waiter is not None and not self.waiter.done():
            self.waiter.set_result(bytes(data))
        else:
            self.failed = True  # unexpected/duplicate reply

    async def exchange(self, op, left=0, right=0):
        if self.failed or not self.client.is_connected:
            raise ProtocolError("link/session unavailable; reconnect manually")
        if self.waiter is not None:
            raise ProtocolError("only one command may be in flight")
        seq = self.seq
        payload = self.encode_command(op, seq, left, right)
        self.waiter = asyncio.get_running_loop().create_future()
        start = time.monotonic()

        async def send_and_wait():
            await self.client.write_gatt_char(self.cmd_uuid, payload, response=True)
            return await self.waiter

        try:
            raw = await asyncio.wait_for(send_and_wait(), self.ack_timeout)
            ack_op, ack_seq, status, armed = self.decode_ack(raw, op, seq)
            if (ack_op, ack_seq) != (op, seq) or armed not in (0, 1):
                raise ProtocolError("invalid ACK identity/state")
            if status:
                raise ProtocolError(ERRORS.get(status, f"unknown error {status}"))
            if self.failed:
                raise ProtocolError("unexpected additional ACK")
            expected_armed = True if op == ARM else False if op == STOP else self.armed
            if bool(armed) != expected_armed:
                raise ProtocolError("unexpected armed state")
            self.armed = bool(armed)
            self.seq = (seq + 1) & 0xffff
            return Result(self.armed, (time.monotonic() - start) * 1000)
        except BaseException:
            # Timeout, cancellation, disconnect or malformed ACK: no retry of motion.
            self.failed = True
            self.armed = False
            raise
        finally:
            if not self.waiter.done():
                self.waiter.cancel()
            self.waiter = None

    async def arm(self):
        return await self.exchange(ARM)

    async def drive(self, left, right):
        return await self.exchange(DRIVE, left, right)

    async def stop(self):
        return await self.exchange(STOP)

    async def ping(self):
        return await self.exchange(PING)

    async def emergency_stop(self):
        """Best-effort STOP even after uncertain sequence. Firmware cuts drive before
        validating STOP sequence. If transport is unavailable, rely on lease/watchdog.
        Do not reuse the session after this fallback.
        """
        if not self.client.is_connected:
            return
        if not self.failed and self.waiter is None:
            try:
                await self.stop()
                return
            except Exception:
                pass
        self.failed = True
        self.armed = False
        try:
            await asyncio.wait_for(self.client.write_gatt_char(
                self.cmd_uuid, self.encode_command(STOP, self.seq, 0, 0),
                response=True), self.ack_timeout)
        except Exception:
            pass
