#!/usr/bin/env python3
"""Real vctl-controller process with --drive-port against a Python MOCK Server.

Scope: process-level Web Drive wiring only. Proves that HTTP requests go through the
controller's real state machine/TX and appear on the wire as the expected UNSTOP / CONTROL /
STOP frames, that the 2 s operator-idle rule still applies after UNSTOP, and that auth/origin
checks reject bad requests without touching the wire. NOT an E2E with the real Server, Agent or
a browser, and not a vehicle/hardware test. The credentials below are ephemeral test values.

Run: python3 tests/test_controller_web_drive.py build/bin/vctl-controller
"""

import hashlib
import hmac
import http.client
import json
import os
import secrets
import signal
import socket
import struct
import subprocess
import sys
import time

TOKEN = secrets.token_urlsafe(24)          # ephemeral, never printed
DASHBOARD_ORIGIN = "http://127.0.0.1:8201"
IDLE_MS = 2000


def frame(kind, payload):
    return b"VCTL" + bytes((3, kind)) + struct.pack("!H", len(payload)) + payload


def receive_exact(peer, length):
    data = bytearray()
    while len(data) < length:
        chunk = peer.recv(length - len(data))
        assert chunk, "unexpected controller EOF"
        data.extend(chunk)
    return bytes(data)


def receive(peer):
    header = receive_exact(peer, 8)
    assert header[:5] == b"VCTL\x03", "bad frame boundary/version"
    length = struct.unpack("!H", header[6:])[0]
    assert length <= 256
    return header[5], receive_exact(peer, length)


def receive_until(peer, kind, limit=60):
    """Skip frames until one of `kind` arrives; returns (payload, skipped list of (kind, payload))."""
    skipped = []
    for _ in range(limit):
        got_kind, payload = receive(peer)
        if got_kind == kind:
            return payload, skipped
        skipped.append((got_kind, payload))
    raise AssertionError(f"no frame of kind {kind} within {limit} frames; saw {skipped[-3:]}")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def http_request(port, method, path, body=None, token=TOKEN, origin=None, host=None,
                 content_type="application/json"):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    headers = {}
    if token is not None:
        headers["X-VCTL-Token"] = token
    if origin is not None:
        headers["Origin"] = origin
    if host is not None:
        headers["Host"] = host
    data = None
    if body is not None:
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        headers["Content-Type"] = content_type
    try:
        conn.request(method, path, body=data, headers=headers)
        resp = conn.getresponse()
        raw = resp.read()
        return resp.status, {k.lower(): v for k, v in resp.getheaders()}, raw
    finally:
        conn.close()


def status_json(port):
    code, _, raw = http_request(port, "GET", "/api/status")
    assert code == 200, code
    return json.loads(raw)


def wait_status(port, predicate, what, timeout=5.0):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        try:
            last = status_json(port)
            if predicate(last):
                return last
        except (OSError, http.client.HTTPException):
            pass
        time.sleep(0.03)
    raise AssertionError(f"timeout waiting for {what}; last status={last}")


def start_controller(binary, mock_port, drive_port, extra_args=(), env_extra=None, stdin=subprocess.DEVNULL):
    key = secrets.token_bytes(32)
    env = dict(os.environ, VCTL_PSK_HEX=key.hex(), VCTL_DRIVE_TOKEN=TOKEN)
    env.pop("VCTL_DRIVE_TOKEN", None) if env_extra == "no-token" else None
    if isinstance(env_extra, dict):
        env.update(env_extra)
    args = [binary, "--host", "127.0.0.1", "--port", str(mock_port), "--id", "controller_web_mock",
            "--operator-idle-ms", str(IDLE_MS)]
    if drive_port:
        args += ["--drive-port", str(drive_port), "--drive-allow-origin", DASHBOARD_ORIGIN]
    args += list(extra_args)
    proc = subprocess.Popen(args, stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    return proc, key


def authenticate(listener, key):
    peer, _ = listener.accept()
    peer.settimeout(5)
    nonce = secrets.token_bytes(32)
    peer.sendall(frame(1, nonce))
    kind, payload = receive(peer)
    assert kind == 2 and len(payload) == 64
    assert hmac.compare_digest(payload[32:], hmac.digest(key, nonce + payload[:32], hashlib.sha256))
    peer.sendall(frame(3, b"\0") + frame(4, b"\1\1"))   # AuthResult OK + vehicle ONLINE
    return peer


def terminate(proc):
    if proc.poll() is None:
        proc.send_signal(signal.SIGTERM)
    try:
        out, err = proc.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, err = proc.communicate(timeout=5)
        raise AssertionError("controller did not exit within 5 s of SIGTERM")
    return out.decode("utf-8", "replace"), err.decode("utf-8", "replace")


def post(port, body, **kw):
    return http_request(port, "POST", "/api/drive", body, **kw)


def do_unstop(port, epoch=None):
    if epoch is None:
        epoch = status_json(port)["epoch"]
    code, _, raw = post(port, {"action": "unstop", "epoch": epoch})
    return code, json.loads(raw)


def do_set(port, throttle, steering, epoch=None, source="manual", action="set"):
    if epoch is None:
        epoch = status_json(port)["epoch"]
    code, _, raw = post(port, {"action": action, "throttle": throttle, "steering": steering,
                               "epoch": epoch, "source": source})
    return code, json.loads(raw)


def do_stop(port):
    code, _, raw = post(port, {"action": "stop"})
    return code, json.loads(raw)


def no_frame(peer, seconds=0.4):
    peer.settimeout(seconds)
    try:
        got = receive(peer)
    except socket.timeout:
        got = None
    peer.settimeout(5)
    return got


def arm_vehicle(drive_port, peer):
    """Deliberate arm: HTTP unstop with the current epoch, then a matching UNSTOP_RESULT(OK) from the mock vehicle."""
    code, body = do_unstop(drive_port)
    assert code == 202 and body["result"] == "unstop_queued", (code, body)
    payload, _ = receive_until(peer, 11)
    seq = struct.unpack("!I", payload)[0]
    peer.sendall(frame(12, struct.pack("!IB", seq, 0)))
    st = wait_status(drive_port, lambda s: s["op"] == "armed_wait_input", "armed_wait_input")
    return st


def scenario_drive(binary):
    drive_port = free_port()
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        proc, key = start_controller(binary, listener.getsockname()[1], drive_port)
        try:
            peer = authenticate(listener, key)
            with peer:
                # stdin is /dev/null (EOF at once). With --drive-port the controller must keep running.
                st = wait_status(drive_port, lambda s: s["conn"] == "authenticated" and s["peer"] == "online",
                                 "authenticated + vehicle online")
                assert proc.poll() is None, "controller exited on stdin EOF despite --drive-port"
                assert st["op"] == "stopped", st
                # F07/F09: groups are separate; nothing is "valid" before the vehicle reports anything.
                assert st["telemetry"] == {"valid": False} and st["vehicle_status"] == {"valid": False}, st
                assert st["source"] == "none" and st["intent"] == {"throttle": 0, "steering": 0, "publishing": False}, st
                assert st["lease_ms"] == 300 and st["epoch"] >= 1, st

                # --- Rejected requests never reach the wire or the state machine ---
                code, _, _ = post(drive_port, {"action": "unstop", "epoch": 1}, token=None)
                assert code == 401, code
                code, _, _ = post(drive_port, {"action": "unstop", "epoch": 1}, token="x" * 24)
                assert code == 401, code
                code, _, _ = post(drive_port, {"action": "unstop", "epoch": 1}, origin="http://evil.example")
                assert code == 403, code
                code, _, _ = post(drive_port, {"action": "unstop", "epoch": 1}, host="evil.example:80")
                assert code == 403, code
                code, _, _ = post(drive_port, b"nope", content_type="text/plain")
                assert code == 415, code
                code, _, _ = post(drive_port, {"action": "set", "throttle": 101, "steering": 0, "epoch": 1, "source": "manual"})
                assert code == 400, code
                code, _, _ = post(drive_port, {"action": "quit"})
                assert code == 400, code
                # F08 over a real socket: duplicate key, float, trailing garbage, missing schema fields.
                for raw_body in (b'{"action":"stop","action":"stop"}', b'{"action":"unstop","epoch":1.0}',
                                 b'{"action":"stop"} x', b'{"action":"unstop"}',
                                 b'{"action":"set","throttle":4294967296,"steering":0,"epoch":1,"source":"manual"}'):
                    code, _, _ = post(drive_port, raw_body)
                    assert code == 400, (raw_body, code)
                assert proc.poll() is None
                code, hdrs, raw = http_request(drive_port, "GET", "/", token=None)
                assert code == 200 and "text/html" in hdrs["content-type"] and b"Web Drive" in raw

                # CORS: only the configured dashboard origin, never "*"; preflight needs no token.
                code, hdrs, _ = http_request(drive_port, "OPTIONS", "/api/drive", token=None, origin=DASHBOARD_ORIGIN)
                assert code == 204, code
                assert hdrs["access-control-allow-origin"] == DASHBOARD_ORIGIN
                assert "x-vctl-token" in hdrs["access-control-allow-headers"].lower()
                code, hdrs, _ = http_request(drive_port, "GET", "/api/status", origin=DASHBOARD_ORIGIN)
                assert code == 200 and hdrs["access-control-allow-origin"] == DASHBOARD_ORIGIN
                code, _, _ = http_request(drive_port, "OPTIONS", "/api/drive", token=None, origin="http://evil.example")
                assert code == 403, code
                assert no_frame(peer, 0.2) is None, "a rejected request produced a wire frame"

                # --- set before UNSTOP is refused by the state machine itself ---
                code, body = do_set(drive_port, 50, 0)
                assert code == 409 and body["error"] == "not_armed", (code, body)

                # --- F02/F04: UNSTOP with a stale epoch is refused and never reaches the wire ---
                e0 = status_json(drive_port)["epoch"]
                code, body = do_unstop(drive_port, epoch=e0 + 1000)
                assert code == 409 and body["error"] == "stale_epoch", (code, body)
                assert no_frame(peer, 0.2) is None

                # --- UNSTOP -> exact wire frame, then ARMED after a matching result ---
                code, body = do_unstop(drive_port, epoch=e0)
                assert code == 202 and body["result"] == "unstop_queued" and body["epoch"] != e0, (code, body)
                kind, payload = receive(peer)
                assert (kind, payload) == (11, struct.pack("!I", 1)), (kind, payload)
                wait_status(drive_port, lambda s: s["op"] == "waiting_unstop_result", "waiting_unstop_result")
                code, body = do_unstop(drive_port)
                assert code == 409 and body["error"] == "not_stopped", (code, body)
                e_waiting = status_json(drive_port)["epoch"]
                peer.sendall(frame(12, struct.pack("!IB", 1, 0)))
                st = wait_status(drive_port, lambda s: s["op"] == "armed_wait_input", "armed_wait_input")
                e_armed = st["epoch"]
                assert e_armed != e_waiting, "arm result must start a new authority epoch"

                # --- F03: a key held across the arm carries the OLD epoch and cannot start motion ---
                code, body = do_set(drive_port, 50, 0, epoch=e_waiting)
                assert code == 409 and body["error"] == "stale_epoch", (code, body)
                assert status_json(drive_port)["op"] == "armed_wait_input"
                assert no_frame(peer, 0.2) is None, "stale input produced CONTROL_STATE"

                # --- fresh press with the current epoch -> controller publishes at its own cadence ---
                code, body = do_set(drive_port, 50, -75, epoch=e_armed)
                assert code == 200 and body["result"] == "publishing" and body["epoch"] == e_armed, (code, body)
                payload, skipped = receive_until(peer, 5)
                seq, throttle, steering = struct.unpack("!Ihh", payload)
                assert (seq, throttle, steering) == (2, 50, -75), (seq, throttle, steering)
                st = status_json(drive_port)
                assert st["source"] == "manual" and 0 < st["lease_remaining_ms"] <= 300, st
                code, body = do_set(drive_port, 100, 75, epoch=e_armed)
                assert code == 200 and body["result"] == "updated", (code, body)
                for _ in range(40):
                    payload, _ = receive_until(peer, 5)
                    seq2, throttle, steering = struct.unpack("!Ihh", payload)
                    assert seq2 > seq
                    seq = seq2
                    if (throttle, steering) == (100, 75):
                        break
                else:
                    raise AssertionError("updated setpoint never appeared on the wire")
                st = status_json(drive_port)
                assert st["op"] == "publishing" and st["throttle"] == 100 and st["steering"] == 75, st
                assert st["intent"] == {"throttle": 100, "steering": 75, "publishing": True}, st

                # --- F03: another source cannot steal a live lease ---
                code, body = do_set(drive_port, 10, 0, epoch=e_armed, source="auto")
                assert code == 409 and body["error"] == "authority_busy", (code, body)

                code, body = do_set(drive_port, 0, 0, epoch=e_waiting)
                assert code == 409 and body["error"] == "stale_epoch", (code, body)
                code, body = do_set(drive_port, 0, 0, epoch=e_armed, source="auto")
                assert code == 409 and body["error"] == "authority_busy", (code, body)
                code, body = do_set(drive_port, 0, 0, epoch=e_armed)
                assert code == 200, (code, body)
                for _ in range(8):
                    payload, _ = receive_until(peer, 5)
                    if struct.unpack("!Ihh", payload)[1:] == (0, 0):
                        break
                else:
                    raise AssertionError("normal release did not publish neutral")
                assert status_json(drive_port)["op"] == "publishing"
                assert do_set(drive_port, 70, 20, e_armed)[0] == 200

                # --- F03: frozen browser loses the grant; a delayed same-epoch renewal cannot revive it. ---
                t_last_valid = time.monotonic()
                payload, _ = receive_until(peer, 7)
                assert struct.unpack("!IB", payload)[1] == 3, payload
                assert time.monotonic() - t_last_valid < 0.9, "STOP arrived at long idle, not lease expiry"
                st = status_json(drive_port)
                assert st["op"] == "stopped" and st["epoch"] != e_armed and not st["stop_pending"], st
                assert do_set(drive_port, 70, 20, e_armed, action="renew")[0] == 409

                # A healthy browser's unchanged heartbeat cannot extend operator idle.
                st = arm_vehicle(drive_port, peer)
                epoch = st["epoch"]
                assert do_set(drive_port, 70, 20, epoch, action="renew")[0] == 409
                assert do_set(drive_port, 70, 20, epoch)[0] == 200
                started = time.monotonic()
                while time.monotonic() - started < 2.5:
                    code, body = do_set(drive_port, 70, 20, epoch, action="renew")
                    if code == 409:
                        assert body["error"] == "stale_epoch", body
                        break
                    assert code == 200 and body["result"] == "renewed", body
                    time.sleep(0.08)
                else:
                    raise AssertionError("heartbeats prevented idle STOP")
                assert 1.6 < time.monotonic() - started < 2.5
                payload, _ = receive_until(peer, 7)
                assert struct.unpack("!IB", payload)[1] == 3

                # --- re-arm (deliberate), then telemetry/status are exposed separately with ages ---
                st = arm_vehicle(drive_port, peer)
                e_armed = st["epoch"]
                peer.sendall(frame(8, struct.pack("!IIhh", 7, 3, 100, 75)))
                peer.sendall(frame(9, bytes((1, 3))))                     # VEHICLE_STATUS CONTROLLED/FRESH_CONTROL
                st = wait_status(drive_port, lambda s: s["telemetry"].get("valid") and s["vehicle_status"].get("valid"),
                                 "telemetry + vehicle_status")
                tele = st["telemetry"]
                assert (tele["seq"], tele["applied_throttle"], tele["applied_steering"],
                        tele["last_applied_control_seq"]) == (7, 100, 75, 3) and tele["age_ms"] >= 0, st
                assert st["vehicle_status"]["control_mode"] == 1 and st["vehicle_status"]["reason"] == 3, st
                assert st["intent"]["publishing"] is False, "local intent must not claim remote CONTROLLED"

                # --- F07/F09: SAFE with CONTROL_TIMEOUT retires ordinary publication locally ---
                code, body = do_set(drive_port, 40, 0, epoch=e_armed)
                assert code == 200, (code, body)
                receive_until(peer, 5)
                peer.sendall(frame(9, bytes((0, 5))))                     # SAFE / CONTROL_TIMEOUT
                st = wait_status(drive_port, lambda s: s["op"] == "stopped", "retired after vehicle SAFE")
                assert st["epoch"] != e_armed and st["intent"]["publishing"] is False, st
                code, body = do_set(drive_port, 40, 0)
                assert code == 409 and body["error"] == "not_armed", (code, body)
                # drain whatever CONTROL frames were already in flight; no further ones may appear.
                while no_frame(peer, 0.3) is not None:
                    pass

                # --- F04: UNSTOP then STOP: the STOP wins; a late UNSTOP of the old epoch is refused ---
                st = status_json(drive_port)
                e_pre = st["epoch"]
                code, body = do_unstop(drive_port, epoch=e_pre)
                assert code == 202, (code, body)
                code, body = do_stop(drive_port)
                assert code == 200 and body["result"] == "stopped" and body["epoch"] != e_pre, (code, body)
                code, body = do_unstop(drive_port, epoch=e_pre)           # "late" UNSTOP of the revoked epoch
                assert code == 409 and body["error"] == "stale_epoch", (code, body)
                st = status_json(drive_port)
                assert st["op"] == "stopped"
                # Wire order: UNSTOP then STOP, never a second UNSTOP after the STOP.
                seen = []
                cancelled_unstop_seq = None
                while True:
                    f = no_frame(peer, 0.4)
                    if f is None:
                        break
                    seen.append(f[0])
                    if f[0] == 11:
                        cancelled_unstop_seq = struct.unpack("!I", f[1])[0]
                assert 11 in seen and 7 in seen and seen.index(11) < seen.index(7) and seen.count(11) == 1, seen
                # A late UNSTOP_RESULT for the cancelled UNSTOP cannot arm the vehicle.
                peer.sendall(frame(12, struct.pack("!IB", cancelled_unstop_seq, 0)))
                time.sleep(0.2)
                assert status_json(drive_port)["op"] == "stopped"

                # A Web arm outliving the source lease cannot use an otherwise
                # correlated result that arrives within the longer wire wait.
                code, body = do_unstop(drive_port)
                assert code == 202, (code, body)
                old_arm, _ = receive_until(peer, 11)
                stopped, _ = receive_until(peer, 7)
                assert struct.unpack("!IB", stopped)[1] == 3
                peer.sendall(frame(12, old_arm + b"\0"))
                assert do_set(drive_port, 40, 0)[0] == 409
                assert status_json(drive_port)["op"] == "stopped"

                code, body = do_unstop(drive_port)
                assert code == 202, (code, body)
                pending, _ = receive_until(peer, 11)
                peer.sendall(frame(9, bytes((0, 6))) + frame(12, pending + b"\0"))
                wait_status(drive_port, lambda s: s["vehicle_status"].get("reason") == 6, "fault during arm")
                assert status_json(drive_port)["op"] == "stopped", "fault allowed canceled UNSTOP OK"

                # --- vehicle goes OFFLINE: feedback cleared, unstop refused with a clear reason ---
                peer.sendall(frame(8, struct.pack("!IIhh", 9, 4, 10, 10)))
                wait_status(drive_port, lambda s: s["telemetry"].get("valid"), "telemetry before offline")
                e_before = status_json(drive_port)["epoch"]
                peer.sendall(frame(4, b"\0\2"))
                st = wait_status(drive_port, lambda s: s["peer"] == "offline", "peer offline")
                assert st["telemetry"] == {"valid": False} and st["vehicle_status"] == {"valid": False}, st
                assert st["epoch"] != e_before, "peer offline must revoke authority"
                code, body = do_unstop(drive_port)
                assert code == 409 and body["error"] == "offline", (code, body)

                # --- RX direction: a CONTROL_STATE sent TO the controller is a protocol violation and ends the session ---
                peer.sendall(frame(5, struct.pack("!Ihh", 1, 0, 0)))
                proc.wait(timeout=5)
        finally:
            out, err = terminate(proc)
    assert "[WEB DRIVE]" in out, out
    assert "[VIỄN TRẮC]" not in out, "telemetry must not be printed per frame in Web Drive mode"
    assert "[STDIN]" in out and "Web Drive" in out, out
    assert "[LEASE]" in out, out
    assert "sai chiều" in err, err
    print("PASS drive: HTTP -> state machine -> wire frames; epoch/lease/idle/STOP ordering; RX direction check")


def scenario_startup_refusals(binary):
    port = free_port()
    cases = [
        ("no token", ["--drive-port", str(port)], "no-token", "VCTL_DRIVE_TOKEN"),
        ("short token", ["--drive-port", str(port)], {"VCTL_DRIVE_TOKEN": "short"}, "VCTL_DRIVE_TOKEN"),
        ("token with space", ["--drive-port", str(port)], {"VCTL_DRIVE_TOKEN": "has a space in the token"}, "VCTL_DRIVE_TOKEN"),
        ("origin without port", ["--drive-allow-origin", DASHBOARD_ORIGIN], None, "--drive-allow-origin"),
        ("bad origin", ["--drive-port", str(port), "--drive-allow-origin", "http://x/path"], None, "--drive-allow-origin"),
        ("bad port", ["--drive-port", "0"], None, "--drive-port"),
        ("port overflow", ["--drive-port", "4294967297"], None, "--drive-port"),
        ("lease too small", ["--input-lease-ms", "99"], None, "--input-lease-ms"),
        ("lease overflow", ["--input-lease-ms", "4294967396"], None, "--input-lease-ms"),
        ("idle overflow", ["--operator-idle-ms", "4294967296"], None, "--operator-idle-ms"),
        ("idle partial token", ["--operator-idle-ms", "12ms"], None, "--operator-idle-ms"),
        ("server port overflow", ["--port", "65536"], None, "--port"),
    ]
    for name, extra, env_extra, needle in cases:
        proc, _ = start_controller(binary, 9, 0, extra_args=extra, env_extra=env_extra)
        out, err = proc.communicate(timeout=5)
        err = err.decode("utf-8", "replace")
        assert proc.returncode == 1, (name, proc.returncode, err)
        assert needle in err, (name, err)

    # Drive port already in use => refuse to start, do not run without Web Drive silently.
    with socket.socket() as blocker:
        blocker.bind(("127.0.0.1", 0))
        blocker.listen(1)
        with socket.socket() as mock:
            mock.bind(("127.0.0.1", 0))
            mock.listen(1)
            proc, _ = start_controller(binary, mock.getsockname()[1], blocker.getsockname()[1])
            out, err = proc.communicate(timeout=5)
            assert proc.returncode == 1 and b"Web Drive" in err, (proc.returncode, err)
    print("PASS startup refusals: missing/short/invalid token, bad origin/port, port in use")


def scenario_preauth_rx_phase(binary):
    # PROTOCOL §25.2: Server may send ERROR while still authenticating, then close. The Controller must
    # surface it (not drop it as "application message before auth"), while TELEMETRY before auth is ignored.
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        proc, key = start_controller(binary, listener.getsockname()[1], free_port())
        try:
            peer, _ = listener.accept()
            peer.settimeout(5)
            peer.sendall(frame(1, secrets.token_bytes(32)))          # AUTH_CHALLENGE -> Authenticating
            kind, _ = receive(peer)
            assert kind == 2, kind
            peer.sendall(frame(8, struct.pack("!IIhh", 1, 0, 0, 0)))  # TELEMETRY before AUTH_RESULT: ignored
            peer.sendall(frame(10, bytes([1, 2])))                   # ERROR during auth: must be reported
            time.sleep(0.4)
            peer.close()
            proc.wait(timeout=5)
        finally:
            out, err = terminate(proc)
    assert "[LỖI SERVER]" in out, out
    assert "trước khi xác thực xong" in out, out
    assert "sai chiều" not in err, err
    print("PASS pre-auth RX phase: ERROR during authentication reported, early TELEMETRY ignored")


def scenario_eof_without_drive_still_ends_session(binary):
    # Backward compatibility: no --drive-port => stdin EOF still stops and exits, as before.
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        proc, key = start_controller(binary, listener.getsockname()[1], 0)
        try:
            # stdin is already at EOF: the controller must stop and exit without needing the Server to speak.
            out, err = proc.communicate(timeout=5)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.communicate()
    text = out.decode("utf-8", "replace")
    assert proc.returncode == 0, proc.returncode
    assert "kết thúc phiên an toàn" in text, text
    assert "[WEB DRIVE]" not in text
    print("PASS backward compatibility: without --drive-port stdin EOF still ends the session")


def scenario_watchdog_safe_and_lease_expiry_order(binary):
    drive_port = free_port()
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        proc, key = start_controller(binary, listener.getsockname()[1], drive_port)
        try:
            peer = authenticate(listener, key)
            with peer:
                st = arm_vehicle(drive_port, peer)
                e_armed = st["epoch"]
                code, body = do_set(drive_port, 40, 0, epoch=e_armed)
                assert code == 200 and body["result"] == "publishing", (code, body)
                payload, _ = receive_until(peer, 5)
                last_seq = struct.unpack("!Ihh", payload)[0]

                proc.send_signal(signal.SIGSTOP)
                try:
                    proc_status = f"/proc/{proc.pid}/status"
                    deadline = time.monotonic() + 1.0
                    while time.monotonic() < deadline:
                        with open(proc_status, "r", encoding="utf-8") as fh:
                            if any(line.startswith("State:\tT") for line in fh):
                                break
                        time.sleep(0.01)
                    else:
                        raise AssertionError("controller did not enter stopped state")
                    # Vehicle watchdog reports SAFE/CONTROL_TIMEOUT while paused, and the
                    # 300 ms Web Drive lease expires (< 2000 ms CLI idle).
                    peer.sendall(frame(9, bytes((0, 5))) +
                                 frame(8, struct.pack("!IIhh", 10, last_seq, 0, 0)))
                    time.sleep(0.35)
                finally:
                    proc.send_signal(signal.SIGCONT)

                # Monotonic lease expiry must still emit STOP(OPERATOR_IDLE) on resume,
                # and no CONTROL_STATE may follow STOP.
                stop_payload, _ = receive_until(peer, 7)
                stop_seq, stop_reason = struct.unpack("!IB", stop_payload)
                assert stop_seq > last_seq and stop_reason == 3, (stop_seq, last_seq, stop_reason)
                assert no_frame(peer, 0.2) is None, "CONTROL_STATE emitted after lease-expiry STOP"
                st_mid = status_json(drive_port)
                assert st_mid["op"] == "stopped" and st_mid["vehicle_status"].get("reason") == 5, st_mid

                # Vehicle processes STOP(OPERATOR_IDLE) and reports SAFE/EXPLICIT_STOP(4).
                peer.sendall(frame(9, bytes((0, 4))) +
                             frame(8, struct.pack("!IIhh", 11, last_seq, 0, 0)))
                st = wait_status(
                    drive_port,
                    lambda s: (s["op"] == "stopped" and not s["stop_pending"] and
                               s["vehicle_status"].get("valid") and
                               s["vehicle_status"].get("control_mode") == 0 and
                               s["vehicle_status"].get("reason") == 4 and
                               s["telemetry"].get("valid") and
                               s["telemetry"].get("applied_throttle") == 0 and
                               s["telemetry"].get("applied_steering") == 0),
                    "converged SAFE/EXPLICIT_STOP after watchdog + lease-expiry STOP",
                )
                assert st["epoch"] != e_armed, st
                code, body = do_set(drive_port, 40, 0, epoch=e_armed)
                assert code == 409 and body["error"] == "stale_epoch", (code, body)
                assert no_frame(peer, 0.2) is None, "stale epoch produced wire frame"
        finally:
            terminate(proc)
    print("PASS watchdog + lease expiry order: STOP(OPERATOR_IDLE) emitted on resume; "
          "SAFE/EXPLICIT_STOP(4) converged; stale epoch rejected")


if __name__ == "__main__":
    assert len(sys.argv) == 2, "usage: test_controller_web_drive.py build/bin/vctl-controller"
    scenario_startup_refusals(sys.argv[1])
    scenario_eof_without_drive_still_ends_session(sys.argv[1])
    scenario_preauth_rx_phase(sys.argv[1])
    scenario_drive(sys.argv[1])
    scenario_watchdog_safe_and_lease_expiry_order(sys.argv[1])
    print("test_controller_web_drive: ALL 5 SCENARIOS PASSED (mock Server only; NOT real Server/Agent/browser E2E)")
