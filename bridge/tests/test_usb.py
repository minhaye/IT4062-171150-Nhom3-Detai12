"""USB transport against a fake COM port, with real loopback TCP."""
import asyncio
import binascii
import os
import sys
import threading
import time
import unittest
from unittest.mock import Mock, patch

from test_bridge import Client, ble, vb
import usb_car as usb
import usb_bench as bench


class Port:
    def __init__(self):
        self.is_open = True
        self.removed = False
        self.token = 0xBABE
        self.armed = False
        self.mode = None
        self.fault = None
        self.traffic = []
        self.rx = bytearray()
        self.lock = threading.Lock()
        self.fragment = 256
        self.pulse_args = None
        self.hold_drive_ack = False
        self.held = b""
        self.drop_pulse = False
        self.drop_bench_stop = False

    def read(self, size):
        if self.removed:
            raise OSError("USB removed")
        with self.lock:
            size = min(size, self.fragment)
            chunk = bytes(self.rx[:size])
            del self.rx[:size]
            return chunk

    def write(self, data):
        if self.removed:
            raise OSError("USB removed")
        [(kind, identity, rid, payload)] = usb.Parser().feed(data)
        with self.lock:
            self.traffic.append((kind, identity, rid, payload))
            if kind == usb.HELLO:
                self.armed = False
                self.mode = None
                self.token += 1
                reply = usb.frame(usb.CHALLENGE, identity, rid, usb.TOKEN.pack(self.token))
            elif identity != self.token:
                self.armed = False
                return len(data)
            elif kind == usb.CONFIG:
                assert not self.armed and self.mode is None
                self.mode = payload
                reply = usb.frame(usb.CONFIG_ACK, identity, rid, payload)
            elif kind == usb.PULSE:
                assert self.mode in (b"B", b"E") and not self.armed
                if self.drop_pulse:
                    return len(data)
                self.pulse_args = bench.PULSE_ARGS.unpack(payload)
                reply = usb.frame(usb.PULSE_ACK, identity, rid, payload)
            elif kind == usb.BENCH_STOP:
                assert self.mode in (b"B", b"E")
                self.pulse_args = None
                self.armed = False
                if self.drop_bench_stop:
                    return len(data)
                reply = self.held + usb.frame(usb.BENCH_STOPPED, identity, rid)
                self.held = b""
            else:
                op, seq, left, right = ble.COMMAND.unpack(payload)
                assert self.mode is not None
                if op == ble.STOP:
                    self.armed = False
                if op == ble.ARM:
                    self.armed = True
                if op == ble.DRIVE and self.mode in (b"B", b"E"):
                    assert self.armed and self.pulse_args is not None
                    assert left == right == self.pulse_args[2]
                fault, self.fault = self.fault, None
                if fault == "silent":
                    return len(data)
                if fault == "session":
                    identity -= 1
                if fault == "request":
                    rid -= 1
                if fault == "sequence":
                    seq += 1
                ack = ble.REPLY.pack(op, seq, int(fault == "status"),
                                     2 if fault == "state" else self.armed)
                reply = usb.frame(usb.ACK, identity, rid, ack)
                if fault == "duplicate":
                    reply += reply
                if fault == "malformed":
                    reply = reply[:2] + b"g" + reply[3:]
                if op == ble.DRIVE and self.hold_drive_ack:
                    self.held = reply
                    return len(data)
            self.rx.extend(reply)
        return len(data)

    def close(self):
        self.is_open = False

    def commands(self):
        return [ble.COMMAND.unpack(data) for kind, _, _, data in self.traffic if kind == usb.COMMAND]


class CodecTests(unittest.TestCase):
    def test_fragmented_coalesced_and_bounded(self):
        a = usb.frame(usb.HELLO, 0x0807060504030201, 0)
        self.assertEqual(a, b"!010102030405060708000000007ec0\n")
        b = usb.frame(usb.CONFIG, 43, 1, b"X")
        parser = usb.Parser()
        self.assertEqual(list(parser.feed(a[:5])), [])
        self.assertEqual(list(parser.feed(a[5:] + b)), [(usb.HELLO, 0x0807060504030201, 0, b""),
                                                        (usb.CONFIG, 43, 1, b"X")])
        wrong_length = usb.HEADER.pack(usb.ACK, 43, 2) + b"\x00" * 6
        crc = usb.CRC.pack(binascii.crc_hqx(wrong_length, 0xffff))
        for bad in (b"!" + b"0" * (usb.MAX_HEX + 1), a[:-3] + b"00\n", b"!\n",
                    b"!" + (wrong_length + crc).hex().encode() + b"\n"):
            with self.subTest(bad=bad), self.assertRaises(ble.ProtocolError):
                list(usb.Parser().feed(bad))

    def test_usb_cli_does_not_create_a_ble_client(self):
        serial = Mock()
        with patch.dict(sys.modules, {"serial": serial, "bleak": None}), \
                patch.object(vb, "real_client_factory", side_effect=AssertionError("BLE used")), \
                patch.object(vb, "Bridge") as bridge, patch.object(vb.asyncio, "run") as run:
            run.side_effect = lambda coroutine: coroutine.close()
            self.assertEqual(vb.main(["--usb-port", "COM5", "--motor-mode", "Y"]), 0)
            self.assertEqual(bridge.call_args.kwargs["car_type"], usb.UsbCar)


class UsbTests(unittest.IsolatedAsyncioTestCase):
    async def start(self, port, mode="X", factory=None):
        async def open_mock():
            port.is_open = True
            return usb.UsbLink(port, mode)

        bridge = vb.Bridge(factory or open_mock, car_type=usb.UsbCar, transport="USB")
        server = await bridge.serve("127.0.0.1", 0)
        self.addCleanup(server.close)
        client = Client(*await asyncio.open_connection("127.0.0.1", server.sockets[0].getsockname()[1]))
        self.addAsyncCleanup(client.close)
        status = await client.recv()
        return bridge, client, status

    async def exchange(self, client, op, left=0, right=0):
        rid = client.request(op, left, right)
        reply = await client.recv_reply()
        self.assertEqual((reply["op"], reply["id"], reply["mock"]), (op, rid, False))
        return reply

    async def test_startup_fragmentation_then_exact_device_exchanges(self):
        for mode in "XYZ":
            with self.subTest(mode=mode):
                port = Port()
                port.fragment = 7
                bridge, client, status = await self.start(port, mode)
                self.assertTrue(status["ready"])
                self.assertFalse(status["armed"])
                self.assertEqual(port.mode, mode.encode())
                self.assertEqual([kind for kind, *_ in port.traffic], [usb.HELLO, usb.CONFIG, usb.COMMAND])
                self.assertEqual(port.commands(), [(ble.STOP, 1, 0, 0)])
                for op, axes, armed in ((ble.PING, (0, 0), False), (ble.ARM, (0, 0), True),
                                        (ble.DRIVE, (-44, 55), True), (ble.STOP, (0, 0), False)):
                    reply = await self.exchange(client, op, *axes)
                    self.assertEqual((reply["ok"], reply["armed"]), (True, armed))
                self.assertEqual([cmd[1] for cmd in port.commands()], list(range(1, 6)))
                bridge.active.cancel()
                await asyncio.gather(bridge.active, return_exceptions=True)
                self.assertFalse(port.is_open or port.armed)

    async def test_bad_ack_fails_closed_without_replay(self):
        for fault in ("session", "request", "sequence", "state", "status", "duplicate", "malformed", "silent"):
            with self.subTest(fault=fault):
                port = Port()
                _, client, _ = await self.start(port)
                self.assertTrue((await self.exchange(client, ble.ARM))["ok"])
                port.fault = fault
                reply = await self.exchange(client, ble.DRIVE, 90, 90)
                self.assertEqual((reply["ok"], reply["err"], reply["ready"]), (False, vb.E_DEVICE, False))
                self.assertEqual((await client.recv())["err"], vb.E_DEVICE)
                self.assertTrue(await client.eof())
                self.assertFalse(port.armed)
                self.assertEqual([cmd[0] for cmd in port.commands()], [ble.STOP, ble.ARM, ble.DRIVE, ble.STOP])

    async def test_open_failure_and_missing_startup_stop_never_report_ready(self):
        serial = Mock()
        serial.Serial.return_value.open.side_effect = OSError("COM busy")
        _, client, status = await self.start(Port(), factory=usb.client_factory("COM5", "X", serial))
        self.assertEqual((status["err"], status["ready"]), (vb.E_START, False))
        self.assertTrue(await client.eof())
        serial.Serial.return_value.close.assert_called_once()

        port = Port()
        port.fault = "silent"
        _, client, status = await self.start(port)
        self.assertEqual((status["err"], status["ready"]), (vb.E_START, False))
        self.assertTrue(await client.eof())
        self.assertTrue(all(cmd[0] == ble.STOP for cmd in port.commands()))

    async def test_reset_disconnect_and_new_tcp_connection(self):
        port = Port()
        bridge, client, _ = await self.start(port)
        self.assertTrue((await self.exchange(client, ble.ARM))["ok"])
        self.assertTrue((await self.exchange(client, ble.DRIVE, 90, 90))["ok"])
        old_token = port.token
        port.token += 1  # board reset invalidates the old device token
        self.assertEqual((await self.exchange(client, ble.PING))["err"], vb.E_DEVICE)
        self.assertEqual((await client.recv())["err"], vb.E_DEVICE)
        self.assertTrue(await client.eof())
        self.assertIsNone(bridge.active)
        old_count = len(port.commands())

        _, client, status = await self.start(port)
        self.assertGreater(port.token, old_token)
        self.assertTrue(status["ready"])
        self.assertFalse(status["armed"])
        self.assertEqual((await self.exchange(client, ble.DRIVE, 90, 90))["err"], vb.E_NOT_READY)
        self.assertEqual(port.commands()[old_count:], [(ble.STOP, 1, 0, 0)])
        port.removed = True
        self.assertEqual((await client.recv())["err"], vb.E_DEVICE)
        self.assertTrue(await client.eof())

    async def test_teardown_waits_for_inflight_write_before_stop(self):
        entered = asyncio.Event()
        release = threading.Event()
        loop = asyncio.get_running_loop()

        class DelayedPort(Port):
            def write(self, data):
                [(kind, _, _, payload)] = usb.Parser().feed(data)
                if kind == usb.COMMAND and payload[0] == ble.DRIVE:
                    loop.call_soon_threadsafe(entered.set)
                    if not release.wait(0.5):
                        raise TimeoutError("test write stalled")
                return super().write(data)

        port = DelayedPort()
        bridge, client, _ = await self.start(port)
        self.assertTrue((await self.exchange(client, ble.ARM))["ok"])
        client.request(ble.DRIVE, 70, 70)
        await asyncio.wait_for(entered.wait(), 1)
        active = bridge.active
        active.cancel()
        release.set()
        await asyncio.gather(active, return_exceptions=True)
        self.assertEqual([cmd[0] for cmd in port.commands()], [ble.STOP, ble.ARM, ble.DRIVE, ble.STOP])
        self.assertFalse(port.armed or port.is_open)

    async def test_ten_seconds_of_motion_and_repeated_neutral(self):
        port = Port()
        _, client, status = await self.start(port)
        self.assertTrue(status["ready"])
        self.assertTrue((await self.exchange(client, ble.ARM))["ok"])
        start = previous = time.monotonic()
        cycle = 0
        while time.monotonic() - start < 10.0:
            axes = (55, -55) if cycle % 4 < 2 else (0, 0)
            reply = await self.exchange(client, ble.DRIVE, *axes)
            now = time.monotonic()
            self.assertLess(now - previous, 0.300)
            self.assertTrue(reply["ok"] and reply["armed"])
            previous = now
            cycle += 1
            await asyncio.sleep(0.075)
        self.assertTrue((await self.exchange(client, ble.STOP))["ok"])
        self.assertFalse(port.armed)
        self.assertGreater(len(port.commands()), 50)


class BenchTests(unittest.IsolatedAsyncioTestCase):
    def test_motor_masks_and_duration_validation(self):
        for mask in range(1, 16):
            motors = "".join(str(i + 1) for i in range(4) if mask & (1 << i))
            self.assertEqual(bench.parse_pulse(f"m{motors} 10000", 10000), (mask, 10000))
        for line in ("m 3", "m0 3", "m11 3", "m14 0", "m4 -1", "m4 1.5", "m4 1s",
                     "m4 1001", "m4 4294967296", "m4 inf", "m4", "m4 1 2"):
            with self.subTest(line=line), self.assertRaises(ValueError):
                bench.parse_pulse(line, 1000)
        for args in ([], ["--duty", "0"], ["--duty", "256"], ["--duty", "2_0"], ["--duty", "1", "--extended"],
                     ["--duty", "1", "--max-duration-ms", "1001"],
                     ["--duty", "1", "--extended", "--max-duration-ms", "10001"]):
            with patch("sys.stderr"), self.assertRaises(SystemExit) as failure:
                bench.main(["--usb-port", "COM5", "--interactive", *args])
            self.assertEqual(failure.exception.code, 2)

    async def start(self, port, mode="B"):
        link = usb.UsbLink(port, mode)
        self.addAsyncCleanup(link.disconnect)
        car = bench.UsbBenchCar(link)
        await car.start()
        self.assertFalse(port.armed)
        self.assertEqual(port.commands(), [(ble.STOP, 1, 0, 0)])
        return car

    async def wait_until(self, predicate, timeout=1):
        async with asyncio.timeout(timeout):
            while not predicate():
                await asyncio.sleep(0.005)

    async def test_normal_pulse_refresh_stop_and_next_pulse(self):
        port = Port()
        car = await self.start(port, "E")
        await car.pulse(0b1010, 170, -44)
        self.assertEqual(port.pulse_args, (0b1010, 170, -44))
        self.assertGreaterEqual(len([c for c in port.commands() if c[0] == ble.DRIVE]), 2)
        await car.confirm_stop()
        self.assertFalse(port.armed)
        await car.pulse(15, 1, 25)
        await car.confirm_stop()
        self.assertFalse(port.armed)
        self.assertEqual([c[1] for c in port.commands() if c[0] == ble.ARM], [2, 1])

    async def test_port_ownership_and_switch_back_to_production(self):
        owner = None
        device = Port()
        device.is_open = False

        class Handle:
            def __init__(self, **options):
                self.is_open = False
                if os.name == "posix":
                    assert options["exclusive"] is True

            def open(self):
                nonlocal owner
                assert self.port == "test-esp32"
                if owner is not None:
                    raise OSError("port already in use")
                owner = self
                self.is_open = True

            def close(self):
                nonlocal owner
                if owner is self:
                    owner = None
                self.is_open = False

            def reset_output_buffer(self):
                pass

            def reset_input_buffer(self):
                device.rx.clear()

            read = staticmethod(device.read)
            write = staticmethod(device.write)

        serial = Mock(Serial=Handle)
        production = usb.client_factory("test-esp32", "Z", serial)
        tester = usb.client_factory("test-esp32", "E", serial)
        link = await production()
        try:
            await usb.UsbCar(link).start()
            with self.assertRaisesRegex(OSError, "port already in use"):
                await tester()
        finally:
            await link.disconnect()
        link = await tester()
        try:
            car = bench.UsbBenchCar(link)
            await car.start()
            await car.pulse(0b1001, 1, 35)
            await car.confirm_stop()
            with self.assertRaisesRegex(OSError, "port already in use"):
                await production()
        finally:
            await link.disconnect()
        link = await production()
        try:
            previous = len(device.commands())
            await usb.UsbCar(link).start()
            self.assertEqual(device.mode, b"Z")
            self.assertEqual(device.commands()[previous:], [(ble.STOP, 1, 0, 0)])
            self.assertFalse(device.armed)
        finally:
            await link.disconnect()

    async def test_interactive_stop_without_waiting_for_drive_ack(self):
        for stop in ("stop", "m1 junk"):
            with self.subTest(stop=stop):
                port = Port()
                car = await self.start(port)
                port.hold_drive_ack = True
                commands = asyncio.Queue()
                running = asyncio.create_task(bench.interactive(car, 1000, 42, commands.get))
                self.addCleanup(running.cancel)
                await asyncio.sleep(0)
                commands.put_nowait(("m14 1000\n", time.monotonic()))
                await self.wait_until(lambda: bool(port.held))
                commands.put_nowait(("m3 1000\n", time.monotonic()))  # rejected while busy
                commands.put_nowait((stop + "\n", time.monotonic()))
                await self.wait_until(lambda: not port.armed, timeout=0.25)
                self.assertEqual([c[0] for c in port.commands()], [ble.STOP, ble.ARM, ble.DRIVE])
                commands.put_nowait(("q\n", time.monotonic()))
                await asyncio.wait_for(running, 1)
                self.assertIsNone(car.abandoned_reply)
                self.assertFalse(car.failed)

    async def test_interrupt_and_serial_loss(self):
        for unplug in (False, True):
            with self.subTest(unplug=unplug):
                port = Port()
                car = await self.start(port)
                commands = asyncio.Queue()
                running = asyncio.create_task(bench.interactive(car, 1000, 42, commands.get))
                self.addCleanup(running.cancel)
                await asyncio.sleep(0)
                commands.put_nowait(("m1234 1000\n", time.monotonic()))
                await self.wait_until(lambda: port.armed)
                if unplug:
                    port.removed = True
                    with self.assertRaisesRegex(ble.ProtocolError, "STOP unconfirmed"):
                        await asyncio.wait_for(running, 1)
                else:
                    running.cancel()
                    with self.assertRaises(asyncio.CancelledError):
                        await asyncio.wait_for(running, 1)
                    self.assertFalse(port.armed)

    async def test_immediate_and_repeated_bench_stop_without_motion(self):
        port = Port()
        car = await self.start(port, "B")
        commands = asyncio.Queue()
        running = asyncio.create_task(bench.interactive(car, 1000, 30, commands.get))
        self.addCleanup(running.cancel)
        await asyncio.sleep(0)
        commands.put_nowait(("stop\n", time.monotonic()))
        commands.put_nowait(("stop\n", time.monotonic()))
        commands.put_nowait(("q\n", time.monotonic()))
        await asyncio.wait_for(running, 1)
        bench_stops = [rid for kind, _, rid, _ in port.traffic if kind == usb.BENCH_STOP]
        self.assertEqual(bench_stops, [3, 4, 5])
        self.assertFalse(port.armed)

    async def test_pulse_refresh_stops_before_expiry_margin(self):
        port = Port()
        car = await self.start(port, "B")
        for duration_ms in (60, 110, 175):
            with self.subTest(duration_ms=duration_ms):
                start = time.monotonic()
                await car.pulse(0b1111, duration_ms, 35)
                elapsed_ms = (time.monotonic() - start) * 1000
                self.assertGreaterEqual(elapsed_ms, duration_ms - 5)
                await car.confirm_stop()

    async def test_error_reporting_preserves_timeout_and_pulse_error(self):
        port = Port()
        car = await self.start(port, "B")
        car.ack_timeout = 0.05
        port.drop_bench_stop = True
        with self.assertRaises(ble.ProtocolError) as ctx:
            await car.confirm_stop()
        self.assertNotIn("()", str(ctx.exception))
        self.assertIn("TimeoutError", str(ctx.exception))
        self.assertIn("type=9 request=3", str(ctx.exception))

        port = Port()
        car = await self.start(port, "B")
        car.ack_timeout = 0.05
        port.drop_pulse = True
        port.drop_bench_stop = True
        commands = asyncio.Queue()
        running = asyncio.create_task(bench.interactive(car, 1000, 30, commands.get))
        self.addCleanup(running.cancel)
        await asyncio.sleep(0)
        commands.put_nowait(("m1 100\n", time.monotonic()))
        with self.assertRaises(ble.ProtocolError) as ctx:
            await asyncio.wait_for(running, 1)
        self.assertIn("STOP unconfirmed", str(ctx.exception))
        self.assertIn("preceded by TimeoutError", str(ctx.exception))

    def test_cli_accepts_log_level(self):
        serial = Mock()
        with patch.dict(sys.modules, {"serial": serial}), \
                patch.object(bench, "client_factory"), \
                patch.object(bench.asyncio, "run") as run:
            run.side_effect = lambda coroutine: coroutine.close()
            self.assertEqual(
                bench.main(["--usb-port", "COM5", "--interactive", "--duty", "30", "--log-level", "DEBUG"]),
                0,
            )
