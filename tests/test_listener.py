#!/usr/bin/env python3
"""M1 test-only listener: isolated corrupt sockets, valid framing, 32 open peers."""
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time


def available_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def frame(type_id=3, payload=b"\x00"):
    return b"VCTL" + bytes((3, type_id)) + len(payload).to_bytes(2, "big") + payload


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=1.0)


def main():
    port = available_port()
    # Tempfile tránh deadlock khi child log nhiều dòng vào pipe đầy.
    with tempfile.TemporaryFile(mode="w+t", encoding="utf-8") as output:
        proc = subprocess.Popen([sys.argv[1], "--listen", "127.0.0.1",
                                 "--port", str(port)], stdout=output,
                                stderr=subprocess.STDOUT)
        connections = []
        try:
            end = time.monotonic() + 5
            while time.monotonic() < end:
                if proc.poll() is not None:
                    raise AssertionError("listener exited during startup")
                try:
                    client = connect(port)
                    connections.append(client)
                    break
                except OSError:
                    time.sleep(.03)
            else:
                raise AssertionError("listener not ready")

            # Client tốt tồn tại qua lỗi framing của nhiều client khác.
            good = connections[0]
            raw = frame()
            good.sendall(raw[:3]); good.sendall(raw[3:])
            with connect(port) as malformed:
                malformed.sendall(b"XXXX" + raw[4:])
            with connect(port) as old_version:
                old_version.sendall(b"VCTL" + bytes((2, 3, 0, 1, 0)))
            with connect(port) as too_long:
                too_long.sendall(b"VCTL" + bytes((3, 3, 1, 1)))
            with connect(port) as truncated:
                truncated.sendall(b"VCTL" + bytes((3, 5, 0, 8, 0)))
            with connect(port) as unknown:
                unknown.sendall(frame(250, b"a"))
                unknown.sendall(raw)  # Wrong type được xử lý app-level, không phá framing.
            with connect(port) as wrong_known_length:
                wrong_known_length.sendall(frame(5, b"b"))
                wrong_known_length.sendall(raw)

            # 32 kết nối mở cùng lúc (M1 harness capacity, không chứng minh M4).
            for _ in range(31):
                connections.append(connect(port))
            for client in connections:
                client.sendall(raw + raw) # 2 frame trong một lần send.
            good.sendall(raw) # Gửi sau khi bad peer đã gây lỗi.
            time.sleep(.6)
            assert proc.poll() is None, "bad client killed test-only listener"
        finally:
            for client in connections:
                client.close()
            proc.send_signal(signal.SIGTERM) if proc.poll() is None else None
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill(); proc.wait()
            output.seek(0)
            logs = output.read()
        if proc.returncode != 0:
            raise AssertionError(f"listener exit {proc.returncode}:\n{logs}")
        # Có 32*2 + nhiều frame tốt; 3 fatal headers + EOF partial.
        assert logs.count("FRAME fd=") >= 66, logs
        assert logs.count("FRAMING_ERROR fd=") >= 3, logs
        assert "TRUNCATED_EOF" in logs, logs
        assert logs.count("APPLICATION_FORMAT_ERROR") >= 2, logs
        assert "M1 TEST-ONLY listener" in logs, logs
        print("PASS M1 listener: split/coalesced, corrupt isolation, EOF, 32 open clients")


if __name__ == "__main__":
    main()
