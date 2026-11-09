#!/usr/bin/env python3
"""M3-A3: TCP integration, pairing, one outstanding receipt, routing, reconnect."""
import hashlib
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

from test_auth_listener import auth_client, frame, port_available, read_frame, expect_close


def control(seq, throttle=10, steering=-10):
    return frame(5, struct.pack('!Ihh', seq, throttle, steering))


def receipt(seq):
    return frame(6, struct.pack('!I', seq))


def stop(seq, reason=1):
    return frame(7, struct.pack('!IB', seq, reason))


def unstop(seq):
    return frame(11, struct.pack('!I', seq))


def no_frame(sock, duration=0.13):
    old = sock.gettimeout()
    sock.settimeout(duration)
    try:
        try:
            got = sock.recv(1)
        except socket.timeout:
            return
        raise AssertionError(f'unexpected downstream data: {got!r}')
    finally:
        sock.settimeout(old)


def main():
    binary = sys.argv[1]
    port = port_available()
    keys = {name: hashlib.sha256(('route-key-' + name).encode()).digest()
            for name in ('c1', 'v1', 'c2', 'v2')}
    with tempfile.TemporaryDirectory() as tmp:
        cfg = os.path.join(tmp, 'keys')
        with open(cfg, 'w', encoding='ascii') as f:
            for name, role, pair in [('c1', 'CONTROLLER', 'p1'), ('v1', 'VEHICLE', 'p1'),
                                     ('c2', 'CONTROLLER', 'p2'), ('v2', 'VEHICLE', 'p2')]:
                f.write(f'{name} {role} {pair} {keys[name].hex()}\n')
        os.chmod(cfg, 0o600)
        path = os.path.join(tmp, 'server.log')
        with open(path, 'w+', encoding='utf-8') as log:
            proc = subprocess.Popen([binary, '--credentials', cfg, '--listen', '127.0.0.1',
                                     '--port', str(port)], stdout=log, stderr=subprocess.STDOUT)
            sockets = []
            try:
                for attempt in range(120):
                    if proc.poll() is not None:
                        raise AssertionError('router failed at startup')
                    try:
                        with socket.create_connection(('127.0.0.1', port), 0.2):
                            break
                    except OSError:
                        time.sleep(.02)
                else:
                    raise AssertionError('router did not start')

                def login(name):
                    sock, _ = auth_client(port, name, keys[name])
                    sockets.append(sock)
                    assert read_frame(sock) == (3, b'\x00'), name
                    assert read_frame(sock) == (4, b'\x00\x00'), name
                    return sock

                c1 = login('c1')
                no_frame(c1)
                v2 = login('v2')
                no_frame(v2)
                v1 = login('v1')
                assert read_frame(v1) == (4, b'\x01\x01')
                assert read_frame(c1) == (4, b'\x01\x01')
                c2 = login('c2')
                assert read_frame(c2) == (4, b'\x01\x01')
                assert read_frame(v2) == (4, b'\x01\x01')

                # F03: invalid first positive STOP is not the stale-STOP exception.
                # It must not reach Vehicle or consume the first command (CONTROL1 below).
                c1.sendall(stop(99))
                assert read_frame(c1) == (10, b'\x05\x07')
                no_frame(v1)

                # A legitimate first STOP1 routes only to its authenticated pair.
                c2.sendall(stop(1, 3))
                assert read_frame(v2) == (7, struct.pack('!IB', 1, 3))
                no_frame(v1)
                for seq, reason in [(0, 1), (0, 2), (2, 2), (2, 0), (2, 255)]:
                    c2.sendall(stop(seq, reason))
                    # Preserve F06's existing error code; this task checks non-acceptance.
                    assert read_frame(c2) == (10, b'\x02\x07')
                no_frame(v2)
                v2.sendall(stop(2))
                assert read_frame(v2) == (10, b'\x02\x07')
                with socket.create_connection(('127.0.0.1', port), timeout=2) as unauth:
                    assert read_frame(unauth)[0] == 1  # AUTH_CHALLENGE
                    unauth.sendall(stop(1))
                    assert read_frame(unauth) == (10, b'\x01\x07')
                    expect_close(unauth)
                c2.sendall(stop(9))
                assert read_frame(v2) == (7, struct.pack('!IB', 9, 1))
                c2.sendall(stop(1))
                assert read_frame(v2) == (7, struct.pack('!IB', 1, 1))
                c2.sendall(control(8))
                assert read_frame(c2) == (10, b'\x05\x05')
                c2.sendall(unstop(8))
                assert read_frame(c2) == (10, b'\x05\x0b')
                no_frame(v2)
                print('PASS F03 TCP: invalid-first STOP99, first STOP1, stale STOP, watermark, invalid origins/reasons, pair isolation')

                # Đúng pair và đúng thứ tự control + receipt barrier.
                c1.sendall(control(1, 20, -15))
                assert read_frame(v1) == (5, struct.pack('!Ihh', 1, 20, -15))
                c1.sendall(control(2, 22, 5) + control(3, -30, 1))
                no_frame(v1)
                v1.sendall(receipt(1))
                assert read_frame(v1) == (5, struct.pack('!Ihh', 3, -30, 1))
                v1.sendall(receipt(3))
                no_frame(v2)

                # Forward Vehicle->Controller, không tạo receipt giả.
                payload = struct.pack('!IIhh', 1, 3, -30, 1)
                v1.sendall(frame(8, payload))
                assert read_frame(c1) == (8, payload)
                v1.sendall(frame(9, b'\x00\x00'))
                assert read_frame(c1) == (9, b'\x00\x00')
                no_frame(c2)

                # ERROR validation nhưng socket tiếp tục tồn tại.
                c1.sendall(control(4, 101, 0))
                assert read_frame(c1) == (10, b'\x04\x05')
                c1.sendall(control(3, 0, 0))
                assert read_frame(c1) == (10, b'\x05\x05')
                v1.sendall(control(1))
                assert read_frame(v1) == (10, b'\x02\x05')

                # STOP không được phá receipt barrier, kể cả stale STOP.
                c1.sendall(control(4))
                assert read_frame(v1) == (5, struct.pack('!Ihh', 4, 10, -10))
                c1.sendall(stop(5))
                assert read_frame(v1) == (7, struct.pack('!IB', 5, 1))
                c1.sendall(stop(2))
                assert read_frame(v1) == (7, struct.pack('!IB', 2, 1))
                c1.sendall(control(4))
                assert read_frame(c1) == (10, b'\x05\x05')
                c1.sendall(unstop(4))
                assert read_frame(c1) == (10, b'\x05\x0b')
                v1.sendall(receipt(4))
                c1.sendall(control(6))
                assert read_frame(v1) == (5, struct.pack('!Ihh', 6, 10, -10))
                v1.sendall(receipt(6))

                # M3-A3 chỉ có một UNSTOP transaction: response không được fabricated.
                c1.sendall(unstop(7))
                assert read_frame(v1) == (11, struct.pack('!I', 7))
                v1.sendall(frame(12, struct.pack('!IB', 7, 0)))
                assert read_frame(c1) == (12, struct.pack('!IB', 7, 0))

                # Receipt sai => Vehicle bị đóng, counterpart được OFFLINE.
                c1.sendall(control(8))
                assert read_frame(v1) == (5, struct.pack('!Ihh', 8, 10, -10))
                v1.sendall(receipt(999))
                assert read_frame(v1) == (10, b'\x05\x06')
                expect_close(v1)
                assert read_frame(c1) == (4, b'\x00\x03')
                no_frame(c2)

                # Reconnect Vehicle không reset watermark của Controller sống.
                v1b = login('v1')
                assert read_frame(v1b) == (4, b'\x01\x01')
                assert read_frame(c1) == (4, b'\x01\x01')
                c1.sendall(control(1))
                assert read_frame(c1) == (10, b'\x05\x05')
                c1.sendall(control(9))
                assert read_frame(v1b) == (5, struct.pack('!Ihh', 9, 10, -10))
                v1b.sendall(receipt(9))

                # Controller đóng khi Vehicle đang giữ receipt barrier.
                c1.sendall(control(10))
                assert read_frame(v1b) == (5, struct.pack('!Ihh', 10, 10, -10))
                c1.close()
                assert read_frame(v1b) == (4, b'\x00\x02')
                c1b = login('c1')
                no_frame(c1b)
                v1b.sendall(receipt(10))
                assert read_frame(c1b) == (4, b'\x01\x01')
                assert read_frame(v1b) == (4, b'\x01\x01')
                c1b.sendall(control(1, 3, 4))
                assert read_frame(v1b) == (5, struct.pack('!Ihh', 1, 3, 4))
                v1b.sendall(receipt(1))

                # Receipt timeout 500 ms chỉ đóng Vehicle pair2; pair1 sống.
                c2.sendall(control(10))
                assert read_frame(v2) == (5, struct.pack('!Ihh', 10, 10, -10))
                assert read_frame(c2) == (4, b'\x00\x03')
                expect_close(v2)
                c1b.sendall(control(2, 7, 8))
                assert read_frame(v1b) == (5, struct.pack('!Ihh', 2, 7, 8))
                v1b.sendall(receipt(2))

                # STOP hủy UNSTOP đã gửi; late OK không được forward.
                c1b.sendall(unstop(3))
                assert read_frame(v1b) == (11, struct.pack('!I', 3))
                c1b.sendall(stop(4))
                assert read_frame(v1b) == (7, struct.pack('!IB', 4, 1))
                v1b.sendall(frame(12, struct.pack('!IB', 3, 0)))
                no_frame(c1b)
                c1b.sendall(unstop(5))
                assert read_frame(v1b) == (11, struct.pack('!I', 5))
                v1b.sendall(frame(12, struct.pack('!IB', 5, 2)))
                assert read_frame(c1b) == (12, struct.pack('!IB', 5, 2))
                assert proc.poll() is None
            except BaseException:
                log.flush()
                log.seek(0)
                print('M3-A3 ROUTER LOG:\n' + log.read(), file=sys.stderr)
                raise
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
    print('PASS M3-A3 TCP: ONLINE, receipt gate, STOP, telemetry, UNSTOP, isolation, retirement, timeout')


if __name__ == '__main__':
    main()
