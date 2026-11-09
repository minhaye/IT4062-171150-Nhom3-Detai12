#!/usr/bin/env python3
"""M3-A1: enforce role/direction/semantic checks while pair WAITING, no ONLINE/routing."""
import hashlib
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time

from test_auth_listener import auth_client, port_available, read_frame, frame, expect_close


def expect_no_frame(sock):
    timeout = sock.gettimeout()
    try:
        sock.settimeout(0.15)
        try:
            payload = sock.recv(1)
        except socket.timeout:
            return
        raise AssertionError(f'unexpected bytes/EOF while WAITING: {payload!r}')
    finally:
        sock.settimeout(timeout)


def main():
    binary = sys.argv[1]
    port = port_available()
    keys = {name: hashlib.sha256(('m3-guard-' + name).encode()).digest()
            for name in ('c1', 'v1', 'c2', 'v2')}
    with tempfile.TemporaryDirectory() as tmp:
        cfg = os.path.join(tmp, 'credentials')
        with open(cfg, 'w', encoding='ascii') as f:
            for name, role, pair in [('c1', 'CONTROLLER', 'p1'),
                                     ('v1', 'VEHICLE', 'p1'),
                                     ('c2', 'CONTROLLER', 'p2'),
                                     ('v2', 'VEHICLE', 'p2')]:
                f.write(f'{name} {role} {pair} {keys[name].hex()}\n')
        os.chmod(cfg, 0o600)
        out = open(os.path.join(tmp, 'server.log'), 'w+', encoding='utf-8')
        proc = subprocess.Popen([binary, '--listen', '127.0.0.1', '--port', str(port),
                                 '--credentials', cfg], stdout=out, stderr=subprocess.STDOUT)
        sockets = []
        try:
            deadline = time.monotonic() + 4
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    raise AssertionError('listener terminated during startup')
                try:
                    with socket.create_connection(('127.0.0.1', port), 0.2):
                        break
                except OSError:
                    time.sleep(0.03)
            else:
                raise AssertionError('server did not start')

            def login(name):
                sock, _ = auth_client(port, name, keys[name])
                sockets.append(sock)
                assert read_frame(sock) == (3, b'\x00')
                assert read_frame(sock) == (4, b'\x00\x00')
                return sock

            c1 = login('c1')
            v1 = login('v1')
            c2 = login('c2')
            v2 = login('v2')
            for sock in (c1, v1, c2, v2):
                expect_no_frame(sock)  # BOTH_AUTHENTICATED != ONLINE.

            def send_error(sock, type_id, payload, code):
                sock.sendall(frame(type_id, payload))
                assert read_frame(sock) == (10, bytes((code, type_id)))

            # Sai hướng: Controller không được giả làm Vehicle, và ngược lại.
            send_error(c1, 8, b'\x00' * 12, 2)
            send_error(v1, 5, b'\x00' * 8, 2)
            # Thứ tự kiểm tra: range -> sequence -> offline.
            send_error(c1, 5, b'\x00\x00\x00\x01\x00\x65\x00\x00', 4)
            send_error(c1, 5, b'\x00' * 8, 5)
            send_error(c1, 5, b'\x00\x00\x00\x01\x00\x00\x00\x00', 3)
            # STOP(Server shutdown) chỉ Server được tạo, không được giả mạo.
            send_error(c1, 7, b'\x00\x00\x00\x00\x02', 2)
            send_error(c1, 7, b'\x00\x00\x00\x01\x01', 3)
            send_error(c1, 11, b'\x00\x00\x00\x01', 3)
            # Unknown bounded type khác known type sai payload size.
            send_error(c1, 0x7F, b'', 6)
            send_error(c1, 5, b'\x00', 7)
            # Vehicle telemetry/status trong WAITING không được forward hay cache.
            v1.sendall(frame(8, b'\x00\x00\x00\x01' + b'\x00' * 8))
            v1.sendall(frame(9, b'\x00\x04'))
            expect_no_frame(c1)
            expect_no_frame(v1)
            # Receipt khi không hề có outstanding barrier là fatal desync.
            send_error(v1, 6, b'\x00\x00\x00\x01', 5)
            expect_close(v1)
            assert read_frame(c1) == (4, b'\x00\x03')
            # Lỗi p1 không ảnh hưởng p2.
            send_error(c2, 5, b'\x00\x00\x00\x01\x00\x00\x00\x00', 3)
            expect_no_frame(v2)
            # Generation mới vẫn phải là WAITING.
            v1b = login('v1')
            expect_no_frame(v1b)
            assert proc.poll() is None
        finally:
            for sock in sockets:
                sock.close()
            if proc.poll() is None:
                proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
            out.close()
    print('PASS M3-A1 TCP guard: WAITING, direction, malformed, desync, pair isolation')


if __name__ == '__main__':
    main()
