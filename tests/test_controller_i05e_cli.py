#!/usr/bin/env python3
"""Boundary-instrumented CLI + localhost mock Server, then fresh production CLI.

Run with boundary fixture binary and production binary. No production sequence
override exists. Exact partial sends are unit-tested, not inferred from TCP.
"""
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

from test_controller_i05b_cli import frame, read_pty, receive
from test_controller_i05d_cli import command, wait_output

MAX_SEQ = 0xffffffff


def scenario(binary, mode):
    key = secrets.token_bytes(32)  # Ephemeral mock-only secret, never logged.
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        master, slave = pty.openpty()
        try:
            process = subprocess.Popen(
                [binary, "--host", "127.0.0.1", "--port", str(listener.getsockname()[1]),
                 "--id", "controller_i05e_mock", "--operator-idle-ms",
                 "500" if mode == "idle" else "10000"],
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
                assert payload[:32] == b"controller_i05e_mock".ljust(32, b"\0")
                assert hmac.compare_digest(payload[32:], hmac.digest(key, nonce + payload[:32], hashlib.sha256))
                peer.sendall(frame(3, b"\0") + frame(4, b"\1\1"))
                transcript.extend(wait_output(master, b"ONLINE!"))
                if mode == "unstop":
                    command(process, b"stop\n")
                    assert receive(peer) == (7, struct.pack("!IB", MAX_SEQ, 1))
                    command(process, b"unstop\nset 90 90\nstop\n")
                else:
                    seq = 1 if mode == "fresh" else MAX_SEQ
                    command(process, b"unstop\n")
                    assert receive(peer) == (11, struct.pack("!I", seq))
                    if mode == "manual":
                        # Multiple lines cannot revive/emit after the failed STOP.
                        command(process, b"stop\nunstop\nset 90 90\nstop\n")
                    elif mode in ("periodic", "fresh"):
                        peer.sendall(frame(12, struct.pack("!IB", seq, 0)))
                        transcript.extend(wait_output(master, b"ARMED!"))
                        assert not select.select([peer], [], [], 0.15)[0]
                        command(process, b"set 65 -25\n")
                        if mode == "fresh":
                            kind, payload = receive(peer)
                            assert kind == 5 and struct.unpack("!Ihh", payload) == (2, 65, -25)
                            command(process, b"quit\n")
                    else:
                        assert mode == "idle"  # 500ms idle cancels before 1000ms result timeout.
                if mode != "fresh":
                    assert peer.recv(1) == b"", "invalid/wrapped/stale bytes emitted instead of terminal EOF"
                _, err = process.communicate(timeout=5)
                transcript.extend(read_pty(master))
                assert process.returncode == 0  # Existing CLI convention, not delivery success.
                assert b"local STOPPED" in transcript
                if mode == "fresh":
                    assert not err
                else:
                    assert err.count(b"[SEQUENCE EXHAUSTED]") == 1
                    assert b"desired (0,0)" in err and b"TCP session closed" in err
                    assert b"Vehicle STOP delivery/application is not confirmed" in err
                    assert b"UNSTOP TIMEOUT" not in transcript
                    assert b"ARMED!" not in transcript or mode == "periodic"
                # No implicit reconnect after retirement or quit.
                assert not select.select([listener], [], [], 0.15)[0]
                print(f"[I05E CLI/mock TCP: {mode}; exit=0; NOT Vehicle/E2E]")
                print(transcript.decode("utf-8"), end="")
                print(err.decode("utf-8"), end="")
        finally:
            if process.poll() is None:
                process.kill()
                process.communicate(timeout=5)
            os.close(master)


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Safety smoke requires Python assertions enabled")
    assert len(sys.argv) == 3
    for case in ("manual", "periodic", "unstop", "idle"):
        scenario(sys.argv[1], case)
    scenario(sys.argv[2], "fresh")
    print("I05E CLI/mock-TCP PASS: terminal exhaustion, no invalid bytes/retry, fresh production session seq=1; NOT E2E")
