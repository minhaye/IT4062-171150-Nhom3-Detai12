#!/usr/bin/env python3
"""Bounded localhost production CLI / mock Server timeout smoke, NOT E2E.

Exact deadlines/partial TX use fake-clock C++ tests. Here remote full-frame
observation is only an approximation of local send time (0.85--2.5s tolerance).
The paused case synchronizes a later event-loop turn before stopping the child;
remote receipt alone cannot prove its post-send completion callback has run.
Run: python3 tests/test_controller_i05c_cli.py build/bin/vctl-controller
"""

import hashlib
import hmac
import json
import os
import pty
import secrets
import select
import signal
import socket
import struct
import subprocess
import sys
import time

from test_controller_i05b_cli import frame, read_pty, receive, wait_for_online


def describe_stream(data):
    """Diagnostic only: never consume/accept unexpected TX as a test success."""
    frames = []
    rest = data
    sizes = {5: 8, 7: 5, 11: 4, 12: 5}
    while len(rest) >= 8:
        if rest[:5] != b"VCTL\x03":
            return dict(classification="unexpected data", frames=frames, remainder_hex=rest.hex())
        kind, size = rest[5], struct.unpack("!H", rest[6:8])[0]
        if size > 256:
            return dict(classification="unexpected data", frames=frames, remainder_hex=rest.hex())
        if len(rest) < 8 + size:
            break
        payload = rest[8:8 + size]
        decoded = dict(type=kind, payload_hex=payload.hex())
        if kind in sizes and size == sizes[kind]:
            decoded["sequence"] = struct.unpack("!I", payload[:4])[0]
            if kind == 5:
                decoded["throttle"], decoded["steering"] = struct.unpack("!hh", payload[4:])
            elif kind in (7, 12):
                decoded["reason" if kind == 7 else "result"] = payload[4]
        frames.append(decoded)
        rest = rest[8 + size:]
    return dict(classification="partial frame" if rest else "valid frame(s)",
                frames=frames, remainder_hex=rest.hex())


def wait_for_post_send_turn(process, master):
    # Remote receipt can precede send() returning / the completion clock sample.
    # A newly requested help response is processed on a later loop turn, after
    # ControllerTx::send_one has marked the full UNSTOP send. Help changes no
    # operator state, desired input or activity deadline. No production hooks.
    process.stdin.write(b"help\n")
    process.stdin.flush()
    output = bytearray()
    deadline = time.monotonic() + 0.5
    marker = "HƯỚNG DẪN LỆNH ĐIỀU KHIỂN".encode("utf-8")
    while marker not in output:
        remaining = deadline - time.monotonic()
        assert remaining > 0, "post-send event-loop synchronization expired"
        readable, _, _ = select.select([master], [], [], remaining)
        assert readable, "no post-send help response"
        chunk = os.read(master, 4096)
        assert chunk, "CLI EOF before post-send help response"
        output.extend(chunk)
    return bytes(output)


def scenario(binary, late_readable):
    events = []
    initial = b""
    synchronized = b""
    out = b""
    observed_full = None
    def event(label, **details):
        events.append(dict(event=label, monotonic_ns=time.monotonic_ns(), **details))
    key = secrets.token_bytes(32)  # Ephemeral mock PSK, never logged/stored.
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        master, slave = pty.openpty()
        try:
            process = subprocess.Popen(
                [binary, "--host", "127.0.0.1", "--port", str(listener.getsockname()[1]),
                 "--id", "controller_i05c_mock"],
                stdin=subprocess.PIPE, stdout=slave, stderr=subprocess.PIPE,
                env=dict(os.environ, VCTL_PSK_HEX=key.hex()))
        finally:
            os.close(slave)
        try:
            peer, _ = listener.accept()
            with peer:
                peer.settimeout(3)
                nonce = secrets.token_bytes(32)
                peer.sendall(frame(1, nonce))
                kind, payload = receive(peer)
                assert kind == 2 and len(payload) == 64
                assert payload[:32] == b"controller_i05c_mock".ljust(32, b"\0")
                assert hmac.compare_digest(payload[32:], hmac.digest(key, nonce + payload[:32], hashlib.sha256))
                peer.sendall(frame(3, b"\0") + frame(4, b"\1\1"))
                initial = wait_for_online(master)
                process.stdin.write(b"unstop\nset 80 -40\n")
                process.stdin.flush()
                assert receive(peer) == (11, struct.pack("!I", 1))
                observed_full = time.monotonic()
                event("remote UNSTOP full frame", type=11, sequence=1, payload_hex="00000001")
                if late_readable:
                    synchronized = wait_for_post_send_turn(process, master)
                    event("post-send event-loop turn observed")
                    # Force timer-vs-readable ordering: pause the actual process,
                    # then queue matching OK and new stdin past the deadline.
                    # This is deliberately observational, not an exact clock test.
                    os.kill(process.pid, signal.SIGSTOP)
                    event("SIGSTOP requested")
                    _, status = os.waitpid(process.pid, os.WUNTRACED)
                    assert os.WIFSTOPPED(status) and os.WSTOPSIG(status) == signal.SIGSTOP
                    event("SIGSTOP confirmed")
                    time.sleep(1.15)
                    peer.sendall(frame(12, struct.pack("!IB", 1, 0)))
                    event("matching OK queued")
                    process.stdin.write(b"set 90 40\nunstop\n")
                    process.stdin.flush()
                    os.kill(process.pid, signal.SIGCONT)
                    event("SIGCONT requested")
                # No STOP, retry UNSTOP, ordinary control, or partial bytes may
                # follow the complete request; timeout must close the session.
                closure = "EOF"
                try:
                    unexpected = peer.recv(4096)
                    event("peer receive", bytes_hex=unexpected.hex(),
                          stream=describe_stream(unexpected) if unexpected else {"classification": "EOF"})
                    assert unexpected == b"", "unexpected TX after pending UNSTOP: " + unexpected.hex()
                except ConnectionResetError:
                    # Linux may reset on close with the deliberately unread OK.
                    # No returned bytes is still required; withheld case is EOF.
                    assert late_readable, "reset without deliberately queued RX"
                    closure = "RST (unread late OK)"
                    event("peer reset", classification="RST without returned bytes")
                elapsed = time.monotonic() - observed_full
                assert 0.85 <= elapsed <= 2.5, f"closure outside smoke tolerance: {elapsed:.3f}s"
                _, err = process.communicate(timeout=5)
                out = synchronized + read_pty(master)
                assert process.returncode == 0  # Existing exit-status convention.
                assert not err, err.decode("utf-8")
                assert out.count(b"[UNSTOP TIMEOUT]") == 1
                assert b"local STOPPED, desired (0,0)" in out
                assert b"TCP session closed; fresh authentication and explicit human UNSTOP required" in out
                assert b"Vehicle actuation/STOP application is not confirmed" in out
                assert b"ARMED" not in out
                # Process exits; no reconnect framework or automatic reuse.
                listener.settimeout(0.15)
                try:
                    extra, _ = listener.accept()
                except socket.timeout:
                    pass
                else:
                    extra.close()
                    raise AssertionError("unexpected automatic reconnect")
                label = "late matching OK + ready stdin after SIGSTOP" if late_readable else "result withheld"
                print(f"[I05C CLI/mock TCP: {label}; {closure} {elapsed:.3f}s after remote full-frame observation; exit=0]")
                print((initial + out).decode("utf-8"), end="")
        except BaseException:
            # Preserve the failing child's output as well as the exact first
            # unexpected recv chunk (which may be only a frame prefix).
            if process.poll() is None:
                process.kill()
            _, err = process.communicate(timeout=5)
            out = out or synchronized + read_pty(master)
            event("failure child capture", returncode=process.returncode,
                  stdout=(initial + out).decode("utf-8", errors="replace"),
                  stderr=err.decode("utf-8", errors="replace"))
            raise
        finally:
            print("[I05C diagnostics] " + json.dumps(dict(
                late_readable=late_readable, remote_full_monotonic=observed_full,
                events=events), ensure_ascii=False), flush=True)
            if process.poll() is None:
                process.kill()
                process.communicate(timeout=5)
            os.close(master)


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Safety smoke requires Python assertions enabled")
    assert len(sys.argv) == 2
    for late in (False, True):
        scenario(sys.argv[1], late)
    print("I05C CLI/mock-TCP smoke PASS: timeout closure, neutral diagnostics, late OK cannot arm; NOT E2E")
