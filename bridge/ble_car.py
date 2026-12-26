"""Reusable async BLE transport for the tester and a future Windows bridge."""
import asyncio
import struct
import time
from dataclasses import dataclass

import motor_calibration as mc

NAME = "IT4062-CAR"
SERVICE = "a1f40620-4b12-4a01-8b01-000000000001"
CMD = "a1f40620-4b12-4a01-8b01-000000000002"
ACK = "a1f40620-4b12-4a01-8b01-000000000003"
CAL_CMD = "a1f40620-4b12-4a01-8b01-000000000004"
CAL_ACK = "a1f40620-4b12-4a01-8b01-000000000005"
ARM, DRIVE, STOP, PING = 1, 2, 3, 4
COMMAND = struct.Struct("<BHhh")
REPLY = struct.Struct("<BHBB")

CAL_REQ_MAGIC = 0xC1
CAL_ACK_MAGIC = 0xC2
CAL_OP_GET = 1
CAL_OP_SET = 2
CAL_OK, CAL_BAD_FRAME, CAL_BAD_SEQ, CAL_OUT_OF_RANGE, CAL_NOT_READY = range(5)
CAL_ERRORS = {
    CAL_BAD_FRAME: "bad calibration frame",
    CAL_BAD_SEQ: "bad calibration sequence",
    CAL_OUT_OF_RANGE: "calibration gain out of range",
    CAL_NOT_READY: "device not ready for calibration",
}
CAL_CMD_STRUCT = struct.Struct("<BBHBBBBI")
CAL_ACK_STRUCT = struct.Struct("<BBHBBBBBBIH")
ACK_TIMEOUT = 0.35
ERRORS = {1: "bad frame", 2: "bad sequence", 3: "not ready/faulted", 4: "stale command"}


class ProtocolError(RuntimeError):
    pass


@dataclass(frozen=True)
class Result:
    armed: bool
    rtt_ms: float


@dataclass(frozen=True)
class CalResult:
    ok: bool
    status: int
    applied: bool
    gains: tuple[int, int, int, int]
    revision: int
    crc: int
    rtt_ms: float


def encode_cal(op, seq, gains=(0, 0, 0, 0), revision=0):
    if op not in (CAL_OP_GET, CAL_OP_SET) or not 1 <= seq <= 65535:
        raise ValueError("invalid calibration op/seq")
    if len(gains) != 4:
        raise ValueError("gains must have 4 entries")
    if op == CAL_OP_GET and (tuple(gains) != (0, 0, 0, 0) or revision != 0):
        raise ValueError("CAL_OP_GET requires zero payload")
    if op == CAL_OP_SET:
        for g in gains:
            if not (mc.MIN_GAIN_PERCENT <= g <= mc.MAX_GAIN_PERCENT):
                raise ValueError("calibration gain out of range")
        if revision < 1:
            raise ValueError("calibration revision must be >= 1")
    return CAL_CMD_STRUCT.pack(
        CAL_REQ_MAGIC,
        op,
        seq,
        int(gains[0]),
        int(gains[1]),
        int(gains[2]),
        int(gains[3]),
        int(revision),
    )


def decode_cal_ack(raw):
    if len(raw) != CAL_ACK_STRUCT.size:
        raise ProtocolError("invalid CAL_ACK length")
    magic, op, seq, status, applied, g1, g2, g3, g4, revision, crc = CAL_ACK_STRUCT.unpack(raw)
    if magic != CAL_ACK_MAGIC:
        raise ProtocolError("invalid CAL_ACK magic")
    return {
        "op": op,
        "seq": seq,
        "status": status,
        "applied": bool(applied),
        "gains": (g1, g2, g3, g4),
        "revision": revision,
        "crc": crc,
    }


def encode(op, seq, left=0, right=0):
    if op not in (ARM, DRIVE, STOP, PING) or not 0 <= seq <= 65535:
        raise ValueError("invalid opcode/sequence")
    if not (-255 <= left <= 255 and -255 <= right <= 255):
        raise ValueError("invalid duty")
    if op != DRIVE and (left or right):
        raise ValueError("non-DRIVE arguments must be zero")
    return COMMAND.pack(op, seq, left, right)


class DeviceCar:
    """One connection, one in-flight command, no reconnect or queued motion."""
    ack_timeout = ACK_TIMEOUT
    encode_command = staticmethod(encode)

    def decode_ack(self, raw, op, seq):
        if len(raw) != REPLY.size:
            raise ProtocolError("invalid ACK length")
        return REPLY.unpack(raw)

    def __init__(self, client):
        self.client = client
        self.seq = 1
        self.cal_seq = 1
        self.in_flight = False
        self.failed = False
        self.armed = False
        self.cal_supported = False
        self.link_error = None
        self.on_link_lost = None

    async def exchange(self, op, left=0, right=0):
        if self.failed or not self.client.is_connected:
            raise ProtocolError("link/session unavailable; reconnect manually")
        if self.in_flight:
            raise ProtocolError("only one command may be in flight")
        seq = self.seq
        payload = self.encode_command(op, seq, left, right)
        self.in_flight = True
        start = time.monotonic()

        try:
            async with asyncio.timeout(self.ack_timeout):
                raw = await self._transact(payload)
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
            self.in_flight = False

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
        if not self.failed and not self.in_flight:
            try:
                await self.stop()
                return
            except Exception:
                pass
        self.failed = True
        self.armed = False
        try:
            await asyncio.wait_for(self._send_stop(self.encode_command(STOP, self.seq, 0, 0)),
                                   self.ack_timeout)
        except Exception:
            pass


class BleCar(DeviceCar):
    cmd_uuid = CMD
    ack_uuid = ACK
    cal_cmd_uuid = CAL_CMD
    cal_ack_uuid = CAL_ACK

    def __init__(self, client):
        super().__init__(client)
        self.waiter = None
        self.cal_waiter = None

    async def start(self, *, on_startup_stop=None):
        await self.client.start_notify(self.ack_uuid, self._notification)
        try:
            await self.client.start_notify(self.cal_ack_uuid, self._cal_notification)
            self.cal_supported = True
        except Exception:
            self.cal_supported = False
        if on_startup_stop is not None:
            on_startup_stop()
        await self.stop()  # startup fence; never assume the hardware is armed

    def _notification(self, _sender, data):
        if self.waiter is not None and not self.waiter.done():
            self.waiter.set_result(bytes(data))
        else:
            self.failed = True  # unexpected/duplicate reply

    def _cal_notification(self, _sender, data):
        if self.cal_waiter is not None and not self.cal_waiter.done():
            self.cal_waiter.set_result(bytes(data))
        else:
            self.failed = True  # unexpected/duplicate calibration reply

    async def _transact(self, payload):
        self.waiter = asyncio.get_running_loop().create_future()
        try:
            await self.client.write_gatt_char(self.cmd_uuid, payload, response=True)
            return await self.waiter
        finally:
            self.waiter.cancel()
            self.waiter = None

    async def _cal_transact(self, payload):
        self.cal_waiter = asyncio.get_running_loop().create_future()
        try:
            await self.client.write_gatt_char(self.cal_cmd_uuid, payload, response=True)
            return await self.cal_waiter
        finally:
            self.cal_waiter.cancel()
            self.cal_waiter = None

    async def _cal_exchange(self, op, gains=(0, 0, 0, 0), revision=0, signs=(1, 1, 1, 1)):
        if self.failed or not self.client.is_connected:
            raise ProtocolError("link/session unavailable; reconnect manually")
        if not self.cal_supported:
            raise ProtocolError("calibration characteristic unavailable")
        if self.in_flight:
            raise ProtocolError("only one command may be in flight")
        seq = self.cal_seq
        payload = encode_cal(op, seq, gains, revision)
        self.in_flight = True
        start = time.monotonic()
        try:
            async with asyncio.timeout(self.ack_timeout):
                raw = await self._cal_transact(payload)
            decoded = decode_cal_ack(raw)
            if (decoded["op"], decoded["seq"]) != (op, seq):
                raise ProtocolError("invalid CAL_ACK identity")
            if self.failed:
                raise ProtocolError("unexpected additional CAL_ACK")
            for idx, gain in enumerate(decoded["gains"]):
                if not (mc.MIN_GAIN_PERCENT <= gain <= mc.MAX_GAIN_PERCENT):
                    raise ProtocolError(f"invalid CAL_ACK gain M{idx + 1}={gain}")
            expected_crc = mc.profile_crc16(decoded["gains"], signs, decoded["revision"])
            if decoded["crc"] != expected_crc:
                raise ProtocolError("CAL_ACK profile CRC mismatch")
            self.cal_seq = 1 if seq == 65535 else seq + 1
            return CalResult(
                ok=(decoded["status"] == CAL_OK),
                status=decoded["status"],
                applied=decoded["applied"],
                gains=decoded["gains"],
                revision=decoded["revision"],
                crc=decoded["crc"],
                rtt_ms=(time.monotonic() - start) * 1000,
            )
        except BaseException as exc:
            self.failed = True
            self.armed = False
            raise
        finally:
            self.in_flight = False

    async def cal_get(self, signs=(1, 1, 1, 1)):
        return await self._cal_exchange(CAL_OP_GET, (0, 0, 0, 0), 0, signs)

    async def cal_set(self, gains, revision, signs=(1, 1, 1, 1)):
        return await self._cal_exchange(CAL_OP_SET, gains, revision, signs)

    async def _send_stop(self, payload):
        await self.client.write_gatt_char(self.cmd_uuid, payload, response=True)
