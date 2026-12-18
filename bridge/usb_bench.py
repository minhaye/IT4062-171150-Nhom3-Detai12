"""Interactive, exclusive ESP32 USB motor testing."""
import argparse
import asyncio
import contextlib
import logging
import queue
import re
import struct
import sys
import threading
import time

from ble_car import ProtocolError, STOP
from usb_car import BENCH_STOP, BENCH_STOPPED, PULSE, PULSE_ACK, UsbCar, client_factory

SHORT_MS = 1000
EXTENDED_MS = 10000
REFRESH_S = 0.050
PULSE_ARGS = struct.Struct("<BIh")
LOG = logging.getLogger(__name__)


def error_text(exc):
    return str(exc) or type(exc).__name__


def bounded_ms(value, limit):
    if not re.fullmatch(r"[0-9]{1,10}", value) or not 1 <= int(value) <= limit:
        raise ValueError(f"duration must be an integer from 1 to {limit} ms")
    return int(value)


def parse_pulse(line, limit):
    parts = line.lower().split()
    if len(parts) != 2 or not re.fullmatch(r"m[1-4]{1,4}", parts[0]):
        raise ValueError("enter m<motors> <milliseconds>, stop, or q")
    motors = parts[0][1:]
    if len(set(motors)) != len(motors):
        raise ValueError("select each motor at most once")
    mask = sum(1 << (int(motor) - 1) for motor in motors)
    return mask, bounded_ms(parts[1], limit)


class UsbBenchCar(UsbCar):
    allow_abandoned_reply = True

    async def pulse(self, mask, duration, duty):
        args = PULSE_ARGS.pack(mask, duration, duty)
        async with asyncio.timeout(self.ack_timeout):
            reply = await self._round_trip(PULSE, PULSE_ACK, self.session, self._command_frame_id(), args)
        if reply != args:
            raise ProtocolError("incorrect USB pulse confirmation")
        await self.arm()
        loop = asyncio.get_running_loop()
        deadline = loop.time() + duration / 1000
        await self.drive(duty, duty)
        while deadline - loop.time() > REFRESH_S:
            await asyncio.sleep(REFRESH_S)
            if deadline - loop.time() <= REFRESH_S:
                break
            await self.drive(duty, duty)
        await asyncio.sleep(max(0, deadline - loop.time()))

    async def confirm_stop(self):
        # STOP is independent of the inner command sequence. It can follow a
        # canceled write without waiting for that command's ACK.
        try:
            async with asyncio.timeout(self.ack_timeout):
                await self._round_trip(BENCH_STOP, BENCH_STOPPED, self.session, self._command_frame_id())
        except Exception as exc:
            detail = error_text(exc)
            if isinstance(exc, TimeoutError) and self.last_exchange:
                detail = f"{detail}: {self.last_exchange}"
            LOG.error("USB bench STOP confirmation failed: %s", detail)
            # If correlated zero readback is lost, still try the standard
            # fail-safe STOP and surface the failure to the operator.
            with contextlib.suppress(Exception):
                async with asyncio.timeout(self.ack_timeout):
                    await self._send_stop(self.encode_command(STOP, self.seq))
            raise ProtocolError(f"STOP unconfirmed ({detail}); cut motor power") from exc
        self.abandoned_reply = None
        self.seq = 1
        self.armed = False
        self.failed = False


def console_reader():
    """One requested line at a time; a blocked terminal read cannot delay shutdown."""
    requests = queue.Queue(maxsize=1)
    loop = asyncio.get_running_loop()

    def deliver(future, line, timestamp):
        if not future.done():
            future.set_result((line, timestamp))

    def worker():
        while True:
            future = requests.get()
            line = sys.stdin.readline()
            try:
                loop.call_soon_threadsafe(deliver, future, line, time.monotonic())
            except RuntimeError:  # event loop has exited
                return
            if not line:
                return

    threading.Thread(target=worker, daemon=True).start()

    async def read_line():
        future = loop.create_future()
        requests.put_nowait(future)
        return await future

    return read_line


async def interactive(car, max_ms, duty, read_line):
    async def confirm_stop():
        await car.confirm_stop()
        print("STOP confirmed: all PWM outputs zero", flush=True)

    async def stop_pulse(task, cancel):
        task_error = None
        if cancel and task is not None:
            task.cancel()
        try:
            if task is not None:
                if cancel:
                    result, = await asyncio.gather(task, return_exceptions=True)
                    if isinstance(result, BaseException) and not isinstance(result, asyncio.CancelledError):
                        task_error = result
                else:
                    try:
                        await task
                    except BaseException as exc:
                        if isinstance(exc, asyncio.CancelledError):
                            raise
                        task_error = exc
        finally:
            stopping = asyncio.create_task(confirm_stop())
            try:
                try:
                    await asyncio.shield(stopping)
                except asyncio.CancelledError:
                    await asyncio.shield(stopping)
                    raise
            except Exception as stop_error:
                if task_error is not None:
                    raise ProtocolError(
                        f"{error_text(stop_error)} (preceded by {error_text(task_error)})"
                    ) from stop_error
                raise
        if task_error is not None:
            raise task_error

    link_lost = asyncio.Event()
    car.on_link_lost = link_lost.set
    lost = asyncio.create_task(link_lost.wait())
    command = asyncio.create_task(read_line())
    pulse = None
    accept_motion_after = time.monotonic()
    try:
        while True:
            waiting = (lost, command) if pulse is None else (lost, command, pulse)
            done, _ = await asyncio.wait(waiting, return_when=asyncio.FIRST_COMPLETED)
            if lost in done:
                raise ProtocolError(f"USB serial lost: {car.link_error}")
            if command in done:
                raw, received = command.result()
                line = raw.strip().lower() if raw else "q"
                if line in ("q", "stop"):
                    task, pulse = pulse, None
                    await stop_pulse(task, cancel=True)
                    accept_motion_after = time.monotonic()
                    if line == "q":
                        return
                else:
                    try:
                        mask, duration = parse_pulse(line, max_ms)
                    except ValueError as exc:
                        print(exc, flush=True)
                        if pulse is not None:
                            task, pulse = pulse, None
                            await stop_pulse(task, cancel=True)
                            accept_motion_after = time.monotonic()
                    else:
                        if pulse is None and received >= accept_motion_after:
                            pulse = asyncio.create_task(car.pulse(mask, duration, duty))
                        else:
                            print("Test in progress or stopping; enter a new command after STOP", flush=True)
                command = asyncio.create_task(read_line())
            if pulse is not None and pulse in done:
                task, pulse = pulse, None
                await stop_pulse(task, cancel=False)
                accept_motion_after = time.monotonic()
    finally:
        command.cancel()
        lost.cancel()
        if pulse is not None:
            await stop_pulse(pulse, cancel=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--usb-port", type=str.strip, required=True)
    parser.add_argument("--interactive", action="store_true", required=True)
    parser.add_argument("--duty", required=True, help="signed PWM duty: -255..-1 or 1..255")
    parser.add_argument("--max-duration-ms", help="finite pulse limit (default: 1000 ms)")
    parser.add_argument("--extended", action="store_true",
                        help="assert freely rotating wheels and verified electrical limits")
    parser.add_argument("--log-level", default="INFO",
                        choices=("DEBUG", "INFO", "WARNING", "ERROR"))
    args = parser.parse_args(argv)
    if not args.usb_port:
        parser.error("--usb-port must name the ESP32-S3 serial port")
    if not re.fullmatch(r"[+-]?[0-9]{1,3}", args.duty):
        parser.error("--duty must be -255..-1 or 1..255")
    duty = int(args.duty)
    if not duty or not -255 <= duty <= 255:
        parser.error("--duty must be -255..-1 or 1..255")
    if args.extended and args.max_duration_ms is None:
        parser.error("--extended requires an explicit --max-duration-ms")
    try:
        max_arg = "1000" if args.max_duration_ms is None else args.max_duration_ms
        limit = bounded_ms(max_arg, EXTENDED_MS if args.extended else SHORT_MS)
    except ValueError as exc:
        parser.error(str(exc))
    try:
        import serial
    except ImportError:
        parser.error('install pyserial: python -m pip install "pyserial>=3.5,<4"')
    logging.basicConfig(level=getattr(logging, args.log_level))

    async def run():
        factory = client_factory(args.usb_port, "E" if args.extended else "B", serial)
        client = await factory()
        car = UsbBenchCar(client)
        try:
            try:
                await car.start()
            except BaseException:
                await car.emergency_stop()
                raise
            print(f"Startup STOP confirmed. Duty {duty}; limit {limit} ms. "
                  "Enter m<motors> <milliseconds>, stop, or q.", flush=True)
            print("If any motor stalls, abort the test and cut motor power. No automatic stall detection.",
                  flush=True)
            await interactive(car, limit, duty, console_reader())
        finally:
            await client.disconnect()

    try:
        asyncio.run(run())
    except KeyboardInterrupt:
        return 130
    except (OSError, TimeoutError, ProtocolError) as exc:
        print(f"USB bench failed: {error_text(exc)}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
