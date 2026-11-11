#!/usr/bin/env python3
"""Focused real CLI / mock Server smoke; NOT a partial-write or E2E test.

The deterministic partial-write/error coverage is in test_controller.cpp.
This checks that the production stdin/poll/TX wiring uses that scheduler.
Run: python3 tests/test_controller_i05b_cli.py build/bin/vctl-controller
"""

import errno
import hashlib
import hmac
import os
import pty
import secrets
import select
import socket
import struct
import subprocess
import sys
import time


def frame(kind, payload):
    return b"VCTL" + bytes((3, kind)) + struct.pack("!H", len(payload)) + payload


def receive_exact(peer, length):
    data = bytearray()
    while len(data) < length:
        chunk = peer.recv(length - len(data))
        assert chunk, "unexpected CLI EOF"
        data.extend(chunk)
    return bytes(data)


def receive(peer):
    header = receive_exact(peer, 8)
    assert header[:5] == b"VCTL\x03", "bad frame boundary/version"
    length = struct.unpack("!H", header[6:])[0]
    assert length <= 256
    return header[5], receive_exact(peer, length)


def scenario(binary, overflow):
    # Ephemeral throwaway mock credential, never printed or stored.
    key = secrets.token_bytes(32)
    env = dict(os.environ, VCTL_PSK_HEX=key.hex())
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        master, slave = pty.openpty()
        try:
            process = subprocess.Popen(
                [binary, "--host", "127.0.0.1", "--port", str(listener.getsockname()[1]),
                 "--id", "controller_i05b_mock", "--operator-idle-ms", "10000"],
                stdin=subprocess.PIPE, stdout=slave, stderr=subprocess.PIPE, env=env)
        finally:
            os.close(slave)
        try:
            peer, _ = listener.accept()
            with peer:
                peer.settimeout(5)
                nonce = secrets.token_bytes(32)
                peer.sendall(frame(1, nonce))
                kind, payload = receive(peer)
                assert kind == 2 and len(payload) == 64
                assert payload[:32] == b"controller_i05b_mock".ljust(32, b"\0")
                assert hmac.compare_digest(payload[32:], hmac.digest(key, nonce + payload[:32], hashlib.sha256))
                peer.sendall(frame(3, b"\0") + frame(4, b"\1\1"))
                # Synchronize on actual ONLINE processing, not on sleep/timing.
                initial_output = wait_for_online(master)
                if overflow:
                    process.stdin.write(b"stop\n" * 18) # current + 16 queued + overflow
                    process.stdin.flush()
                    assert peer.recv(1) == b"", "overflow must close, not continue stream"
                    _, err = process.communicate(timeout=5)
                    out = read_pty(master)
                    assert process.returncode == 0 # Existing CLI exit-status convention.
                    assert b"Cannot retain required frame" in err
                    assert b"delivery is unconfirmed" in err
                    assert b"local STOPPED" in out
                else:
                    process.stdin.write(b"unstop\n")
                    process.stdin.flush()
                    assert receive(peer) == (11, struct.pack("!I", 1))
                    # One atomic pipe write; both commands are processed before
                    # the next socket-send step. A zero-byte STOP must survive.
                    process.stdin.write(b"stop\nunstop\n")
                    process.stdin.flush()
                    assert receive(peer) == (7, struct.pack("!IB", 2, 1))
                    assert receive(peer) == (11, struct.pack("!I", 3))
                    process.stdin.write(b"stop\n")
                    process.stdin.flush()
                    assert receive(peer) == (7, struct.pack("!IB", 4, 1))
                    process.stdin.write(b"quit\n")
                    process.stdin.flush()
                    _, err = process.communicate(timeout=5)
                    out = read_pty(master)
                    assert process.returncode == 0 and not err
                    assert b"Vehicle STOP application is not confirmed" in out
                print("[CLI mock-TCP scenario: " + ("overflow" if overflow else "ordered STOP/UNSTOP") + "]")
                print((initial_output + out).decode("utf-8"), end="")
                print("[captured CLI stderr; overflow diagnostic is expected]")
                print(err.decode("utf-8"), end="")
        finally:
            if process.poll() is None:
                process.kill()
                process.communicate(timeout=5)
            os.close(master)


def read_pty(master):
    data = bytearray()
    while True:
        try:
            chunk = os.read(master, 4096)
        except OSError as error:
            if error.errno == errno.EIO:
                break # Linux PTY EOF after child closes its slave.
            raise
        if not chunk:
            break
        data.extend(chunk)
    return bytes(data)


def wait_for_online(master):
    # A PTY makes the existing CLI's stdout line-buffered without production
    # changes. Bound this smoke's wait; partial TX unit tests use synthetic time.
    data = bytearray()
    deadline = time.monotonic() + 5
    while b"ONLINE!" not in data:
        remaining = deadline - time.monotonic()
        assert remaining > 0, "CLI did not process ONLINE"
        readable, _, _ = select.select([master], [], [], remaining)
        assert readable, "CLI ONLINE wait expired"
        data.extend(os.read(master, 4096))
    return bytes(data)


if __name__ == "__main__":
    assert len(sys.argv) == 2
    for full_queue in (False, True):
        scenario(sys.argv[1], full_queue)
    print("I05B CLI/mock-TCP smoke PASS: STOP/UNSTOP order, overflow closes, no Vehicle delivery claim")
