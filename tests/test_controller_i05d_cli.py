#!/usr/bin/env python3
"""Real Controller CLI / localhost mock Server lifecycle smoke, NOT E2E.

Partial sends and exact deadlines are controlled by the C++ unit tests, not
inferred from TCP timing here. Run separately with build/bin/vctl-controller.
"""

import hashlib
import hmac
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

from test_controller_i05b_cli import frame, read_pty, receive


def wait_output(master, marker):
    data = bytearray()
    deadline = time.monotonic() + 5
    while marker not in data:
        remaining = deadline - time.monotonic()
        assert remaining > 0, f"CLI did not print {marker!r}"
        readable, _, _ = select.select([master], [], [], remaining)
        assert readable, f"CLI output wait expired for {marker!r}"
        chunk = os.read(master, 4096)
        assert chunk, "unexpected PTY EOF"
        data.extend(chunk)
    return bytes(data)


def command(process, text):
    process.stdin.write(text)
    process.stdin.flush()


def silent(peer):
    readable, _, _ = select.select([peer], [], [], 0.15)
    assert not readable, "unexpected TX/closure after OFFLINE/ONLINE"


def scenario(binary, mode):
    key = secrets.token_bytes(32)  # Ephemeral mock credential; never archived.
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        master, slave = pty.openpty()
        try:
            process = subprocess.Popen(
                [binary, "--host", "127.0.0.1", "--port", str(listener.getsockname()[1]),
                 "--id", "controller_i05d_mock", "--operator-idle-ms", "10000"],
                stdin=subprocess.PIPE, stdout=slave, stderr=subprocess.PIPE,
                env=dict(os.environ, VCTL_PSK_HEX=key.hex()))
        finally:
            os.close(slave)
        transcript = bytearray()
        try:
            peer, _ = listener.accept()
            with peer:
                peer.settimeout(5)
                nonce = secrets.token_bytes(32)
                peer.sendall(frame(1, nonce))
                kind, payload = receive(peer)
                assert kind == 2 and len(payload) == 64
                assert payload[:32] == b"controller_i05d_mock".ljust(32, b"\0")
                assert hmac.compare_digest(payload[32:], hmac.digest(key, nonce + payload[:32], hashlib.sha256))
                peer.sendall(frame(3, b"\0") + frame(4, b"\1\1"))
                transcript.extend(wait_output(master, b"ONLINE!"))
                highest = 0
                if mode != "queued UNSTOP behind STOP":
                    command(process, b"unstop\n")
                    assert receive(peer) == (11, struct.pack("!I", 1))
                    highest = 1
                    if mode == "publishing":
                        peer.sendall(frame(12, struct.pack("!IB", 1, 0)))
                        transcript.extend(wait_output(master, b"ARMED!"))
                        command(process, b"set 65 -25\n")
                        kind, payload = receive(peer)
                        assert kind == 5
                        highest, throttle, steering = struct.unpack("!Ihh", payload)
                        assert highest > 1 and (throttle, steering) == (65, -25)

                # Confirm the child is paused before making both stdin and RX
                # ready. This forces queue insertion before RX dispatch in the
                # existing CLI loop, without depending on a short sleep.
                os.kill(process.pid, signal.SIGSTOP)
                _, status = os.waitpid(process.pid, os.WUNTRACED)
                assert os.WIFSTOPPED(status)
                if mode == "queued UNSTOP behind STOP":
                    command(process, b"stop\nunstop\n")
                peer.sendall(frame(4, b"\0\2") + frame(4, b"\1\1") +
                             frame(12, struct.pack("!IB", 2 if highest == 0 else 1, 0)))
                os.kill(process.pid, signal.SIGCONT)
                transition = wait_output(master, b"ONLINE!")
                assert b"OFFLINE!" in transition
                assert b"ARMED!" not in transition
                transcript.extend(transition)

                if mode == "queued UNSTOP behind STOP":
                    assert receive(peer) == (7, struct.pack("!IB", 1, 1))
                    highest = 2  # Retired zero-byte UNSTOP still consumed seq=2.
                elif mode == "publishing":
                    # Already kernel-accepted pre-OFFLINE controls cannot be
                    # retracted. Drain those; no continued publication is allowed.
                    deadline = time.monotonic() + 1
                    while select.select([peer], [], [], 0.1)[0]:
                        assert time.monotonic() < deadline, "publication did not stop"
                        kind, payload = receive(peer)
                        assert kind == 5
                        seq, throttle, steering = struct.unpack("!Ihh", payload)
                        assert seq > highest and (throttle, steering) == (65, -25)
                        highest = seq
                silent(peer)
                command(process, b"set 90 90\n")
                transcript.extend(wait_output(master, "Xe đang bị khóa".encode()))
                silent(peer)
                command(process, b"unstop\nset 80 -80\n")
                kind, payload = receive(peer)
                assert kind == 11
                fresh_seq = struct.unpack("!I", payload)[0]
                assert fresh_seq > highest, "Vehicle-only reconnect reset command sequence"
                peer.sendall(frame(12, struct.pack("!IB", fresh_seq - 1, 0)))
                silent(peer)  # Old OK must not arm; queued set was rejected.
                peer.sendall(frame(12, struct.pack("!IB", fresh_seq, 0)))
                transcript.extend(wait_output(master, b"ARMED!"))
                silent(peer)  # Matching OK still requires NEW committed input.
                command(process, b"set -20 15\n")
                kind, payload = receive(peer)
                assert kind == 5
                seq, throttle, steering = struct.unpack("!Ihh", payload)
                assert seq > fresh_seq and (throttle, steering) == (-20, 15)
                command(process, b"quit\n")
                _, err = process.communicate(timeout=5)
                transcript.extend(read_pty(master))
                assert process.returncode == 0 and not err, err.decode("utf-8")
                assert b"Vehicle STOP application is not confirmed" in transcript
                print(f"[I05D CLI/mock TCP: {mode}; live session; fresh UNSTOP seq={fresh_seq}, control seq={seq}; exit=0]")
                print(transcript.decode("utf-8"), end="")
        finally:
            if process.poll() is None:
                os.kill(process.pid, signal.SIGCONT)
                process.kill()
                process.communicate(timeout=5)
            os.close(master)


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Safety smoke requires Python assertions enabled")
    assert len(sys.argv) == 2
    for case in ("pending fully sent UNSTOP", "publishing", "queued UNSTOP behind STOP"):
        scenario(sys.argv[1], case)
    print("I05D CLI/mock-TCP smoke PASS: OFFLINE cancellation, inert ONLINE, STOP order, continued sequence, fresh input; NOT E2E")
