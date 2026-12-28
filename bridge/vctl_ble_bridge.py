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
import json
import logging
import os
from pathlib import Path
import socket
import struct
import sys
import time

import ble_car as ble
import calibration_sync as cs
import motor_calibration as mc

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


class CalibrationManager:
    """Single authoritative manager for BLE motor calibration, atomic local persistence, and sync."""

    def __init__(self, calibration_file=None, token="", synchronizer=None, on_shutdown=None):
        self.calibration_file = Path(calibration_file) if calibration_file else None
        self.token = token or ""
        self.synchronizer = synchronizer
        self.on_shutdown = on_shutdown
        self.profile = self._load_initial()
        self._next_revision = self.profile.revision
        self.desired_gains = list(self.profile.gains)
        self.ble_state = "DISCONNECTED"
        self.device_confirmed = False
        self.apply_state = "IDLE"
        self.apply_error = ""
        self.save_state = "LOCAL_SAVED" if self.calibration_file else "DISABLED"
        self.save_error = ""
        self.last_req_id = 0
        self.active_session = None
        self._client_writer = None
        self._server = None
        self._sync_task = None
        if self.synchronizer is not None:
            self.synchronizer.on_change = self._schedule_broadcast

    def _load_initial(self):
        if self.calibration_file is None:
            return mc.MotorCalibrationProfile()
        return mc.load_calibration(self.calibration_file)

    def reload_for_startup(self):
        if self.calibration_file is not None:
            self.profile = mc.load_calibration(self.calibration_file)
            self.desired_gains = list(self.profile.gains)
            self.save_state = "LOCAL_SAVED"
            self.save_error = ""
        return self.profile

    def snapshot(self):
        sync_info = (
            self.synchronizer.snapshot()
            if self.synchronizer is not None
            else {"github_sync": "DISABLED", "vm_sync": "DISABLED", "sync_error": ""}
        )
        return {
            "type": "state",
            "req_id": self.last_req_id,
            "gains": list(self.profile.gains),
            "desired_gains": list(self.desired_gains),
            "signs": list(self.profile.signs),
            "revision": self.profile.revision,
            "device_confirmed": self.device_confirmed,
            "ble": self.ble_state,
            "apply_state": self.apply_state,
            "apply_error": self.apply_error,
            "save_state": self.save_state,
            "save_error": self.save_error,
            "github_sync": sync_info["github_sync"],
            "vm_sync": sync_info["vm_sync"],
            "sync_error": sync_info["sync_error"],
        }

    def _schedule_broadcast(self):
        if self._client_writer is None:
            return
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:
            return
        loop.create_task(self.broadcast())

    async def broadcast(self):
        writer = self._client_writer
        if writer is None:
            return
        try:
            line = (json.dumps(self.snapshot(), separators=(",", ":")) + "\n").encode("utf-8")
            writer.write(line)
            await asyncio.wait_for(writer.drain(), SEND_TIMEOUT)
        except Exception:
            try:
                writer.close()
            except Exception:
                pass
            if self._client_writer is writer:
                self._client_writer = None

    def set_ble_connected(self, confirmed_profile):
        self.profile = confirmed_profile
        self.desired_gains = list(confirmed_profile.gains)
        self.ble_state = "CONNECTED"
        self.device_confirmed = True
        self.apply_state = "APPLIED"
        self.apply_error = ""

    def set_ble_disconnected(self):
        self.ble_state = "DISCONNECTED"
        self.device_confirmed = False
        if self.apply_state == "PENDING":
            self.apply_state = "UNVERIFIED"
            self.apply_error = "ble disconnected"

    def apply_accepted(self, gains, revision):
        updated = self.profile.with_gains(gains, revision=revision)
        self.profile = updated
        self.desired_gains = list(updated.gains)
        self.device_confirmed = True
        self.apply_state = "APPLIED"
        self.apply_error = ""
        if self.calibration_file is not None:
            try:
                mc.save_calibration_atomic(self.calibration_file, updated)
                self.save_state = "LOCAL_SAVED"
                self.save_error = ""
                if self.synchronizer is not None:
                    self.synchronizer.mark_saved()
            except mc.CalibrationError as exc:
                self.save_state = "SAVE_FAILED"
                self.save_error = str(exc)

    def apply_rejected(self, reason):
        self.desired_gains = list(self.profile.gains)
        self.apply_state = "REJECTED"
        self.apply_error = str(reason)

    def apply_unverified(self, reason):
        self.device_confirmed = False
        self.apply_state = "UNVERIFIED"
        self.apply_error = str(reason)

    def schedule_sync(self, force=False):
        if self.synchronizer is None or not self.synchronizer.enabled:
            return None
        if not self.synchronizer.dirty and not force:
            return None
        if self._sync_task is not None and not self._sync_task.done():
            return self._sync_task
        self._sync_task = asyncio.create_task(self.synchronizer.sync(force=force))
        return self._sync_task

    async def flush_sync(self, timeout_s=15.0):
        if self.synchronizer is None or not self.synchronizer.enabled:
            return
        if self.synchronizer.dirty:
            task = self.schedule_sync(force=False)
            if task is not None:
                try:
                    await asyncio.wait_for(task, timeout=timeout_s)
                except Exception as exc:
                    LOG.warning("calibration shutdown sync failed: %r", exc)

    async def serve(self, port=0):
        self._server = await asyncio.start_server(self._handle_client, "127.0.0.1", port)
        return self._server

    async def _handle_client(self, reader, writer):
        authed = not bool(self.token)
        if authed:
            self._replace_writer(writer)
            await self.broadcast()
        try:
            while True:
                raw = await reader.readline()
                if not raw:
                    return
                if len(raw) > 4096:
                    return
                try:
                    msg = json.loads(raw.decode("utf-8"))
                except Exception:
                    continue
                if not isinstance(msg, dict):
                    continue
                mtype = msg.get("type")
                if not authed:
                    if mtype == "auth" and msg.get("token") == self.token:
                        authed = True
                        self._replace_writer(writer)
                        await self.broadcast()
                    else:
                        return
                    continue
                if mtype == "get":
                    self.last_req_id = int(msg.get("req_id", self.last_req_id))
                    await self.broadcast()
                elif mtype == "set":
                    req_id = int(msg.get("req_id", 0))
                    gains = msg.get("gains")
                    await self._handle_set(req_id, gains)
                elif mtype == "sync":
                    self.schedule_sync(force=bool(msg.get("force", False)))
                    await self.broadcast()
                elif mtype == "shutdown_sync":
                    deadline = time.monotonic() + 2.0
                    while self.active_session is not None and time.monotonic() < deadline:
                        await asyncio.sleep(0.05)
                    await self.flush_sync()
                    await self.broadcast()
                    if callable(self.on_shutdown):
                        self.on_shutdown()
        except Exception:
            pass
        finally:
            if self._client_writer is writer:
                self._client_writer = None
            try:
                writer.close()
            except Exception:
                pass

    def _replace_writer(self, writer):
        old = self._client_writer
        self._client_writer = writer
        if old is not None and old is not writer:
            try:
                old.close()
            except Exception:
                pass

    async def _handle_set(self, req_id, gains):
        self.last_req_id = req_id
        if not isinstance(gains, list) or len(gains) != 4:
            self.apply_rejected("invalid gains payload")
            await self.broadcast()
            return
        try:
            next_rev = max(self._next_revision, self.profile.revision) + 1
            self._next_revision = next_rev
            validated = mc.MotorCalibrationProfile(
                gains=tuple(int(g) for g in gains),
                signs=self.profile.signs,
                revision=next_rev,
            )
        except Exception as exc:
            self.apply_rejected(str(exc))
            await self.broadcast()
            return
        sess = self.active_session
        if sess is None or not sess.ready or sess.car is None or not sess.car.cal_supported:
            self.apply_rejected("ble not connected")
            await self.broadcast()
            return
        self.desired_gains = list(validated.gains)
        self.apply_state = "PENDING"
        self.apply_error = ""
        sess.queue_calibration(validated.gains, validated.revision)
        await self.broadcast()


class Session:
    """One TCP client, one device session. Created fresh per connection; never reused."""

    def __init__(self, reader, writer, client_factory, mock, idle_stop_s, startup_timeout,
                 car_type, transport, calibration_manager=None):
        self.reader, self.writer = reader, writer
        self.client_factory, self.mock, self.idle_stop_s = client_factory, mock, idle_stop_s
        self.client = None
        self.car = None
        self.ready = False
        self.startup_timeout = startup_timeout
        self.car_type, self.transport = car_type, transport
        self.calibration_manager = calibration_manager
        self.startup_phase = "scan/connect/GATT discovery" if transport == "BLE" else "COM open"
        self.last_id = 0
        self.pending = None        # latest unsent ARM/DRIVE/PING (one slot)
        self.stop_req = None       # latest unsent STOP (priority slot)
        self.cal_pending = None    # latest unsent calibration update (gains, revision)
        self._prefer_cal_next = False
        self.wake = asyncio.Event()
        self.last_motion = None
        self.dead = False
        self.last_reply_at = None
        self.last_reply_id = 0
        self.last_reply_op = 0

    def queue_calibration(self, gains, revision):
        self.cal_pending = (tuple(gains), int(revision))
        self.wake.set()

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
        if self.calibration_manager is not None and self.car.cal_supported:
            self.startup_phase = "calibration verify/apply"
            profile = self.calibration_manager.reload_for_startup()
            res = await self.car.cal_set(profile.gains, profile.revision, profile.signs)
            if not res.ok or not res.applied or res.gains != profile.gains or res.revision != profile.revision:
                raise RuntimeError(f"startup calibration apply failed status={res.status}")
            self.calibration_manager.set_ble_connected(profile)
            await self.calibration_manager.broadcast()

    def _start_stop(self):
        self.startup_phase = "startup STOP ACK"
        LOG.info("%s sending startup STOP (%.0f ms ACK budget)", self.transport, ble.ACK_TIMEOUT * 1000)

    async def _wait_client_eof(self):
        while not self.reader.at_eof() and not self.writer.is_closing():
            await asyncio.sleep(0.05)
        self.dead = True

    async def run(self):
        started = time.monotonic()
        tasks = set()
        try:
            try:
                LOG.info("%s startup beginning (%.0f ms total)", self.transport, self.startup_timeout * 1000)
                async with asyncio.timeout(self.startup_timeout):
                    start_task = asyncio.create_task(self._start())
                    eof_task = asyncio.create_task(self._wait_client_eof())
                    try:
                        done, pending = await asyncio.wait(
                            {start_task, eof_task}, return_when=asyncio.FIRST_COMPLETED
                        )
                        if eof_task in done and start_task not in done:
                            start_task.cancel()
                            await asyncio.gather(start_task, return_exceptions=True)
                            LOG.info("%s client closed during startup phase=%s elapsed=%.0fms",
                                     self.transport, self.startup_phase, (time.monotonic() - started) * 1000)
                            return
                        eof_task.cancel()
                        await asyncio.gather(eof_task, return_exceptions=True)
                        await start_task
                    except BaseException:
                        for t in (start_task, eof_task):
                            if not t.done():
                                t.cancel()
                        await asyncio.gather(start_task, eof_task, return_exceptions=True)
                        raise
            except Exception as exc:
                elapsed = (time.monotonic() - started) * 1000
                LOG.error("%s startup failed phase=%s elapsed=%.0fms budget=%.0fms error=%r",
                          self.transport, self.startup_phase, elapsed, self.startup_timeout * 1000, exc)
                await self._status_quiet(E_START)
                return
            self.ready = True
            if self.calibration_manager is not None:
                self.calibration_manager.active_session = self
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
        if self.calibration_manager is not None:
            if self.calibration_manager.active_session is self:
                self.calibration_manager.active_session = None
            self.calibration_manager.set_ble_disconnected()
            self.calibration_manager.schedule_sync(force=False)
            await self.calibration_manager.broadcast()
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
                self.dead = True
                if self.last_reply_at is not None:
                    LOG.info("client closed the connection (last_reply op=%d id=%d age=%.1fms)",
                             self.last_reply_op, self.last_reply_id,
                             (time.monotonic() - self.last_reply_at) * 1000)
                else:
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
            self._prefer_cal_next = False
            return ("cmd", req)
        if self.pending and self.pending.op == ble.ARM:
            req, self.pending = self.pending, None
            return ("cmd", req)
        if self._prefer_cal_next and self.cal_pending is not None:
            cal, self.cal_pending = self.cal_pending, None
            self._prefer_cal_next = False
            return ("cal", cal)
        if self.pending:
            req, self.pending = self.pending, None
            self._prefer_cal_next = self.cal_pending is not None
            return ("cmd", req)
        if self.cal_pending is not None:
            cal, self.cal_pending = self.cal_pending, None
            self._prefer_cal_next = False
            return ("cal", cal)
        return None

    async def _work_loop(self):
        while True:
            self.wake.clear()
            item = self._next()
            if item is not None:
                kind, payload = item
                if kind == "cmd":
                    await self._execute(payload)
                else:
                    await self._execute_cal(*payload)
                continue
            if self.car.link_error is not None:
                LOG.error("%s link fault: %r", self.transport, self.car.link_error)
                self.ready = False
                await self._status_quiet(E_DEVICE)
                raise _Fatal("device fault")
            timeout = None
            wait_deadline = None
            if self._armed() and self.last_motion is not None:
                timeout = max(0.0, self.last_motion + self.idle_stop_s - time.monotonic())
                wait_deadline = time.monotonic() + timeout
            try:
                await asyncio.wait_for(self.wake.wait(), timeout)
            except asyncio.TimeoutError:
                if wait_deadline is not None:
                    lag_ms = (time.monotonic() - wait_deadline) * 1000
                    if lag_ms >= 100.0:
                        LOG.warning("bridge event-loop lag=%.1fms before idle watchdog (dead=%d)",
                                    lag_ms, int(self.dead))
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
        reply_start = time.monotonic()
        try:
            await self._reply(req, True, E_OK, result.rtt_ms)
        except _Fatal as exc:
            LOG.warning("reply send failed op=%d id=%d ble_rtt=%.1fms: %s",
                        req.op, req.id, result.rtt_ms, exc)
            raise
        reply_done = time.monotonic()
        reply_ms = (reply_done - reply_start) * 1000
        self.last_reply_at = reply_done
        self.last_reply_id = req.id
        self.last_reply_op = req.op
        # Diagnostics only (DEBUG): emitted after _reply so stderr I/O never delays TCP send.
        LOG.debug("exchange op=%d id=%d left=%d right=%d armed=%d rtt=%.1fms reply_ms=%.1fms",
                  req.op, req.id, req.left, req.right, int(result.armed), result.rtt_ms, reply_ms)
        if reply_ms >= 50.0:
            LOG.warning("slow TCP reply op=%d id=%d reply_ms=%.1fms ble_rtt=%.1fms",
                        req.op, req.id, reply_ms, result.rtt_ms)

    async def _execute_cal(self, gains, revision):
        if self.calibration_manager is None:
            return
        try:
            res = await self.car.cal_set(gains, revision, self.calibration_manager.profile.signs)
        except Exception as exc:
            LOG.error("%s calibration exchange failed gains=%s rev=%d: %r",
                      self.transport, gains, revision, exc)
            self.calibration_manager.apply_unverified(str(exc))
            await self.calibration_manager.broadcast()
            await self._device_fault(None)
            raise _Fatal("calibration device fault")
        if not res.ok or not res.applied:
            self.calibration_manager.apply_rejected(ble.CAL_ERRORS.get(res.status, f"status {res.status}"))
        elif res.gains != tuple(gains) or res.revision != int(revision):
            LOG.error("%s calibration mismatch expected gains=%s rev=%d got gains=%s rev=%d",
                      self.transport, gains, revision, res.gains, res.revision)
            self.calibration_manager.apply_unverified("device calibration mismatch")
            await self.calibration_manager.broadcast()
            await self._device_fault(None)
            raise _Fatal("calibration mismatch")
        else:
            self.calibration_manager.apply_accepted(res.gains, res.revision)
        await self.calibration_manager.broadcast()

    async def _device_fault(self, req):
        self.ready = False
        try:
            if req is not None:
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
        if self.dead or not self._armed():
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
                 *, car_type=ble.BleCar, transport="BLE", calibration_manager=None):
        self.client_factory, self.mock, self.idle_stop_s = client_factory, mock, idle_stop_s
        self.active = None
        self.startup_timeout = startup_timeout
        self.car_type, self.transport = car_type, transport
        self.calibration_manager = calibration_manager

    async def handle(self, reader, writer):
        if self.active:                       # exactly one authorised VM client/session at a time
            LOG.warning("rejecting second client")
            writer.close()
            return
        sock = writer.get_extra_info("socket")
        if sock is not None:
            try:
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            except OSError:
                pass
        self.active = asyncio.current_task()
        try:
            await Session(reader, writer, self.client_factory, self.mock, self.idle_stop_s,
                          self.startup_timeout, self.car_type, self.transport,
                          calibration_manager=self.calibration_manager).run()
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
        self.cal_fault = None        # None|"silent"|"rejected"|"wrong_seq"|"corrupt"|"mismatch"|"disconnect"
        self.armed = False
        self.expected_seq = 1
        self.writes = []             # (monotonic, op, seq, left, right)
        self.cal_writes = []         # (monotonic, op, seq, gains, revision)
        self.cal_gains = (100, 100, 100, 100)
        self.cal_signs = (1, 1, 1, 1)
        self.cal_revision = 1
        self.cal_last_seq = 0
        self._callback = None
        self._cal_callback = None

    async def start_notify(self, uuid, callback):
        if uuid == ble.CAL_ACK:
            self._cal_callback = callback
        else:
            self._callback = callback

    async def write_gatt_char(self, uuid, data, response):
        assert response
        if uuid == ble.CAL_CMD:
            magic, op, seq, g1, g2, g3, g4, rev = ble.CAL_CMD_STRUCT.unpack(data)
            gains = (g1, g2, g3, g4)
            self.cal_writes.append((time.monotonic(), op, seq, gains, rev))
            if self.cal_fault == "disconnect":
                self.is_connected = False
                raise OSError("link lost")
            if self.cal_fault == "silent":
                return
            asyncio.get_running_loop().call_later(
                self.ack_delay_s, self._cal_ack, magic, op, seq, gains, rev
            )
            return

        op, seq, left, right = ble.COMMAND.unpack(data)
        self.writes.append((time.monotonic(), op, seq, left, right))
        if self.fault == "disconnect":
            self.is_connected = False
            raise OSError("link lost")
        if self.fault == "silent":
            return
        asyncio.get_running_loop().call_later(self.ack_delay_s, self._ack, op, seq)

    def _cal_ack(self, magic, op, seq, gains, rev):
        status = ble.CAL_OK
        applied = False
        if magic != ble.CAL_REQ_MAGIC or op not in (ble.CAL_OP_GET, ble.CAL_OP_SET):
            status = ble.CAL_BAD_FRAME
        elif seq == 0 or (self.cal_last_seq != 0 and ((seq - self.cal_last_seq) & 0xFFFF) in (0,) or
                          ((seq - self.cal_last_seq) & 0xFFFF) >= 0x8000):
            status = ble.CAL_BAD_SEQ
        elif op == ble.CAL_OP_GET:
            if gains != (0, 0, 0, 0) or rev != 0:
                status = ble.CAL_BAD_FRAME
            else:
                self.cal_last_seq = seq
        elif any(not (mc.MIN_GAIN_PERCENT <= g <= mc.MAX_GAIN_PERCENT) for g in gains) or rev < 1:
            status = ble.CAL_OUT_OF_RANGE
        elif self.cal_fault == "rejected":
            status = ble.CAL_NOT_READY
        else:
            self.cal_gains = gains
            self.cal_revision = rev
            self.cal_last_seq = seq
            applied = True

        out_gains = self.cal_gains
        out_rev = self.cal_revision
        if self.cal_fault == "mismatch":
            out_gains = (100, 100, 100, 100)
        reply_seq = (seq + 1) & 0xFFFF if self.cal_fault == "wrong_seq" else seq
        crc = mc.profile_crc16(out_gains, self.cal_signs, out_rev)
        if self.cal_fault == "corrupt":
            crc ^= 0xFFFF
        raw = ble.CAL_ACK_STRUCT.pack(
            ble.CAL_ACK_MAGIC,
            op,
            reply_seq,
            status,
            1 if applied else 0,
            out_gains[0],
            out_gains[1],
            out_gains[2],
            out_gains[3],
            out_rev,
            crc,
        )
        if self.is_connected and self._cal_callback is not None:
            self._cal_callback(None, raw)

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
    parser.add_argument("--cal-listen-port", type=int, default=None,
                        help="optional loopback TCP port for TUI calibration management")
    parser.add_argument("--calibration-file", default=None,
                        help="path to canonical motor_calibration.h")
    parser.add_argument("--cal-sync-repo", default=None,
                        help="git repository root for automatic calibration sync")
    parser.add_argument("--cal-sync-ssh-host", default="",
                        help="optional VM SSH host for fast-forward calibration sync")
    parser.add_argument("--cal-sync-remote-repo", default="",
                        help="optional VM repository path for fast-forward calibration sync")
    parser.add_argument("--no-cal-sync", action="store_true",
                        help="disable GitHub/VM auto-sync (local persistence only)")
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
    cal_manager = None
    if args.cal_listen_port is not None or args.calibration_file is not None:
        syncer = None
        if args.cal_sync_repo and not args.no_cal_sync:
            syncer = cs.CalibrationSynchronizer(
                repo_root=args.cal_sync_repo,
                ssh_host=args.cal_sync_ssh_host,
                remote_repo=args.cal_sync_remote_repo,
                enabled=True,
            )
        cal_manager = CalibrationManager(
            calibration_file=args.calibration_file,
            token=os.environ.get("VCTL_CAL_TOKEN", ""),
            synchronizer=syncer,
        )

    bridge = Bridge(factory, mock=args.mock, idle_stop_s=args.idle_stop_ms / 1000.0,
                    car_type=car_type, transport=transport, calibration_manager=cal_manager)

    async def run():
        shutdown_event = asyncio.Event()
        if cal_manager is not None:
            cal_manager.on_shutdown = shutdown_event.set
        server = await bridge.serve(args.listen_host, args.listen_port)
        cal_server = None
        if cal_manager is not None and args.cal_listen_port is not None:
            cal_server = await cal_manager.serve(args.cal_listen_port)
            cal_port = cal_server.sockets[0].getsockname()[1]
            print(f"calibration listening on 127.0.0.1:{cal_port}", flush=True)
        print(f"listening on {args.listen_host}:{args.listen_port}", flush=True)
        async with server:
            serve_task = asyncio.create_task(server.serve_forever())
            stop_task = asyncio.create_task(shutdown_event.wait())
            try:
                _, pending = await asyncio.wait(
                    {serve_task, stop_task}, return_when=asyncio.FIRST_COMPLETED
                )
                for task in pending:
                    task.cancel()
                await asyncio.gather(*pending, return_exceptions=True)
            finally:
                if bridge.active is not None:
                    bridge.active.cancel()
                    await asyncio.gather(bridge.active, return_exceptions=True)
                if cal_manager is not None:
                    await cal_manager.flush_sync()
                if cal_server is not None:
                    cal_server.close()
    try:
        asyncio.run(run())
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
