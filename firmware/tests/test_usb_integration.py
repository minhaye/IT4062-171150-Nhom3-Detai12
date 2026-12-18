"""Integration tests running real bridge/usb_car.py & bridge/usb_bench.py against compiled C++ usb_session_harness."""
import asyncio
import pathlib
import subprocess
import sys
import threading
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "bridge"))

import ble_car as ble
import usb_bench as bench
import usb_car as usb


class HarnessPort:
    def __init__(self, binary_path):
        self.proc = subprocess.Popen(
            [str(binary_path)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        self.is_open = True
        self.lock = threading.Lock()
        self.rx = bytearray()
        self.logs = []
        self.armed = False
        self.zero = True
        self.last_tick = time.monotonic()

    def _cmd(self, text):
        self.proc.stdin.write(text + "\n")
        self.proc.stdin.flush()
        while True:
            line = self.proc.stdout.readline()
            if not line:
                raise OSError("usb_session_harness exited")
            line = line.strip()
            if line.startswith("RX "):
                self.rx.extend(bytes.fromhex(line[3:]))
            elif line.startswith("LOG "):
                self.logs.append(line[4:])
            elif line.startswith("STATE "):
                parts = dict(kv.split("=") for kv in line[6:].split())
                self.armed = parts["armed"] == "1"
                self.zero = parts["zero"] == "1"
                return

    def read(self, size):
        with self.lock:
            now = time.monotonic()
            delta_ms = max(1, int((now - self.last_tick) * 1000))
            self.last_tick = now
            self._cmd(f"TICK {delta_ms}")
            chunk = bytes(self.rx[:size])
            del self.rx[:size]
            return chunk

    def write(self, data):
        with self.lock:
            self._cmd(f"TX {data.hex()}")
            self._cmd("TICK 2")
        return len(data)

    def inject(self, cmd):
        with self.lock:
            self._cmd(cmd)

    def close(self):
        self.is_open = False
        with self.lock:
            if self.proc.poll() is None:
                self.proc.stdin.close()
                self.proc.wait(timeout=5)
            else:
                if self.proc.stdin and not self.proc.stdin.closed:
                    self.proc.stdin.close()
            if self.proc.stdout and not self.proc.stdout.closed:
                self.proc.stdout.close()
            if self.proc.stderr and not self.proc.stderr.closed:
                self.proc.stderr.close()


class RealFirmwareUsbIntegrationTests(unittest.IsolatedAsyncioTestCase):
    HARNESS = ROOT / "build/tests/usb_session_harness"

    async def start_bench(self, mode="B"):
        port = HarnessPort(self.HARNESS)
        link = usb.UsbLink(port, mode)
        self.addAsyncCleanup(link.disconnect)
        car = bench.UsbBenchCar(link)
        await car.start()
        self.assertFalse(port.armed)
        self.assertTrue(port.zero)
        return port, car

    async def test_immediate_and_repeated_bench_stop_without_motion(self):
        port, car = await self.start_bench("B")
        commands = asyncio.Queue()
        running = asyncio.create_task(bench.interactive(car, 1000, 30, commands.get))
        self.addCleanup(running.cancel)
        await asyncio.sleep(0)
        for _ in range(3):
            commands.put_nowait(("stop\n", time.monotonic()))
            await asyncio.sleep(0.05)
        commands.put_nowait(("q\n", time.monotonic()))
        await asyncio.wait_for(running, 2)
        self.assertFalse(port.armed)
        self.assertTrue(port.zero)

    async def test_repeated_pulses_and_mid_pulse_cancellation(self):
        port, car = await self.start_bench("B")
        for i in range(10):
            mask = (i % 15) + 1
            await car.pulse(mask, 120, 35)
            await car.confirm_stop()
            self.assertFalse(port.armed)
            self.assertTrue(port.zero)

        # Mid-pulse cancellation followed by another pulse
        commands = asyncio.Queue()
        running = asyncio.create_task(bench.interactive(car, 1000, 35, commands.get))
        self.addCleanup(running.cancel)
        await asyncio.sleep(0)
        commands.put_nowait(("m12 800\n", time.monotonic()))
        await asyncio.sleep(0.1)
        commands.put_nowait(("stop\n", time.monotonic()))
        await asyncio.sleep(0.1)
        commands.put_nowait(("m34 120\n", time.monotonic()))
        await asyncio.sleep(0.25)
        commands.put_nowait(("q\n", time.monotonic()))
        await asyncio.wait_for(running, 2)
        self.assertFalse(port.armed)
        self.assertTrue(port.zero)

    async def test_transient_unplug_glitch_vs_sustained_unplug_and_reset(self):
        port, car = await self.start_bench("B")
        # Transient 20 ms glitch must not kill the session
        port.inject("PLUG 0")
        await asyncio.sleep(0.02)
        port.inject("PLUG 1")
        await asyncio.sleep(0.02)
        await car.confirm_stop()
        self.assertTrue(any("unplug-glitch" in entry for entry in port.logs))

        # Board reset invalidates session and surfaces non-empty TimeoutError detail
        port.inject("RESET 9")
        with self.assertRaises(ble.ProtocolError) as ctx:
            await car.confirm_stop()
        self.assertNotIn("()", str(ctx.exception))
        self.assertIn("TimeoutError", str(ctx.exception))
        self.assertIn("type=9", str(ctx.exception))

        # Recovery with fresh start()
        await car.start()
        await car.confirm_stop()

    async def test_production_usb_car_modes_x_y_z(self):
        for mode in ("X", "Y", "Z"):
            with self.subTest(mode=mode):
                port = HarnessPort(self.HARNESS)
                link = usb.UsbLink(port, mode)
                car = usb.UsbCar(link)
                try:
                    await car.start()
                    await car.arm()
                    self.assertTrue(port.armed)
                    await car.drive(40, -40)
                    await car.stop()
                    self.assertFalse(port.armed)
                    self.assertTrue(port.zero)
                finally:
                    await link.disconnect()


if __name__ == "__main__":
    if len(sys.argv) > 1:
        RealFirmwareUsbIntegrationTests.HARNESS = pathlib.Path(sys.argv.pop(1))
    unittest.main(verbosity=2)
