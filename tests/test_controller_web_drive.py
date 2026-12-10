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
                assert st["op"] == "stopped" and st["telemetry"] is None, st

                # --- Rejected requests never reach the wire or the state machine ---
                code, _, _ = http_request(drive_port, "POST", "/api/drive", {"action": "unstop"}, token=None)
                assert code == 401, code
                code, _, _ = http_request(drive_port, "POST", "/api/drive", {"action": "unstop"}, token="x" * 24)
                assert code == 401, code
                code, _, _ = http_request(drive_port, "POST", "/api/drive", {"action": "unstop"},
                                          origin="http://evil.example")
                assert code == 403, code
                code, _, _ = http_request(drive_port, "POST", "/api/drive", {"action": "unstop"},
                                          host="evil.example:80")
                assert code == 403, code
                code, _, _ = http_request(drive_port, "POST", "/api/drive", b"nope", content_type="text/plain")
                assert code == 415, code
                code, _, _ = http_request(drive_port, "POST", "/api/drive", {"action": "set", "throttle": 101, "steering": 0})
                assert code == 400, code
                code, _, _ = http_request(drive_port, "POST", "/api/drive", {"action": "quit"})
                assert code == 400, code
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

                # --- set before UNSTOP is refused by the state machine itself ---
                code, _, raw = http_request(drive_port, "POST", "/api/drive", {"action": "set", "throttle": 50, "steering": 0})
                assert code == 409 and json.loads(raw)["error"] == "not_armed", (code, raw)

                # --- UNSTOP -> exact wire frame, then ARMED after a matching result ---
                code, _, raw = http_request(drive_port, "POST", "/api/drive", {"action": "unstop"})
                assert code == 202 and json.loads(raw)["result"] == "unstop_sent", (code, raw)
                kind, payload = receive(peer)
                # No frame may have been produced by the rejected requests above.
                assert (kind, payload) == (11, struct.pack("!I", 1)), (kind, payload)
                wait_status(drive_port, lambda s: s["op"] == "waiting_unstop_result", "waiting_unstop_result")
                code, _, raw = http_request(drive_port, "POST", "/api/drive", {"action": "unstop"})
                assert code == 409 and json.loads(raw)["error"] == "not_stopped", (code, raw)
                peer.sendall(frame(12, struct.pack("!IB", 1, 0)))
                wait_status(drive_port, lambda s: s["op"] == "armed_wait_input", "armed_wait_input")

                # --- set -> controller publishes CONTROL_STATE at its own cadence ---
                code, _, raw = http_request(drive_port, "POST", "/api/drive", {"action": "set", "throttle": 50, "steering": -75})
                assert code == 200 and json.loads(raw)["result"] == "publishing", (code, raw)
                payload, skipped = receive_until(peer, 5)
                seq, throttle, steering = struct.unpack("!Ihh", payload)
                assert (seq, throttle, steering) == (2, 50, -75), (seq, throttle, steering)
                code, _, raw = http_request(drive_port, "POST", "/api/drive", {"action": "set", "throttle": 100, "steering": 75})
                assert code == 200 and json.loads(raw)["result"] == "updated", (code, raw)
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

                # --- telemetry is exposed via /api/status and NOT spammed on stdout ---
                peer.sendall(frame(8, struct.pack("!IIhh", 7, 3, 100, 75)))
                st = wait_status(drive_port, lambda s: s["telemetry"] is not None, "telemetry")
                assert st["telemetry"] == {"seq": 7, "applied_throttle": 100, "applied_steering": 75,
                                           "last_applied_control_seq": 3}, st

                # --- STOP: neutral state, STOP frame on the wire, CONTROL stream ends ---
                code, _, raw = http_request(drive_port, "POST", "/api/drive", {"action": "stop"})
                assert code == 200 and json.loads(raw)["result"] == "stopped", (code, raw)
                payload, _ = receive_until(peer, 7)
                stop_seq, reason = struct.unpack("!IB", payload)
                assert stop_seq > seq and reason == 1, (stop_seq, seq, reason)
                st = status_json(drive_port)
                assert st["op"] == "stopped" and st["throttle"] == 0 and st["steering"] == 0, st
                peer.settimeout(0.4)
                try:
                    extra = receive(peer)
                except socket.timeout:
                    extra = None
                peer.settimeout(5)
                assert extra is None, f"frame sent after STOP: {extra}"

                # --- operator-idle rule is unchanged: 2 s after UNSTOP with no input => STOP (reason 3) ---
                code, _, _ = http_request(drive_port, "POST", "/api/drive", {"action": "unstop"})
                assert code == 202, code
                payload = receive(peer)
                assert payload[0] == 11
                unstop_seq = struct.unpack("!I", payload[1])[0]
                peer.sendall(frame(12, struct.pack("!IB", unstop_seq, 0)))
                wait_status(drive_port, lambda s: s["op"] == "armed_wait_input", "re-armed")
                started = time.monotonic()
                peer.settimeout(IDLE_MS / 1000 + 3)
                payload, _ = receive_until(peer, 7)
                elapsed = time.monotonic() - started
                peer.settimeout(5)
                idle_seq, idle_reason = struct.unpack("!IB", payload)
                assert idle_reason == 3, f"expected OPERATOR_IDLE(3), got {idle_reason}"
                assert 1.0 <= elapsed <= IDLE_MS / 1000 + 1.5, f"idle STOP after {elapsed:.2f}s"
                assert wait_status(drive_port, lambda s: s["op"] == "stopped", "stopped after idle")["op"] == "stopped"
                code, _, raw = http_request(drive_port, "POST", "/api/drive", {"action": "set", "throttle": 10, "steering": 0})
                assert code == 409 and json.loads(raw)["error"] == "not_armed", (code, raw)

                # --- vehicle goes OFFLINE: unstop refused with a clear reason ---
                peer.sendall(frame(4, b"\0\2"))
                wait_status(drive_port, lambda s: s["peer"] == "offline", "peer offline")
                code, _, raw = http_request(drive_port, "POST", "/api/drive", {"action": "unstop"})
                assert code == 409 and json.loads(raw)["error"] == "offline", (code, raw)
        finally:
            out, err = terminate(proc)
    assert "[WEB DRIVE]" in out, out
    assert "[VIỄN TRẮC]" not in out, "telemetry must not be printed per frame in Web Drive mode"
    assert "[STDIN]" in out and "Web Drive" in out, out
    print("PASS drive: HTTP -> state machine -> wire frames; idle rule intact; rejected requests inert")


def scenario_startup_refusals(binary):
    port = free_port()
    cases = [
        ("no token", ["--drive-port", str(port)], "no-token", "VCTL_DRIVE_TOKEN"),
        ("short token", ["--drive-port", str(port)], {"VCTL_DRIVE_TOKEN": "short"}, "VCTL_DRIVE_TOKEN"),
        ("token with space", ["--drive-port", str(port)], {"VCTL_DRIVE_TOKEN": "has a space in the token"}, "VCTL_DRIVE_TOKEN"),
        ("origin without port", ["--drive-allow-origin", DASHBOARD_ORIGIN], None, "--drive-allow-origin"),
        ("bad origin", ["--drive-port", str(port), "--drive-allow-origin", "http://x/path"], None, "--drive-allow-origin"),
        ("bad port", ["--drive-port", "0"], None, "--drive-port"),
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


if __name__ == "__main__":
    assert len(sys.argv) == 2, "usage: test_controller_web_drive.py build/bin/vctl-controller"
    scenario_startup_refusals(sys.argv[1])
    scenario_eof_without_drive_still_ends_session(sys.argv[1])
    scenario_drive(sys.argv[1])
    print("test_controller_web_drive: ALL 3 SCENARIOS PASSED (mock Server only; NOT real Server/Agent/browser E2E)")
