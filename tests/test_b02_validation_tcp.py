#!/usr/bin/env python3
"""B02 live Server validation regression; both endpoints are TCP test clients."""
from pathlib import Path
import secrets
import struct
import subprocess
import sys
import tempfile
import time

from test_auth_listener import auth_client, frame, read_frame
from test_routing_tcp import control, no_frame, receipt, stop, unstop


def main():
    binary = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="b02-regression-") as private:
        keys = {name: secrets.token_bytes(32) for name in ("c1", "v1")}
        cfg = Path(private) / "pairs.tsv"
        cfg.write_text(f"p1\tc1\t{keys['c1'].hex()}\tv1\t{keys['v1'].hex()}\n")
        cfg.chmod(0o600)
        with (Path(private) / "server.log").open("w+") as log:
            proc = subprocess.Popen(
                [binary, "--listen", "127.0.0.1", "--port", "0", "--pairs-file", str(cfg)],
                stdout=log, stderr=subprocess.STDOUT)
            sockets = []
            try:
                port = None
                for _ in range(200):
                    log.seek(0)
                    lines = log.read().splitlines()
                    port = next((int(x.split()[-1]) for x in lines if x.startswith("LISTENING ")), None)
                    if port is not None:
                        break
                    assert proc.poll() is None, "Server exited during startup"
                    time.sleep(.01)
                assert port is not None, "bounded Server startup"

                def login(name):
                    sock, _ = auth_client(port, name, keys[name])
                    sockets.append(sock)
                    assert read_frame(sock) == (3, b"\0")
                    assert read_frame(sock) == (4, b"\0\0")
                    return sock

                def reject(sock, data, code, kind):
                    sock.sendall(data)
                    assert read_frame(sock) == (10, bytes([code, kind]))

                c = login("c1")
                for data, code, kind in [(control(2), 5, 5), (unstop(2), 5, 11),
                                         (stop(2), 5, 7), (control(1), 3, 5),
                                         (unstop(1), 3, 11), (stop(1), 3, 7)]:
                    reject(c, data, code, kind)
                v = login("v1")
                assert read_frame(c) == read_frame(v) == (4, b"\1\1")
                no_frame(v)  # Offline work was never cached.

                def telemetry(seq, throttle, steering):
                    return frame(8, struct.pack("!IIhh", seq, 0, throttle, steering))

                # Original B02 live assertions, followed by non-mutation/endpoints.
                for data, code in [(telemetry(0, 101, 0), 4),
                                   (telemetry(1, 101, 0), 4),
                                   (telemetry(0, 100, -100), 5)]:
                    reject(v, data, code, 8)
                    no_frame(c)
                reject(c, telemetry(0, 101, 0), 2, 8)
                for seq, axes in [(1, (100, -100)), (2, (-100, 100))]:
                    data = telemetry(seq, *axes)
                    v.sendall(data)
                    assert read_frame(c) == (8, data[8:])
                reject(v, telemetry(99, 101, 0), 4, 8)
                no_frame(c)
                v.sendall(telemetry(3, 0, 0))
                assert read_frame(c) == (8, struct.pack("!IIhh", 3, 0, 0, 0))
                print("PASS B02 TCP: telemetry precedence, non-routing, watermark, endpoints, role")

                for seq in (1, 10):
                    c.sendall(control(seq))
                    assert read_frame(v) == (5, struct.pack("!Ihh", seq, 10, -10))
                    v.sendall(receipt(seq))
                # Ordered status acts as a same-stream processing barrier for receipt10.
                v.sendall(frame(9, b"\0\0"))
                assert read_frame(c) == (9, b"\0\0")
                v.close()
                assert read_frame(c) == (4, b"\0\2")
                for seq in (0, 1, 9, 10, 11, 99):
                    for data, kind in [(control(seq), 5), (unstop(seq), 11)]:
                        reject(c, data, 3 if seq > 10 else 5, kind)
                for seq in (1, 9, 10, 11):
                    reject(c, stop(seq), 3, 7)
                reject(c, control(0, 101, 0), 4, 5)
                reject(c, stop(9, 2), 2, 7)
                reject(c, frame(5, b"\0" * 7), 7, 5)
                print("PASS B02 TCP: active-to-offline stale/zero/valid/gapped controls and UNSTOP, STOP")

                v = login("v1")
                assert read_frame(c) == read_frame(v) == (4, b"\1\1")
                no_frame(v)
                reject(c, control(10), 5, 5)
                reject(c, unstop(9), 5, 11)
                c.sendall(stop(9))
                assert read_frame(v) == (7, struct.pack("!IB", 9, 1))
                # Offline99 did not consume the watermark. No automatic UNSTOP.
                c.sendall(control(11))
                assert read_frame(v) == (5, struct.pack("!Ihh", 11, 10, -10))
                v.sendall(receipt(11) + frame(9, b"\0\0"))
                assert read_frame(c) == (9, b"\0\0")
                c.close()
                assert read_frame(v) == (4, b"\0\2")
                c = login("c1")
                assert read_frame(c) == read_frame(v) == (4, b"\1\1")
                reject(c, control(2), 5, 5)
                c.sendall(control(1))
                assert read_frame(v) == (5, struct.pack("!Ihh", 1, 10, -10))
                v.sendall(receipt(1))
                print("PASS B02 TCP: Vehicle-only continuity, no replay/rearm, stale STOP, new Controller reset")
                assert proc.poll() is None
            finally:
                for sock in sockets:
                    sock.close()
                if proc.poll() is None:
                    proc.terminate()
                try:
                    proc.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=4)
                assert proc.returncode == 0, "owned Server clean shutdown"
    print("PASS B02 TCP: owned process and private-credential cleanup")


if __name__ == "__main__":
    main()
