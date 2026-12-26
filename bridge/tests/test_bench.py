"""BENCH transport and operator cleanup with a simulated GATT client."""
import asyncio
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import ble_bench as bench
import ble_car as ble


class Device:
    is_connected = True
    armed = False

    def __init__(self, fault=None, disconnected=None):
        self.commands = []
        self.wrote_drive = asyncio.Event()
        self.fault = fault
        self.disconnected = disconnected
        self.peak = [0] * 4
        self.nonzero = [0] * 4

    async def factory(self):
        return self

    async def start_notify(self, uuid, callback):
        if uuid != bench.ACK:
            raise ValueError("wrong GATT service")
        self.callback = callback

    async def write_gatt_char(self, uuid, data, *, response):
        assert uuid == bench.CMD and response
        op, seq, duty, mask, duration = bench.COMMAND.unpack(data)
        self.commands.append((op, seq, duty, mask, duration))
        status, reason = 0, 0
        if op == ble.ARM:
            self.armed = True
        if op == ble.DRIVE:
            self.wrote_drive.set()
            if self.fault == "disconnect":
                await self.disconnect()
                await asyncio.Future()
            if self.fault == "pwm":
                self.armed = False
                status, reason = 3, 7
            else:
                self.peak = [abs(duty) if mask & (1 << i) else 0 for i in range(4)]
                self.nonzero = [120 if value else 0 for value in self.peak]
            if self.fault == "lost":
                return
            if self.fault == "pending":
                await asyncio.Future()
            if self.fault == "identity":
                seq += 1
        if op == ble.STOP:
            self.armed = False
            reason = 1 if any(self.peak) else 0
        self.callback(None, bench.REPLY.pack(op, seq, status, self.armed,
                                           *self.peak, *self.nonzero, reason, not self.armed))

    async def disconnect(self):
        self.is_connected = self.armed = False
        if self.disconnected is not None:
            self.disconnected.set()


class BenchTests(unittest.IsolatedAsyncioTestCase):
    async def test_each_motor_and_sides_use_only_the_requested_mask(self):
        for mask, duty in ((1, 255), (2, -255), (4, 1), (8, -1), (5, 30), (10, -30), (15, 60)):
            with self.subTest(mask=mask, duty=duty):
                device = Device()
                events = []
                await bench.run_bench(device.factory, mask, duty, 500, events.append)
                ops = [cmd[0] for cmd in device.commands]
                self.assertEqual(ops[:3], [ble.STOP, ble.PING, ble.ARM])
                self.assertTrue(ops[3:-1] and all(op == ble.DRIVE for op in ops[3:-1]))
                self.assertTrue(all(cmd[2:] == (duty, mask, 500) for cmd in device.commands[3:-1]))
                self.assertEqual(ops[-1], ble.STOP)
                self.assertFalse(device.armed or device.is_connected)
                self.assertIn(f"peak_M1_M4={tuple(device.peak)}", events[-1])
                self.assertIn("STOP=confirmed", events[-1])

    async def test_cancel_immediately_stops_and_closes_session(self):
        device = Device()
        events = []
        task = asyncio.create_task(bench.run_bench(device.factory, 1, 255, 1000, events.append))
        await device.wrote_drive.wait()
        task.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 0.25)
        self.assertEqual([cmd[0] for cmd in device.commands], [ble.STOP, ble.PING, ble.ARM, ble.DRIVE, ble.STOP])
        self.assertIn("STOP=confirmed", events[-1])
        self.assertFalse(device.armed or device.is_connected)

    async def test_cancel_during_drive_write_sends_best_effort_stop(self):
        device = Device("pending")
        events = []
        task = asyncio.create_task(bench.run_bench(device.factory, 1, 255, 1000, events.append))
        await device.wrote_drive.wait()
        task.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 0.25)
        self.assertEqual([cmd[0] for cmd in device.commands],
                         [ble.STOP, ble.PING, ble.ARM, ble.DRIVE, ble.STOP])
        self.assertIn("STOP=unconfirmed", events[-2])
        self.assertFalse(device.is_connected)

    async def test_lost_wrong_ack_and_pwm_error_send_stop_without_replay(self):
        for fault, error in (("lost", asyncio.TimeoutError), ("identity", ble.ProtocolError),
                             ("pwm", ble.ProtocolError)):
            with self.subTest(fault=fault):
                device = Device(fault)
                events = []
                with self.assertRaises(error):
                    await bench.run_bench(device.factory, 1, 255, 1000, events.append)
                self.assertEqual([cmd[0] for cmd in device.commands],
                                 [ble.STOP, ble.PING, ble.ARM, ble.DRIVE, ble.STOP])
                self.assertIn("STOP=unconfirmed", events[-2])
                self.assertFalse(device.is_connected)

    async def test_disconnect_reports_missing_stop_without_reconnect(self):
        disconnected = asyncio.Event()
        device = Device("disconnect", disconnected)
        events = []
        with self.assertRaisesRegex(ble.ProtocolError, "disconnected"):
            await asyncio.wait_for(
                bench.run_bench(device.factory, 8, 50, 1000, events.append, disconnected), 0.15)
        self.assertEqual([cmd[0] for cmd in device.commands], [ble.STOP, ble.PING, ble.ARM, ble.DRIVE])
        self.assertIn("peak_M1_M4=unavailable", events[-2])
        self.assertIn("STOP=unconfirmed", events[-2])


class LogFileTests(unittest.TestCase):
    def test_cli_appends_utf8_log(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "bench results.log"
            path.write_text("earlier run\n", encoding="utf-8")
            argv = ["ble_bench.py", "--motor", "4", "--duty", "-1", "--duration-ms", "500",
                    "--log-file", str(path)]
            with patch.object(sys, "argv", argv), patch.object(
                bench, "real_client_factory", return_value=Device().factory
            ):
                self.assertEqual(bench.main(), 0)
            text = path.read_text(encoding="utf-8")
            self.assertTrue(text.startswith("earlier run\n"))
            self.assertIn("requested_duty=-1", text)
            self.assertIn("STOP=confirmed", text)

    async def test_duration_limits_and_default(self):
        self.assertEqual(bench.MIN_MOTION_MS, 500)
        self.assertEqual(bench.MAX_MOTION_MS, 10000)
        self.assertEqual(bench.DEFAULT_MOTION_MS, 1000)
        for bad_ms in (499, 10001):
            with self.subTest(bad_ms=bad_ms):
                with self.assertRaisesRegex(ValueError, "duration"):
                    await bench.run_bench(Device().factory, 1, 50, bad_ms)

        device = Device()
        events = []
        task = asyncio.create_task(bench.run_bench(device.factory, 15, 150, 10000, events.append))
        await device.wrote_drive.wait()
        task.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 0.25)
        self.assertTrue(any(cmd[0] == ble.DRIVE and cmd[4] == 10000 for cmd in device.commands))
        self.assertEqual(device.commands[-1][0], ble.STOP)
        self.assertIn("STOP=confirmed", events[-1])


class LogFileTests(unittest.TestCase):
    def test_cli_appends_utf8_log(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "bench results.log"
            path.write_text("earlier run\n", encoding="utf-8")
            argv = ["ble_bench.py", "--motor", "4", "--duty", "-1", "--duration-ms", "500",
                    "--log-file", str(path)]
            with patch.object(sys, "argv", argv), patch.object(
                bench, "real_client_factory", return_value=Device().factory
            ):
                self.assertEqual(bench.main(), 0)
            text = path.read_text(encoding="utf-8")
            self.assertTrue(text.startswith("earlier run\n"))
            self.assertIn("requested_duty=-1", text)
            self.assertIn("STOP=confirmed", text)

    def test_cli_default_and_range_validation(self):
        orig_run = bench.run_bench
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "default.log"
            argv = ["ble_bench.py", "--side", "left", "--duty", "150", "--log-file", str(path)]
            async def quick_run(factory, mask, duty, duration_ms, emit=print, disconnected=None):
                self.assertEqual(duration_ms, 1000)
                await orig_run(factory, mask, duty, 500, emit, disconnected)
            with patch.object(sys, "argv", argv), patch.object(
                bench, "real_client_factory", return_value=Device().factory
            ), patch.object(bench, "run_bench", side_effect=quick_run):
                self.assertEqual(bench.main(), 0)
        for bad_ms in ("499", "10001"):
            with patch.object(sys, "argv", ["ble_bench.py", "--motor", "1", "--duty", "50", "--duration-ms", bad_ms]):
                with self.assertRaises(SystemExit) as ctx:
                    bench.main()
                self.assertEqual(ctx.exception.code, 2)
