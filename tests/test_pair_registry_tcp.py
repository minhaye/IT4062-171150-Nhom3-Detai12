#!/usr/bin/env python3
"""M2-C: 16 pair presence/ownership qua TCP, KHÔNG giả lập ONLINE khi chưa routing."""
import hashlib
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time

from test_auth_listener import auth_client, port_available, read_frame, expect_close, frame


def main():
    binary = sys.argv[1]
    port = port_available()
    keys = {}
    with tempfile.TemporaryDirectory() as tmp:
        config = os.path.join(tmp, 'credentials.txt')
        with open(config, 'w', encoding='ascii') as stream:
            for n in range(1, 17):
                for role in ('controller', 'vehicle'):
                    client_id = f'{role}_{n:02d}'
                    key = hashlib.sha256(('pair-test-' + client_id).encode()).digest()
                    keys[client_id] = key
                stream.write(f'pair_{n:02d}\tcontroller_{n:02d}\t'
                             f'{keys[f"controller_{n:02d}"].hex()}\tvehicle_{n:02d}\t'
                             f'{keys[f"vehicle_{n:02d}"].hex()}\n')
        os.chmod(config, 0o600)

        out_path = os.path.join(tmp, 'listener-output.txt')
        with open(out_path, 'w+', encoding='utf-8') as output:
            proc = subprocess.Popen([binary, '--listen', '127.0.0.1',
                                     '--port', str(port), '--credentials', config],
                                    stdout=output, stderr=subprocess.STDOUT)
            sockets = {}

            def login(name):
                sock, _ = auth_client(port, name, keys[name])
                try:
                    assert read_frame(sock) == (3, b'\x00'), name
                    # Cả hai đã auth vẫn chưa đủ điều kiện ONLINE ở M2-C.
                    assert read_frame(sock) == (4, b'\x00\x00'), name
                    sockets[name] = sock
                    return sock
                except BaseException:
                    sock.close()
                    raise

            try:
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    if proc.poll() is not None:
                        raise AssertionError('M2-C listener exited during startup')
                    try:
                        with socket.create_connection(('127.0.0.1', port), 0.2):
                            break
                    except OSError:
                        time.sleep(.03)
                else:
                    raise AssertionError('M2-C listener did not start')

                # Các kết nối khác pair không được ghép lẫn nhau.
                c1 = login('controller_01')
                v2 = login('vehicle_02')
                c2 = login('controller_02')
                v1 = login('vehicle_01')

                # Dù cả hai đã authenticated, chưa có M3 routing/receipt barrier.
                # CONTROL_STATE vẫn bị chặn an toàn.
                c1.sendall(frame(5, b'\x00\x00\x00\x01\x00\x00\x00\x00'))
                assert read_frame(c1) == (10, b'\x03\x05')

                # 16 cặp/32 clients đăng nhập đồng thời, không vượt sang pair khác.
                for n in range(3, 17):
                    if n % 2:
                        login(f'vehicle_{n:02d}')
                        login(f'controller_{n:02d}')
                    else:
                        login(f'controller_{n:02d}')
                        login(f'vehicle_{n:02d}')
                assert len(sockets) == 32

                # Không chiếm lại identity đang thuộc owner hiện tại.
                duplicate, _ = auth_client(port, 'controller_01', keys['controller_01'])
                try:
                    assert read_frame(duplicate) == (3, b'\x03')
                    expect_close(duplicate)
                finally:
                    duplicate.close()

                # Vehicle của pair 01 đóng sạch -> chỉ Controller pair 01 nhận OFFLINE.
                v1.close()
                del sockets['vehicle_01']
                assert read_frame(c1) == (4, b'\x00\x02')
                v2.settimeout(.15)
                try:
                    unexpected = v2.recv(1)
                    assert False, f'pair 02 received unrelated event: {unexpected!r}'
                except socket.timeout:
                    pass
                finally:
                    v2.settimeout(7)

                # Đăng nhập lại sau teardown; có thể cần đợi event-loop thu hồi slot.
                replacement = None
                for _ in range(30):
                    sock, _ = auth_client(port, 'vehicle_01', keys['vehicle_01'])
                    result = read_frame(sock)
                    if result == (3, b'\x00'):
                        replacement = sock
                        sockets['vehicle_01'] = sock
                        assert read_frame(sock) == (4, b'\x00\x00')
                        break
                    assert result == (3, b'\x03')
                    sock.close()
                    time.sleep(.02)
                assert replacement is not None

                # Controller disconnect -> Vehicle cùng pair được báo OFFLINE, không cross-pair.
                c1.close()
                del sockets['controller_01']
                assert read_frame(replacement) == (4, b'\x00\x02')
                assert proc.poll() is None
            finally:
                for sock in sockets.values():
                    sock.close()
                if proc.poll() is None:
                    proc.send_signal(signal.SIGTERM)
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                output.flush()
                output.seek(0)
                logs = output.read()
            assert proc.returncode == 0, logs
            assert 'M2-C PAIR-PRESENCE' in logs, logs
            for n in range(1, 17):
                assert f'PAIR_PRESENT_WAITING pair_{n:02d}\n' in logs, (n, logs)
    print('PASS M2-C TCP pairs: 16 isolated pairs, offline, duplicate, reconnect, no premature ONLINE')


if __name__ == '__main__':
    main()
