"""Tests for BLE calibration management path in ble_car.py and vctl_ble_bridge.py."""

import asyncio
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import ble_car as ble  # noqa: E402
import motor_calibration as mc  # noqa: E402
import vctl_ble_bridge as vb  # noqa: E402


class CalibrationBridgeHarness:
    def __init__(self, cal_file, ack_delay=0.02, cal_fault=None, token="test-secret-token"):
        self.cal_file = Path(cal_file)
        self.ack_delay = ack_delay
        self.cal_fault = cal_fault
        self.clients = []
        self.manager = vb.CalibrationManager(calibration_file=self.cal_file, token=token)

    async def factory(self):
        client = vb.SimBleClient(self.ack_delay)
        if not self.clients:
            client.cal_fault = self.cal_fault
        self.clients.append(client)
        return client

    async def start(self):
        self.bridge = vb.Bridge(
            self.factory, mock=True, idle_stop_s=0.45, calibration_manager=self.manager
        )
        self.server = await self.bridge.serve("127.0.0.1", 0)
        self.port = self.server.sockets[0].getsockname()[1]
        self.cal_server = await self.manager.serve(0)
        self.cal_port = self.cal_server.sockets[0].getsockname()[1]

    async def stop(self):
        self.cal_server.close()
        self.server.close()
        try:
            await asyncio.wait_for(self.server.wait_closed(), 2.0)
        except asyncio.TimeoutError:
            pass


class CalibrationClient:
    def __init__(self, reader, writer):
        self.reader = reader
        self.writer = writer

    async def send(self, obj):
        self.writer.write((json.dumps(obj) + "\n").encode("utf-8"))
        await self.writer.drain()

    async def recv_state(self, predicate=None, timeout=2.0):
        end = asyncio.get_running_loop().time() + timeout
        while True:
            left = max(0.05, end - asyncio.get_running_loop().time())
            raw = await asyncio.wait_for(self.reader.readline(), left)
            if not raw:
                raise EOFError("cal manager closed")
            msg = json.loads(raw.decode("utf-8"))
            if predicate is None or predicate(msg):
                return msg

    async def close(self):
        self.writer.close()
        try:
            await self.writer.wait_closed()
        except Exception:
            pass


class CalibrationBridgeTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.cal_path = Path(self.tmp.name) / "motor_calibration.h"
        mc.save_calibration_atomic(
            self.cal_path, mc.MotorCalibrationProfile(gains=(98, 95, 92, 90), revision=3)
        )

    async def asyncTearDown(self):
        self.tmp.cleanup()

    async def _close_writer(self, writer):
        writer.close()
        try:
            await writer.wait_closed()
        except Exception:
            pass

    async def test_startup_applies_saved_profile_and_live_update_persists(self):
        h = CalibrationBridgeHarness(self.cal_path, token="tok123")
        await h.start()
        self.addAsyncCleanup(h.stop)

        r, w = await asyncio.open_connection("127.0.0.1", h.port)
        self.addAsyncCleanup(self._close_writer, w)
        status = vb.decode_reply(await asyncio.wait_for(r.readexactly(vb.REP.size), 2.0))
        self.assertTrue(status["ready"])
        self.assertFalse(status["armed"])
        # Startup automatically applied saved profile before ready.
        self.assertEqual(h.clients[0].cal_gains, (98, 95, 92, 90))
        self.assertEqual(h.clients[0].cal_revision, 3)

        cr, cw = await asyncio.open_connection("127.0.0.1", h.cal_port)
        cal = CalibrationClient(cr, cw)
        self.addAsyncCleanup(cal.close)
        await cal.send({"type": "auth", "token": "tok123"})
        st0 = await cal.recv_state()
        self.assertEqual(st0["gains"], [98, 95, 92, 90])
        self.assertEqual(st0["ble"], "CONNECTED")
        self.assertTrue(st0["device_confirmed"])

        # Valid live update persists atomically.
        await cal.send({"type": "set", "req_id": 1, "gains": [98, 94, 92, 90]})
        st1 = await cal.recv_state(lambda m: m.get("req_id") == 1 and m.get("apply_state") == "APPLIED")
        self.assertEqual(st1["gains"], [98, 94, 92, 90])
        self.assertEqual(st1["save_state"], "LOCAL_SAVED")
        loaded = mc.load_calibration(self.cal_path)
        self.assertEqual(loaded.gains, (98, 94, 92, 90))
        self.assertEqual(loaded.revision, 4)

        # Out-of-range update rejected; retains confirmed profile.
        await cal.send({"type": "set", "req_id": 2, "gains": [49, 94, 92, 90]})
        st2 = await cal.recv_state(lambda m: m.get("req_id") == 2 and m.get("apply_state") == "REJECTED")
        self.assertEqual(st2["gains"], [98, 94, 92, 90])
        self.assertEqual(mc.load_calibration(self.cal_path).gains, (98, 94, 92, 90))

    async def test_stop_priority_and_live_cal_during_drive_stream(self):
        h = CalibrationBridgeHarness(self.cal_path, ack_delay=0.05, token="")
        await h.start()
        self.addAsyncCleanup(h.stop)

        r, w = await asyncio.open_connection("127.0.0.1", h.port)
        self.addAsyncCleanup(self._close_writer, w)
        await r.readexactly(vb.REP.size)  # STATUS

        cr, cw = await asyncio.open_connection("127.0.0.1", h.cal_port)
        cal = CalibrationClient(cr, cw)
        self.addAsyncCleanup(cal.close)
        await cal.recv_state()

        # ARM + DRIVE + concurrent calibration + STOP
        w.write(vb.encode_request(ble.ARM, 1))
        await w.drain()
        self.assertTrue(vb.decode_reply(await r.readexactly(vb.REP.size))["ok"])

        w.write(vb.encode_request(ble.DRIVE, 2, 100, 100))
        await w.drain()
        await asyncio.sleep(0.01)
        await cal.send({"type": "set", "req_id": 10, "gains": [90, 95, 92, 90]})
        w.write(vb.encode_request(ble.DRIVE, 3, 120, 120))
        w.write(vb.encode_request(ble.STOP, 4))
        await w.drain()

        replies = [vb.decode_reply(await r.readexactly(vb.REP.size)) for _ in range(3)]
        by_id = {rep["id"]: rep for rep in replies}
        self.assertTrue(by_id[4]["ok"])
        self.assertFalse(by_id[4]["armed"])
        self.assertEqual(by_id[3]["err"], vb.E_SUPERSEDED)
        # Calibration did not refresh motion or leave the device armed.
        self.assertFalse(h.clients[0].armed)
        self.assertEqual(h.clients[0].writes[-1][1], ble.STOP)

    async def test_device_faults_on_cal_timeout_corrupt_mismatch_disconnect(self):
        for fault in ("silent", "corrupt", "wrong_seq", "mismatch", "disconnect"):
            with self.subTest(fault=fault):
                cal_path = Path(self.tmp.name) / f"cal_{fault}.h"
                mc.save_calibration_atomic(
                    cal_path, mc.MotorCalibrationProfile(gains=(95, 95, 95, 95), revision=2)
                )
                h = CalibrationBridgeHarness(cal_path, ack_delay=0.02, cal_fault=None, token="")
                await h.start()
                r, w = await asyncio.open_connection("127.0.0.1", h.port)
                status = vb.decode_reply(await asyncio.wait_for(r.readexactly(vb.REP.size), 2.0))
                self.assertTrue(status["ready"])

                h.clients[0].cal_fault = fault
                cr, cw = await asyncio.open_connection("127.0.0.1", h.cal_port)
                cal = CalibrationClient(cr, cw)
                await cal.recv_state()
                await cal.send({"type": "set", "req_id": 1, "gains": [88, 95, 95, 95]})
                st = await cal.recv_state(
                    lambda m: m.get("apply_state") == "UNVERIFIED", timeout=2.0
                )
                self.assertFalse(st["device_confirmed"])
                # Faulted update MUST NOT be persisted locally.
                self.assertEqual(mc.load_calibration(cal_path).gains, (95, 95, 95, 95))
                await cal.close()
                await self._close_writer(w)
                await h.stop()

    async def test_rejected_cal_does_not_persist_or_kill_session(self):
        h = CalibrationBridgeHarness(self.cal_path, ack_delay=0.02, cal_fault=None, token="")
        await h.start()
        self.addAsyncCleanup(h.stop)
        r, w = await asyncio.open_connection("127.0.0.1", h.port)
        self.addAsyncCleanup(self._close_writer, w)
        await r.readexactly(vb.REP.size)

        h.clients[0].cal_fault = "rejected"
        cr, cw = await asyncio.open_connection("127.0.0.1", h.cal_port)
        cal = CalibrationClient(cr, cw)
        self.addAsyncCleanup(cal.close)
        await cal.recv_state()
        await cal.send({"type": "set", "req_id": 1, "gains": [80, 95, 92, 90]})
        st = await cal.recv_state(lambda m: m.get("apply_state") == "REJECTED")
        self.assertEqual(st["gains"], [98, 95, 92, 90])
        self.assertEqual(mc.load_calibration(self.cal_path).gains, (98, 95, 92, 90))
        # Motion session still alive.
        w.write(vb.encode_request(ble.PING, 1))
        await w.drain()
        self.assertTrue(vb.decode_reply(await r.readexactly(vb.REP.size))["ok"])

    async def test_rapid_sets_allocate_monotonic_revisions_and_shutdown_sync(self):
        shutdown_called = asyncio.Event()
        h = CalibrationBridgeHarness(self.cal_path, ack_delay=0.02, token="")
        h.manager.on_shutdown = shutdown_called.set
        await h.start()
        self.addAsyncCleanup(h.stop)

        r, w = await asyncio.open_connection("127.0.0.1", h.port)
        self.addAsyncCleanup(self._close_writer, w)
        await r.readexactly(vb.REP.size)

        cr, cw = await asyncio.open_connection("127.0.0.1", h.cal_port)
        cal = CalibrationClient(cr, cw)
        self.addAsyncCleanup(cal.close)
        await cal.recv_state()

        await cal.send({"type": "set", "req_id": 1, "gains": [97, 95, 92, 90]})
        await cal.send({"type": "set", "req_id": 2, "gains": [96, 95, 92, 90]})
        st = await cal.recv_state(
            lambda m: m.get("req_id") == 2 and m.get("apply_state") == "APPLIED"
        )
        self.assertEqual(st["gains"], [96, 95, 92, 90])
        self.assertGreaterEqual(st["revision"], 5)

        await self._close_writer(w)
        await cal.send({"type": "shutdown_sync"})
        await asyncio.wait_for(shutdown_called.wait(), 2.0)


if __name__ == "__main__":
    unittest.main()
