"""Run a bounded, lifted-wheel test on the dedicated IT4062-BENCH firmware."""
import argparse
import asyncio
import logging
from pathlib import Path
import struct
import sys
from datetime import datetime, timezone

import ble_car as ble
from vctl_ble_bridge import FENCE_TIMEOUT, START_TIMEOUT, real_client_factory

NAME = "IT4062-BENCH"
SERVICE = "a1f40620-4b12-4a01-8b01-000000000011"
CMD = "a1f40620-4b12-4a01-8b01-000000000012"
ACK = "a1f40620-4b12-4a01-8b01-000000000013"
COMMAND = struct.Struct("<BHhBH")
REPLY = struct.Struct("<BHBB4B4HBB")
SIDES = {"left": 5, "right": 10, "both": 15}
END = ("none", "STOP", "timeout", "watchdog", "disconnect", "fault", "ACK fault", "PWM fault")
MAX_MOTION_MS = 10000
MIN_MOTION_MS = 500
DEFAULT_MOTION_MS = 1000
REFRESH_PERIOD = 0.05


class BenchCar(ble.BleCar):
    cmd_uuid, ack_uuid = CMD, ACK
    ack_timeout = 0.20

    def __init__(self, client, mask, duration_ms):
        super().__init__(client)
        self.mask, self.duration_ms = mask, duration_ms
        self.final_report = None

    def encode_command(self, op, seq, duty, _unused):
        if op == ble.DRIVE:
            return COMMAND.pack(op, seq, duty, self.mask, self.duration_ms)
        return COMMAND.pack(op, seq, 0, 0, 0)

    def decode_ack(self, raw, op, seq):
        if len(raw) != REPLY.size:
            raise ble.ProtocolError("invalid BENCH ACK length")
        ack_op, ack_seq, status, armed, *report = REPLY.unpack(raw)
        reason, zero = report[-2:]
        if reason >= len(END) or zero not in (0, 1):
            raise ble.ProtocolError("invalid BENCH report state")
        if (ack_op, ack_seq) == (op, seq) and op == ble.STOP and not armed:
            self.final_report = report
            if status == 0 and not zero:
                raise ble.ProtocolError("BENCH STOP did not verify zero PWM")
        return ack_op, ack_seq, status, armed


async def run_bench(client_factory, mask, duty, duration_ms, emit=print, disconnected=None):
    if not MIN_MOTION_MS <= duration_ms <= MAX_MOTION_MS:
        raise ValueError("bench pulse duration outside bounded range")
    if mask not in (0, 1, 2, 4, 8, *SIDES.values()) or bool(mask) != bool(duty) or abs(duty) > 255:
        raise ValueError("invalid bench motor selection or duty")

    loop = asyncio.get_running_loop()
    events = []
    stop_result = "unconfirmed"
    client = car = None

    def record(op, ack):
        events.append((op, ack.rtt_ms))

    async def exchange(awaitable):
        if disconnected is None:
            return await awaitable
        command = asyncio.create_task(awaitable)
        lost = asyncio.create_task(disconnected.wait())
        try:
            await asyncio.wait((command, lost), return_when=asyncio.FIRST_COMPLETED)
            if lost.done():
                raise ble.ProtocolError("BLE disconnected")
            return command.result()
        finally:
            command.cancel()
            lost.cancel()
            await asyncio.gather(command, lost, return_exceptions=True)

    async def pause(seconds):
        if disconnected is None:
            await asyncio.sleep(seconds)
        else:
            try:
                await asyncio.wait_for(disconnected.wait(), seconds)
            except asyncio.TimeoutError:
                return
            raise ble.ProtocolError("BLE disconnected")

    try:
        client = await asyncio.wait_for(client_factory(), START_TIMEOUT)
        car = BenchCar(client, mask, duration_ms)
        await asyncio.wait_for(exchange(car.start()), START_TIMEOUT)
        car.final_report = None  # fail closed if the final STOP reply is missing
        record("PING", await exchange(car.ping()))
        if mask:
            record("ARM", await exchange(car.arm()))
            deadline = loop.time() + duration_ms / 1000
            while loop.time() + car.ack_timeout < deadline:
                sent = loop.time()
                record("DRIVE", await exchange(car.drive(duty, 0)))
                next_send = sent + REFRESH_PERIOD
                if next_send + car.ack_timeout >= deadline:
                    break
                await pause(max(0, next_send - loop.time()))
            await pause(max(0, deadline - loop.time()))
    finally:
        try:
            if car is not None:
                if not car.failed and client.is_connected:
                    # The STOP exchange can fail after its write. End the
                    # session after the fallback and never retry ARM/DRIVE.
                    try:
                        record("STOP", await exchange(car.stop()))
                        stop_result = "confirmed"
                    except (Exception, asyncio.CancelledError):
                        await car.emergency_stop()
                        raise
                elif client.is_connected:
                    await car.emergency_stop()
        finally:
            try:
                if client is not None:
                    await asyncio.wait_for(client.disconnect(), FENCE_TIMEOUT)
            finally:
                report = car.final_report if car else None
                for op, rtt_ms in events:
                    emit(f"{op} BLE RTT={rtt_ms:.1f} ms")
                peak = tuple(report[:4]) if report else "unavailable"
                nonzero = tuple(report[4:8]) if report else "unavailable"
                reason = END[report[8]] if report else "unavailable"
                emit(f"SUMMARY mask=0x{mask:x} requested_duty={duty} duration_ms={duration_ms} "
                     f"peak_M1_M4={peak} nonzero_ms_M1_M4={nonzero} "
                     f"BLE_RTT_ms=[{', '.join(f'{rtt:.1f}' for _, rtt in events)}] "
                     f"end={reason} STOP={stop_result}")
                if stop_result != "confirmed":
                    emit("Final STOP unconfirmed. Cut motor power.")

    if mask and (
        reason not in ("STOP", "timeout") or
        peak != tuple(abs(duty) if mask & (1 << i) else 0 for i in range(4)) or
        any(bool(ms) != bool(mask & (1 << i)) for i, ms in enumerate(nonzero))
    ):
        raise ble.ProtocolError("BENCH output or termination differed from the request")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ble-name", default=NAME)
    parser.add_argument("--ble-address")
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--motor", type=int, choices=(1, 2, 3, 4))
    selection.add_argument("--side", choices=tuple(SIDES), help="omit selection for STOP/PING only")
    parser.add_argument("--duty", type=int, help="signed duty, -255 to 255, excluding 0")
    parser.add_argument("--duration-ms", type=int, default=DEFAULT_MOTION_MS)
    parser.add_argument("--log-file", type=Path, help="append this run's results to a UTF-8 file")
    args = parser.parse_args()
    mask = (1 << (args.motor - 1)) if args.motor else SIDES.get(args.side, 0)
    if bool(mask) != (args.duty is not None):
        parser.error("select --motor or --side together with --duty")
    if args.duty is not None and not (0 < abs(args.duty) <= 255):
        parser.error("--duty must be in [-255,255] and nonzero")
    if not MIN_MOTION_MS <= args.duration_ms <= MAX_MOTION_MS:
        parser.error(f"--duration-ms must be {MIN_MOTION_MS}–{MAX_MOTION_MS}")

    async def run(emit):
        disconnected = asyncio.Event()
        loop = asyncio.get_running_loop()
        factory = real_client_factory(args.ble_name, args.ble_address, 10.0,
                                      disconnected_callback=lambda _: loop.call_soon_threadsafe(disconnected.set))
        await run_bench(factory, mask, args.duty or 0, args.duration_ms, emit, disconnected)

    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    lines = [datetime.now(timezone.utc).isoformat()]

    def emit(line):
        lines.append(line)
        print(line, flush=True)

    print("Lift all wheels and keep the motor power cutoff within reach.", flush=True)
    code = 0
    try:
        # Check the path before allowing motion. Write the buffered report only
        # once the session is closed, so file/console I/O cannot delay STOP.
        if args.log_file:
            with args.log_file.open("a", encoding="utf-8"):
                pass
        asyncio.run(run(emit))
    except KeyboardInterrupt:
        emit("Test cancelled")
        code = 130
    except Exception as exc:
        emit(f"BLE bench failed: {exc!r}")
        code = 1
    if args.log_file:
        try:
            with args.log_file.open("a", encoding="utf-8") as log:
                log.write("\n".join(lines) + "\n")
        except OSError as exc:
            print(f"Cannot save BENCH log: {exc}", file=sys.stderr, flush=True)
            return code or 1
    return code


if __name__ == "__main__":
    sys.exit(main())
