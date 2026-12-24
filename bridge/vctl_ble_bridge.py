"""VCTL physical-vehicle bridge: private TCP link (VM) -> USB or BLE car (Windows host).

This process is NOT a VCTL peer. It does no authentication, sequencing or epoch logic;
the Linux Vehicle Agent (PhysicalBackend) owns all of that. The bridge only:
  * accepts exactly one TCP client at a time on a private interface,
  * turns each forwarded request into one device exchange (one in flight, no pipelining),
  * returns exactly one reply per request (success, rejection or "superseded"),
  * attempts STOP and closes everything on any uncertainty. It never retries or replays motion.

Wire format (little endian, fixed size; see bridge/README.md):
  request 10 bytes  <BBIhh : magic 0xB5, op, id(u32), left(i16), right(i16)
  reply   13 bytes  <BBIBBBBBH : magic 0xB6, op, id, ok, err, armed, ready, mock, rtt_ms
  op: 1 ARM, 2 DRIVE, 3 STOP, 4 PING (same numbers as BLE V1); reply op 0x10 = unsolicited STATUS (id 0).
"""
import argparse
import asyncio
import ipaddress
import logging
import struct
import sys
import time

import ble_car as ble

LOG = logging.getLogger("vctl-bridge")

REQ_MAGIC = 0xB5
REP_MAGIC = 0xB6
REQ = struct.Struct("<BBIhh")
REP = struct.Struct("<BBIBBBBBH")
OP_STATUS = 0x10
REQUEST_OPS = (ble.ARM, ble.DRIVE, ble.STOP, ble.PING)
MAX_DUTY = 255

E_OK, E_MALFORMED, E_RANGE, E_NOT_READY, E_DEVICE, E_SUPERSEDED, E_ORDER, E_SESSION, E_WATCHDOG, E_START = range(10)
ERROR_NAMES = {E_OK: "ok", E_MALFORMED: "malformed", E_RANGE: "range", E_NOT_READY: "not-ready",
               E_DEVICE: "device", E_SUPERSEDED: "superseded", E_ORDER: "id-order",
               E_SESSION: "session-closed", E_WATCHDOG: "idle-watchdog", E_START: "start-failed"}

SEND_TIMEOUT = 1.0          # a stalled client must not hold the bridge
START_TIMEOUT = 30.0        # one budget: scan, connect/GATT, subscribe and startup STOP
FENCE_TIMEOUT = 2.0         # bound on the best-effort STOP at teardown


def encode_request(op, request_id, left=0, right=0):
    return REQ.pack(REQ_MAGIC, op, request_id, left, right)


def decode_request(raw):
    return REQ.unpack(raw)


def encode_reply(op, request_id, ok, err, armed, ready, mock, rtt_ms=0):
    rtt = max(0, min(65535, int(round(rtt_ms))))
    return REP.pack(REP_MAGIC, op, request_id, 1 if ok else 0, err, 1 if armed else 0,
                    1 if ready else 0, 1 if mock else 0, rtt)


def decode_reply(raw):
    magic, op, rid, ok, err, armed, ready, mock, rtt = REP.unpack(raw)
    if magic != REP_MAGIC:
        raise ValueError("bad reply magic")
    return {"op": op, "id": rid, "ok": bool(ok), "err": err, "armed": bool(armed),
            "ready": bool(ready), "mock": bool(mock), "rtt_ms": rtt}


def validate_listen_host(host):
    """Refuse wildcard binds: the bridge is an unauthenticated motor endpoint."""
    try:
        address = ipaddress.ip_address(host)
    except ValueError:
        raise ValueError("listen host must be a literal IP address of a private interface")
    private_networks = tuple(map(ipaddress.ip_network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")))
    if address.version != 4 or not (address.is_loopback or any(address in net for net in private_networks)):
        raise ValueError("listen host must be a loopback or RFC 1918 VM-facing IPv4 address")
    return host


class _Fatal(Exception):
    """Ends the session; teardown always attempts STOP."""


class _Request:
    __slots__ = ("op", "id", "left", "right")

    def __init__(self, op, request_id, left, right):
        self.op, self.id, self.left, self.right = op, request_id, left, right


class Session:
    """One TCP client, one device session. Created fresh per connection; never reused."""

    def __init__(self, reader, writer, client_factory, mock, idle_stop_s, startup_timeout,
                 car_type, transport):
        self.reader, self.writer = reader, writer
        self.client_factory, self.mock, self.idle_stop_s = client_factory, mock, idle_stop_s
        self.client = None
        self.car = None
        self.ready = False
        self.startup_timeout = startup_timeout
        self.car_type, self.transport = car_type, transport
        self.startup_phase = "scan/connect/GATT discovery" if transport == "BLE" else "COM open"
        self.last_id = 0
        self.pending = None        # latest unsent ARM/DRIVE/PING (one slot)
        self.stop_req = None       # latest unsent STOP (priority slot)
        self.wake = asyncio.Event()
        self.last_motion = None
        self.dead = False

    # ---- output -------------------------------------------------------------------
    async def _send(self, frame):
        if self.dead:
            raise _Fatal("client link closed")
        try:
            self.writer.write(frame)
            await asyncio.wait_for(self.writer.drain(), SEND_TIMEOUT)
        except Exception as exc:  # reset, broken pipe, stalled client
            self.dead = True
            raise _Fatal(f"send failed: {exc!r}")

    def _armed(self):
        return bool(self.car and self.car.armed)

    async def _status(self, err):
        await self._send(encode_reply(OP_STATUS, 0, err == E_OK, err, self._armed(), self.ready, self.mock))

    async def _reply(self, req, ok, err, rtt_ms=0):
        await self._send(encode_reply(req.op, req.id, ok, err, self._armed(), self.ready, self.mock, rtt_ms))

    # ---- lifecycle ----------------------------------------------------------------
    async def _start(self):
        self.client = await self.client_factory()
        self.car = self.car_type(self.client)
        self.car.on_link_lost = self.wake.set
        self.startup_phase = "ACK subscription" if self.transport == "BLE" else "USB challenge/motor mode"
        LOG.info("%s connected; starting %s", self.transport, self.startup_phase)
        await self.car.start(on_startup_stop=self._start_stop)

    def _start_stop(self):
        self.startup_phase = "startup STOP ACK"
        LOG.info("%s sending startup STOP (%.0f ms ACK budget)", self.transport, ble.ACK_TIMEOUT * 1000)

    async def run(self):
        started = time.monotonic()
        tasks = set()
        try:
            try:
                LOG.info("%s startup beginning (%.0f ms total)", self.transport, self.startup_timeout * 1000)
                async with asyncio.timeout(self.startup_timeout):
                    await self._start()
            except Exception as exc:
                elapsed = (time.monotonic() - started) * 1000
                LOG.error("%s startup failed phase=%s elapsed=%.0fms budget=%.0fms error=%r",
                          self.transport, self.startup_phase, elapsed, self.startup_timeout * 1000, exc)
                await self._status_quiet(E_START)
                return
            self.ready = True
            LOG.info("%s startup STOP confirmed elapsed=%.0fms", self.transport,
                     (time.monotonic() - started) * 1000)
            await self._status(E_OK)
            tasks = {asyncio.create_task(self._read_loop()), asyncio.create_task(self._work_loop())}
            done, _ = await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
            for task in done:
                if task.exception() and not isinstance(task.exception(), _Fatal):
                    LOG.error("session task failed: %r", task.exception())
        except _Fatal as exc:
            LOG.warning("session ended: %s", exc)
        finally:
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)
            await self._teardown()

    async def _status_quiet(self, err):
        try:
            await self._status(err)
        except _Fatal:
            pass

    async def _teardown(self):
        self.ready = False
        if self.car is not None:
            try:  # best-effort STOP; firmware lease/watchdog is the fallback if this is lost
                await asyncio.wait_for(self.car.emergency_stop(), FENCE_TIMEOUT)
                if not self.car.failed:   # the STOP was a normal acknowledged exchange (id 0 = bridge-initiated)
                    LOG.debug("exchange op=3 id=0 left=0 right=0 armed=%d rtt=0.0ms (teardown)", int(self.car.armed))
            except Exception as exc:
                LOG.warning("teardown STOP not confirmed: %r", exc)
        if self.client is not None and hasattr(self.client, "disconnect"):
            try:
                await asyncio.wait_for(self.client.disconnect(), FENCE_TIMEOUT)
            except Exception:
                pass
        self.dead = True
        try:
            self.writer.close()
        except Exception:
            pass

    # ---- input --------------------------------------------------------------------
    async def _read_loop(self):
        buffer = b""
        while True:
            data = await self.reader.read(256)
            if not data:
                LOG.info("client closed the connection")
                return
            buffer += data
            while len(buffer) >= REQ.size:
                frame, buffer = buffer[:REQ.size], buffer[REQ.size:]
                await self._admit(frame)

    async def _admit(self, frame):
        magic, op, rid, left, right = decode_request(frame)
        if magic != REQ_MAGIC or op not in REQUEST_OPS:
            raise _Fatal("malformed frame (magic/op)")      # cannot resynchronise a fixed-size stream
        if rid <= self.last_id:
            raise _Fatal("request id not strictly increasing")
        self.last_id = rid
        req = _Request(op, rid, left, right)
        if abs(left) > MAX_DUTY or abs(right) > MAX_DUTY or (op != ble.DRIVE and (left or right)):
            await self._reply(req, False, E_RANGE)
            return
        if not self.ready:
            await self._reply(req, False, E_NOT_READY)
            return
        if op == ble.STOP:
            # STOP has priority: it invalidates any unsent ARM/DRIVE/PING and older unsent STOP.
            if self.pending:
                old, self.pending = self.pending, None
                await self._reply(old, False, E_SUPERSEDED)
            if self.stop_req:
                old, self.stop_req = self.stop_req, None
                await self._reply(old, False, E_SUPERSEDED)
            self.stop_req = req
        else:
            if self.pending:
                old, self.pending = self.pending, None
                await self._reply(old, False, E_SUPERSEDED)
            self.pending = req
        self.wake.set()

    # ---- execution (one device exchange at a time) ----------------------------------
    def _next(self):
        if self.stop_req:
            req, self.stop_req = self.stop_req, None
            return req
        req, self.pending = self.pending, None
        return req

    async def _work_loop(self):
        while True:
            self.wake.clear()
            req = self._next()
            if req is not None:
                await self._execute(req)
                continue
            if self.car.link_error is not None:
                LOG.error("%s link fault: %r", self.transport, self.car.link_error)
                self.ready = False
                await self._status_quiet(E_DEVICE)
                raise _Fatal("device fault")
            timeout = None
            if self._armed() and self.last_motion is not None:
                timeout = max(0.0, self.last_motion + self.idle_stop_s - time.monotonic())
            try:
                await asyncio.wait_for(self.wake.wait(), timeout)
            except asyncio.TimeoutError:
                await self._idle_watchdog()

    async def _execute(self, req):
        try:
            if req.op == ble.ARM:
                if self.car.armed:
                    await self._reply(req, False, E_NOT_READY)   # no new device acceptance to report
                    return
                result = await self.car.arm()
            elif req.op == ble.DRIVE:
                if not self.car.armed:
                    await self._reply(req, False, E_NOT_READY)   # never drive a disarmed device
                    return
                result = await self.car.drive(req.left, req.right)
            elif req.op == ble.STOP:
                result = await self.car.stop()
            else:
                result = await self.car.ping()
        except Exception as exc:
            LOG.error("%s exchange failed op=%d id=%d left=%d right=%d ack_budget_ms=%.0f: %r",
                      self.transport, req.op, req.id, req.left, req.right, ble.ACK_TIMEOUT * 1000, exc)
            await self._device_fault(req)
            raise _Fatal("device fault")
        if req.op in (ble.ARM, ble.DRIVE):
            self.last_motion = time.monotonic()
        # Diagnostics only (DEBUG): one line per device-acknowledged exchange, no credentials involved.
        LOG.debug("exchange op=%d id=%d left=%d right=%d armed=%d rtt=%.1fms",
                  req.op, req.id, req.left, req.right, int(result.armed), result.rtt_ms)
        await self._reply(req, True, E_OK, result.rtt_ms)

    async def _device_fault(self, req):
        self.ready = False
        try:
            await self._reply(req, False, E_DEVICE)
            for slot in ("stop_req", "pending"):
                old = getattr(self, slot)
                setattr(self, slot, None)
                if old:
                    await self._reply(old, False, E_SESSION)
            await self._status(E_DEVICE)
        except _Fatal:
            pass

    async def _idle_watchdog(self):
        """No fresh ARM/DRIVE for idle_stop_s while armed: stop refreshing and disarm. No replay."""
        if not self._armed():
            return
        LOG.warning("idle watchdog: no fresh motion request, sending STOP")
        try:
            await self.car.stop()
        except Exception as exc:
            LOG.error("watchdog STOP failed: %r", exc)
            self.ready = False
            await self._status_quiet(E_DEVICE)
            raise _Fatal("device fault")
        await self._status(E_WATCHDOG)


class Bridge:
    def __init__(self, client_factory, mock=False, idle_stop_s=0.45, startup_timeout=START_TIMEOUT,
                 *, car_type=ble.BleCar, transport="BLE"):
        self.client_factory, self.mock, self.idle_stop_s = client_factory, mock, idle_stop_s
        self.active = None
        self.startup_timeout = startup_timeout
        self.car_type, self.transport = car_type, transport

    async def handle(self, reader, writer):
        if self.active:                       # exactly one authorised VM client/session at a time
            LOG.warning("rejecting second client")
            writer.close()
            return
        self.active = asyncio.current_task()
        try:
            await Session(reader, writer, self.client_factory, self.mock, self.idle_stop_s,
                          self.startup_timeout, self.car_type, self.transport).run()
        finally:
            self.active = None

    async def serve(self, host, port):
        validate_listen_host(host)
        return await asyncio.start_server(self.handle, host, port)


# ---- device adapters ---------------------------------------------------------------
class SimBleClient:
    """Deterministic stand-in for a bleak client (firmware-like ACKs). Used by --mock and tests.

    No Bluetooth, no ESP32, nothing can move. `fault` injects ACK failures for tests."""

    def __init__(self, ack_delay_s=0.09):
        self.is_connected = True
        self.ack_delay_s = ack_delay_s
        self.fault = None            # None|"silent"|"wrong_seq"|"duplicate"|"rejected"|"disconnect"
        self.armed = False
        self.expected_seq = 1
        self.writes = []             # (monotonic, op, seq, left, right)
        self._callback = None

    async def start_notify(self, _uuid, callback):
        self._callback = callback

    async def write_gatt_char(self, _uuid, data, response):
        assert response
        op, seq, left, right = ble.COMMAND.unpack(data)
        self.writes.append((time.monotonic(), op, seq, left, right))
        if self.fault == "disconnect":
            self.is_connected = False
            raise OSError("link lost")
        if self.fault == "silent":
            return
        asyncio.get_running_loop().call_later(self.ack_delay_s, self._ack, op, seq)

    def _ack(self, op, seq):
        status = 0
        if op == ble.STOP:
            self.armed = False
        elif seq != self.expected_seq:
            status = 2
        elif op == ble.ARM:
            self.armed = True
        elif op == ble.DRIVE and not self.armed:
            status = 3
        if status == 0:
            self.expected_seq = (seq + 1) & 0xffff
        if self.fault == "rejected":
            status = 3
        reply_seq = (seq + 1) & 0xffff if self.fault == "wrong_seq" else seq
        raw = ble.REPLY.pack(op, reply_seq, status, int(self.armed))
        if self.is_connected and self._callback is not None:
            self._callback(None, raw)
            if self.fault == "duplicate":
                self._callback(None, raw)

    async def disconnect(self):
        self.is_connected = False


def real_client_factory(name, address, scan_timeout, *, disconnected_callback=None):
    async def factory():
        from bleak import BleakClient, BleakScanner   # imported lazily: tests/mock need no Bluetooth stack
        device = address
        if device is None:
            LOG.info("BLE name scan started (%.1fs scan timeout)", scan_timeout)
            if hasattr(BleakScanner, "discover"):
                devices = await BleakScanner.discover(timeout=scan_timeout)
                device = next((d for d in devices if getattr(d, "name", None) == name), None)
                if device is None and name == ble.NAME and any(
                    getattr(d, "name", None) == "IT4062-BENCH" for d in devices
                ):
                    raise RuntimeError(
                        "BLE device 'IT4062-CAR' not found, but 'IT4062-BENCH' is advertising; "
                        "flash production BLE firmware (IT4062_USB=0, IT4062_BENCH=0)"
                    )
            else:
                device = await BleakScanner.find_device_by_name(name, timeout=scan_timeout)
            if device is None:
                raise RuntimeError(f"BLE device {name!r} not found")
        client = BleakClient(device, timeout=START_TIMEOUT, disconnected_callback=disconnected_callback)
        LOG.info("BLE connect/GATT discovery started")
        try:
            await client.connect()
        except BaseException:
            try:
                await asyncio.wait_for(client.disconnect(), FENCE_TIMEOUT)
            except Exception:
                LOG.debug("BLE cleanup after failed connect", exc_info=True)
            raise
        return client
    return factory


def main(argv=None):
    parser = argparse.ArgumentParser(description="VCTL TCP -> USB Serial or BLE V1 bridge (one client)")
    parser.add_argument("--listen-host", default="127.0.0.1", help="private interface IP (wildcards refused)")
    parser.add_argument("--listen-port", type=int, default=9500)
    device = parser.add_mutually_exclusive_group()
    device.add_argument("--mock", action="store_true", help="simulated ACKs, nothing can move")
    device.add_argument("--usb-port", type=str.strip, help="Serial port for the ESP32-S3 native USB connector")
    parser.add_argument("--motor-mode", type=str.upper, choices=("X", "Y", "Z"),
                        help="USB motor mode (default: Z)")
    parser.add_argument("--mock-ack-ms", type=int, default=90)
    parser.add_argument("--mock-start-ms", type=int, default=0, help="simulate BLE discovery delay in mock mode")
    parser.add_argument("--ble-name", default=ble.NAME)
    parser.add_argument("--ble-address", default=None, help="optional BLE address instead of name scan")
    parser.add_argument("--scan-timeout", type=float, default=10.0)
    parser.add_argument("--idle-stop-ms", type=int, default=450,
                        help="send STOP if armed and no fresh ARM/DRIVE for this long (must be < 600)")
    parser.add_argument("--log-level", default="INFO")
    args = parser.parse_args(argv)
    logging.basicConfig(level=args.log_level.upper(), format="%(asctime)s %(levelname)s %(message)s")
    if not 50 <= args.idle_stop_ms < 600:
        parser.error("--idle-stop-ms must be in [50, 600)")
    try:
        validate_listen_host(args.listen_host)
    except ValueError as exc:
        parser.error(str(exc))
    if not 0 <= args.mock_start_ms <= int(START_TIMEOUT * 1000) or (args.mock_start_ms and not args.mock):
        parser.error("--mock-start-ms requires mock mode and must be within the startup budget")
    if args.usb_port == "":
        parser.error("--usb-port must name the ESP32-S3 serial port")
    if args.motor_mode and args.usb_port is None:
        parser.error("--motor-mode requires --usb-port")
    car_type, transport = ble.BleCar, "BLE"
    if args.usb_port is not None:
        import usb_car
        try:
            import serial
        except ImportError:
            parser.error('USB mode requires pyserial: python -m pip install "pyserial>=3.5,<4"')
        factory = usb_car.client_factory(args.usb_port, args.motor_mode or "Z", serial)
        car_type, transport = usb_car.UsbCar, "USB"
        print(f"REAL USB MODE: {args.usb_port}, motor mode {args.motor_mode or 'Z'}", flush=True)
    elif args.mock:
        async def factory():
            await asyncio.sleep(args.mock_start_ms / 1000)
            return SimBleClient(args.mock_ack_ms / 1000)
        print("*** MOCK MODE: no Bluetooth, no vehicle will move ***", flush=True)
    else:
        factory = real_client_factory(args.ble_name, args.ble_address, args.scan_timeout)
        print("REAL BLE MODE: bench only, wheels lifted, physical power cutoff within reach", flush=True)
    bridge = Bridge(factory, mock=args.mock, idle_stop_s=args.idle_stop_ms / 1000.0,
                    car_type=car_type, transport=transport)

    async def run():
        server = await bridge.serve(args.listen_host, args.listen_port)
        print(f"listening on {args.listen_host}:{args.listen_port}", flush=True)
        async with server:
            try:
                await server.serve_forever()
            finally:
                if bridge.active is not None:
                    bridge.active.cancel()
                    await asyncio.gather(bridge.active, return_exceptions=True)
    try:
        asyncio.run(run())
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
