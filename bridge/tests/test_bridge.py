"""Bridge tests over real loopback TCP with a simulated BLE device (no Bluetooth, no vehicle).

Covers P03 (framing/second client/EOF), P04 (ARM/DRIVE/STOP/PING identity, sequence), P05 (delay,
dropped/wrong/duplicate ACK, link loss), P06 (STOP priority, no stale motion), P09 (no replay on reconnect).
"""
import asyncio
import os
import sys
import time
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import ble_bench as bench  # noqa: E402
import ble_car as ble  # noqa: E402
import vctl_ble_bridge as vb  # noqa: E402


class Harness:
    def __init__(self, ack_delay=0.0, idle_stop_s=0.45, fault=None):
        self.ack_delay, self.idle_stop_s, self.fault = ack_delay, idle_stop_s, fault
        self.clients = []   # one SimBleClient per accepted TCP session

    async def factory(self):
        client = vb.SimBleClient(self.ack_delay)
        client.fault = self.fault if not self.clients else None   # faults apply to the first session only
        self.clients.append(client)
        return client

    async def start(self):
        self.bridge = vb.Bridge(self.factory, mock=True, idle_stop_s=self.idle_stop_s)
        self.server = await self.bridge.serve("127.0.0.1", 0)
        self.port = self.server.sockets[0].getsockname()[1]

    async def stop(self):
        self.server.close()
        try:   # Python >= 3.12 waits for open connections; never hang a test on a leftover one
            await asyncio.wait_for(self.server.wait_closed(), 2.0)
        except asyncio.TimeoutError:
            pass

    async def connect(self):
        return Client(*await asyncio.open_connection("127.0.0.1", self.port))


class Client:
    def __init__(self, reader, writer):
        self.reader, self.writer = reader, writer
        self.next_id = 1

    def send_raw(self, data):
        self.writer.write(data)

    def request(self, op, left=0, right=0, rid=None):
        rid = rid if rid is not None else self.next_id
        self.next_id = rid + 1
        self.writer.write(vb.encode_request(op, rid, left, right))
        return rid

    async def recv(self, timeout=1.5):
        raw = await asyncio.wait_for(self.reader.readexactly(vb.REP.size), timeout)
        return vb.decode_reply(raw)

    async def recv_reply(self, timeout=1.5):
        while True:       # skip unsolicited STATUS frames
            reply = await self.recv(timeout)
            if reply["op"] != vb.OP_STATUS:
                return reply

    async def eof(self, timeout=1.5):
        data = await asyncio.wait_for(self.reader.read(1), timeout)
        return data == b""

    async def close(self):
        self.writer.close()
        try:
            await self.writer.wait_closed()
        except Exception:
            pass


class Base(unittest.IsolatedAsyncioTestCase):
    async def start(self, **kwargs):
        self.h = Harness(**kwargs)
        await self.h.start()
        self.addAsyncCleanup(self.h.stop)

    async def session(self):
        client = await self.h.connect()
        self.addAsyncCleanup(client.close)
        status = await client.recv()
        return client, status

    async def wait_for(self, predicate, timeout=1.5):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if predicate():
                return True
            await asyncio.sleep(0.01)
        return predicate()


class CodecTests(unittest.TestCase):
    def test_sizes_and_golden_bytes(self):
        self.assertEqual(vb.REQ.size, 10)
        self.assertEqual(vb.REP.size, 13)
        self.assertEqual(vb.encode_request(ble.DRIVE, 7, 178, -178).hex(), "b50207000000b2004eff")
        reply = vb.encode_reply(ble.DRIVE, 7, True, 0, True, True, True, 94.4)
        self.assertEqual(reply.hex(), "b602070000000100010101" + "5e00")
        self.assertEqual(vb.decode_reply(reply), {"op": 2, "id": 7, "ok": True, "err": 0, "armed": True,
                                                  "ready": True, "mock": True, "rtt_ms": 94})

    def test_wildcard_listen_refused(self):
        for host in ("0.0.0.0", "::", "localhost", "8.8.8.8", "224.0.0.1", "169.254.1.2"):
            with self.assertRaises(ValueError):
                vb.validate_listen_host(host)
        self.assertEqual(vb.validate_listen_host("127.0.0.1"), "127.0.0.1")


class StartupAndBenchTests(Base):
    async def test_total_startup_budget_covers_factory_and_subscription(self):
        class SlowSubscribe(vb.SimBleClient):
            async def start_notify(self, uuid, callback):
                await asyncio.sleep(0.15)
                await super().start_notify(uuid, callback)

        device = SlowSubscribe(0)

        async def factory():
            await asyncio.sleep(0.15)
            return device

        bridge = vb.Bridge(factory, mock=True, startup_timeout=0.25)
        server = await bridge.serve("127.0.0.1", 0)
        self.addCleanup(server.close)
        reader, writer = await asyncio.open_connection("127.0.0.1", server.sockets[0].getsockname()[1])
        client = Client(reader, writer)
        self.addAsyncCleanup(client.close)
        status = await client.recv()
        self.assertEqual(status["err"], vb.E_START)
        self.assertFalse(status["ready"])
        self.assertTrue(await client.eof())
        self.assertTrue(all(write[1] == ble.STOP for write in device.writes))
        self.assertFalse(device.is_connected)

    async def test_ble_bench_runs_isolated_pulse_and_confirms_final_stop(self):
        device = vb.SimBleClient(0.01)

        async def factory():
            return device

        await bench.run_bench(factory, 255, 0, 0.5)
        ops = [record[1] for record in device.writes]
        self.assertEqual(ops[:3], [ble.STOP, ble.PING, ble.ARM])
        self.assertEqual(ops[-1], ble.STOP)
        self.assertTrue(ops[3:-1] and all(op == ble.DRIVE for op in ops[3:-1]), ops)
        self.assertTrue(all(record[3:] == (255, 0) for record in device.writes[3:-1]))
        self.assertLessEqual(device.writes[-2][0] - device.writes[2][0], 0.5)
        self.assertFalse(device.armed or device.is_connected)

    async def test_ble_bench_attempts_stop_on_uncertain_drive(self):
        class LostDriveAck(vb.SimBleClient):
            async def write_gatt_char(self, uuid, data, response):
                if data[0] == ble.DRIVE:
                    self.fault = "silent"
                await super().write_gatt_char(uuid, data, response)

        device = LostDriveAck(0)

        async def factory():
            return device

        with self.assertRaises(ble.ProtocolError):
            await bench.run_bench(factory, 255, 255, 0.5)
        self.assertEqual([write[1] for write in device.writes], [ble.STOP, ble.PING, ble.ARM, ble.DRIVE, ble.STOP])
        self.assertFalse(device.is_connected)


class SessionTests(Base):
    async def test_startup_is_disarmed_after_confirmed_stop_and_labelled_mock(self):
        await self.start()
        _client, status = await self.session()
        self.assertEqual(status["op"], vb.OP_STATUS)
        self.assertTrue(status["ready"])
        self.assertFalse(status["armed"])
        self.assertTrue(status["mock"])
        self.assertEqual([w[1] for w in self.h.clients[0].writes], [ble.STOP])

    async def test_normal_sequence_identity_and_exact_duties(self):
        await self.start(ack_delay=0.09)
        client, _ = await self.session()
        results = []
        for op, left, right in [(ble.ARM, 0, 0), (ble.DRIVE, 178, 178), (ble.DRIVE, -178, 178),
                                (ble.DRIVE, 0, 0), (ble.PING, 0, 0), (ble.STOP, 0, 0)]:
            rid = client.request(op, left, right)
            reply = await client.recv_reply()
            self.assertEqual((reply["id"], reply["op"], reply["ok"], reply["err"]), (rid, op, True, 0))
            self.assertGreaterEqual(reply["rtt_ms"], 85)
            results.append(reply["armed"])
        self.assertEqual(results, [True, True, True, True, True, False])
        writes = self.h.clients[0].writes
        self.assertEqual([(w[1], w[3], w[4]) for w in writes],
                         [(ble.STOP, 0, 0), (ble.ARM, 0, 0), (ble.DRIVE, 178, 178), (ble.DRIVE, -178, 178),
                          (ble.DRIVE, 0, 0), (ble.PING, 0, 0), (ble.STOP, 0, 0)])
        self.assertEqual([w[2] for w in writes], list(range(1, 8)))   # BLE sequence, independent of ids

    async def test_drive_while_disarmed_is_refused_without_ble_write(self):
        await self.start()
        client, _ = await self.session()
        client.request(ble.DRIVE, 100, 100)
        reply = await client.recv_reply()
        self.assertEqual((reply["ok"], reply["err"]), (False, vb.E_NOT_READY))
        self.assertEqual(len(self.h.clients[0].writes), 1)   # only the startup STOP
        client.request(ble.PING)
        self.assertTrue((await client.recv_reply())["ok"])    # session still usable

    async def test_split_frames_are_reassembled(self):
        await self.start()
        client, _ = await self.session()
        frame = vb.encode_request(ble.PING, 1)
        for byte in frame:
            client.send_raw(bytes([byte]))
            await client.writer.drain()
            await asyncio.sleep(0.005)
        reply = await client.recv_reply()
        self.assertEqual((reply["id"], reply["ok"]), (1, True))

    async def test_coalesced_frames_get_exactly_one_reply_each(self):
        await self.start(ack_delay=0.02)
        client, _ = await self.session()
        client.send_raw(b"".join(vb.encode_request(ble.PING, rid) for rid in (1, 2, 3)))
        replies = [await client.recv_reply() for _ in range(3)]
        self.assertEqual(sorted(r["id"] for r in replies), [1, 2, 3])
        self.assertTrue(next(r for r in replies if r["id"] == 3)["ok"])
        for reply in replies:
            self.assertTrue(reply["ok"] or reply["err"] == vb.E_SUPERSEDED)

    async def test_malformed_input_closes_session_and_attempts_stop(self):
        for bad in (b"\x00" * 10,                                   # bad magic
                    vb.REQ.pack(vb.REQ_MAGIC, 9, 1, 0, 0),           # unknown op
                    vb.encode_request(ble.PING, 5)):                 # valid first, then a repeated id
            with self.subTest(bad=bad):
                await self.start()
                client, _ = await self.session()
                client.send_raw(bad)
                if bad[1] == ble.PING:
                    self.assertTrue((await client.recv_reply())["ok"])
                    client.send_raw(bad)                             # same id again: not increasing
                self.assertTrue(await client.eof())
                self.assertTrue(await self.wait_for(lambda: self.h.clients[0].writes[-1][1] == ble.STOP
                                                    and len(self.h.clients[0].writes) >= 2))
                await self.h.stop()

    async def test_range_errors_keep_session_without_ble_write(self):
        await self.start()
        client, _ = await self.session()
        for op, left, right in [(ble.DRIVE, 256, 0), (ble.DRIVE, 0, -256), (ble.PING, 1, 0), (ble.STOP, 0, 1)]:
            client.request(op, left, right)
            reply = await client.recv_reply()
            self.assertEqual((reply["ok"], reply["err"]), (False, vb.E_RANGE))
        self.assertEqual(len(self.h.clients[0].writes), 1)
        client.request(ble.PING)
        self.assertTrue((await client.recv_reply())["ok"])

    async def test_eof_while_armed_sends_stop(self):
        await self.start()
        client, _ = await self.session()
        client.request(ble.ARM)
        await client.recv_reply()
        client.request(ble.DRIVE, 100, 100)
        await client.recv_reply()
        await client.close()
        self.assertTrue(await self.wait_for(lambda: self.h.clients[0].writes[-1][1] == ble.STOP
                                            and len(self.h.clients[0].writes) >= 4))
        self.assertFalse(self.h.clients[0].armed)

    async def test_second_client_rejected_then_new_session_after_first_ends(self):
        await self.start()
        first, _ = await self.session()
        second = await self.h.connect()
        self.addAsyncCleanup(second.close)
        self.assertTrue(await second.eof())
        first.request(ble.PING)
        self.assertTrue((await first.recv_reply())["ok"])
        await first.close()
        self.assertTrue(await self.wait_for(lambda: not self.h.bridge.active))
        third, status = await self.session()
        self.assertTrue(status["ready"])
        self.assertEqual(len(self.h.clients), 2)


class DeviceTimingTests(Base):
    async def test_ack_delays_within_budget(self):
        for delay in (0.07, 0.09, 0.14, 0.16):
            with self.subTest(delay=delay):
                await self.start(ack_delay=delay)
                client, _ = await self.session()
                client.request(ble.ARM)
                reply = await client.recv_reply()
                self.assertTrue(reply["ok"])
                self.assertGreaterEqual(reply["rtt_ms"], delay * 1000 - 5)
                self.assertLess(reply["rtt_ms"], delay * 1000 + 120)
                await client.close()
                await self.h.stop()

    async def test_faults_fail_session_with_stop_and_no_retry(self):
        for fault in ("silent", "wrong_seq", "rejected", "duplicate", "disconnect"):
            with self.subTest(fault=fault):
                await self.start(fault=None)
                # startup must succeed; inject after the startup STOP is confirmed
                client, _ = await self.session()
                sim = self.h.clients[0]
                sim.fault = fault
                client.request(ble.ARM)
                replies = [await client.recv(2.0)]
                if replies[0]["ok"]:       # duplicate ACK may fail only the next exchange
                    client.request(ble.PING)
                    replies.append(await client.recv(2.0))
                failed = next(r for r in replies if r["op"] != vb.OP_STATUS and not r["ok"])
                self.assertEqual(failed["err"], vb.E_DEVICE)
                self.assertFalse(failed["armed"])
                status = await client.recv(2.0)
                self.assertEqual((status["op"], status["ready"], status["err"]),
                                 (vb.OP_STATUS, False, vb.E_DEVICE))
                self.assertTrue(await client.eof(2.0))
                arms = [w for w in sim.writes if w[1] == ble.ARM]
                self.assertEqual(len(arms), 1)          # never retried
                await self.h.stop()

    async def test_ack_slower_than_budget_is_a_device_fault(self):
        await self.start(ack_delay=0.5)
        client = await self.h.connect()
        self.addAsyncCleanup(client.close)
        # startup STOP itself exceeds the 350 ms ACK timeout: session must not become ready
        status = await client.recv(3.0)
        self.assertEqual((status["op"], status["ready"], status["err"]), (vb.OP_STATUS, False, vb.E_START))
        self.assertTrue(await client.eof(3.0))


class PriorityTests(Base):
    async def test_stop_supersedes_unsent_motion_and_no_stale_drive_reaches_device(self):
        await self.start(ack_delay=0.15)
        client, _ = await self.session()
        client.request(ble.ARM)
        self.assertTrue((await client.recv_reply())["ok"])
        d_inflight = client.request(ble.DRIVE, 50, 50)
        await asyncio.sleep(0.03)                     # d_inflight is on the device now
        d_old = client.request(ble.DRIVE, 60, 60)
        d_latest = client.request(ble.DRIVE, 70, 70)
        stop = client.request(ble.STOP)
        replies = {r["id"]: r for r in [await client.recv_reply() for _ in range(4)]}
        self.assertTrue(replies[d_inflight]["ok"])
        self.assertEqual(replies[d_old]["err"], vb.E_SUPERSEDED)
        self.assertEqual(replies[d_latest]["err"], vb.E_SUPERSEDED)
        self.assertTrue(replies[stop]["ok"])
        self.assertFalse(replies[stop]["armed"])
        driven = [(w[3], w[4]) for w in self.h.clients[0].writes if w[1] == ble.DRIVE]
        self.assertEqual(driven, [(50, 50)])
        self.assertEqual(self.h.clients[0].writes[-1][1], ble.STOP)

    async def test_latest_only_under_fast_stream(self):
        await self.start(ack_delay=0.09)
        client, _ = await self.session()
        client.request(ble.ARM)
        await client.recv_reply()
        last = None
        for _ in range(40):                           # 20 Hz stream against ~11 Hz device
            last = client.request(ble.DRIVE, 70, 70)
            await asyncio.sleep(0.05)
        seen = []
        while len(seen) < 40:
            seen.append(await client.recv_reply())
        self.assertEqual(sorted(r["id"] for r in seen), list(range(2, 42)))   # exactly one reply each
        self.assertTrue(next(r for r in seen if r["id"] == last)["ok"])
        sent = len([w for w in self.h.clients[0].writes if w[1] == ble.DRIVE])
        self.assertLess(sent, 40)                    # superseded work was never sent
        self.assertEqual(sent, sum(1 for r in seen if r["ok"]))


class WatchdogAndReconnectTests(Base):
    async def test_idle_watchdog_disarms_and_does_not_replay(self):
        await self.start(idle_stop_s=0.2)
        client, _ = await self.session()
        client.request(ble.ARM)
        await client.recv_reply()
        client.request(ble.DRIVE, 100, 100)
        await client.recv_reply()
        status = await client.recv(1.5)
        self.assertEqual((status["op"], status["err"], status["armed"]), (vb.OP_STATUS, vb.E_WATCHDOG, False))
        drives_before = len([w for w in self.h.clients[0].writes if w[1] == ble.DRIVE])
        await asyncio.sleep(0.4)
        self.assertEqual(len([w for w in self.h.clients[0].writes if w[1] == ble.DRIVE]), drives_before)
        client.request(ble.DRIVE, 100, 100)
        self.assertEqual((await client.recv_reply())["err"], vb.E_NOT_READY)

    async def test_reconnect_starts_disarmed_and_replays_nothing(self):
        await self.start()
        first, _ = await self.session()
        first.request(ble.ARM)
        await first.recv_reply()
        first.request(ble.DRIVE, 100, 100)
        await first.recv_reply()
        await first.close()
        self.assertTrue(await self.wait_for(lambda: not self.h.bridge.active))
        _second, status = await self.session()
        self.assertEqual((status["ready"], status["armed"]), (True, False))
        self.assertEqual([w[1] for w in self.h.clients[1].writes], [ble.STOP])


if __name__ == "__main__":
    unittest.main()
