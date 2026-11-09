#!/usr/bin/env python3
"""Mock Controller/Vehicle TCP test: 16 ACTIVE pairs on one VCTL router.

This is a protocol-test harness, NOT Member 2's Controller or simulator and NOT
an actual Vehicle Agent. All secrets are ephemeral, test-only and kept off Git.
"""
import hashlib
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

from test_auth_listener import auth_client, frame, port_available, read_frame
from test_routing_tcp import control, receipt, stop, unstop


PAIR_COUNT = 16


def verify(binary, demo=False):
    port = port_available()
    keys = {}
    with tempfile.TemporaryDirectory(prefix='vctl-routing-mocks-') as temp:
        credentials_path = os.path.join(temp, 'credentials.txt')
        with open(credentials_path, 'w', encoding='ascii') as config:
            for number in range(1, PAIR_COUNT + 1):
                for prefix in ('controller', 'vehicle'):
                    client_id = f'{prefix}_{number:02d}'
                    secret = hashlib.sha256(f'mock-only-{client_id}'.encode('ascii')).digest()
                    keys[client_id] = secret
                config.write(f'pair_{number:02d}\tcontroller_{number:02d}\t'
                             f'{keys[f"controller_{number:02d}"].hex()}\tvehicle_{number:02d}\t'
                             f'{keys[f"vehicle_{number:02d}"].hex()}\n')
        os.chmod(credentials_path, 0o600)

        output_path = os.path.join(temp, 'server-output.txt')
        with open(output_path, 'w+', encoding='utf-8') as output:
            process = subprocess.Popen(
                [binary, '--pairs-file', credentials_path,
                 '--listen', '127.0.0.1', '--port', str(port)],
                stdout=output, stderr=subprocess.STDOUT,
            )
            opened = []
            controllers = {}
            vehicles = {}
            try:
                for _ in range(150):
                    if process.poll() is not None:
                        raise AssertionError('Router exited before readiness')
                    try:
                        with socket.create_connection(('127.0.0.1', port), timeout=0.2):
                            break
                    except OSError:
                        time.sleep(.02)
                else:
                    raise AssertionError('Router did not start')

                def login(client_id):
                    sock, _ = auth_client(port, client_id, keys[client_id])
                    opened.append(sock)
                    assert read_frame(sock) == (3, b'\x00'), client_id
                    assert read_frame(sock) == (4, b'\x00\x00'), client_id
                    return sock

                # Đăng nhập lệch thứ tự, không dựa vào một cặp duy nhất.
                for index in range(1, PAIR_COUNT + 1):
                    if index % 2:
                        controllers[index] = login(f'controller_{index:02d}')
                    else:
                        vehicles[index] = login(f'vehicle_{index:02d}')
                for index in range(1, PAIR_COUNT + 1):
                    if index % 2:
                        vehicles[index] = login(f'vehicle_{index:02d}')
                    else:
                        controllers[index] = login(f'controller_{index:02d}')

                for index in range(1, PAIR_COUNT + 1):
                    assert read_frame(controllers[index]) == (4, b'\x01\x01'), index
                    assert read_frame(vehicles[index]) == (4, b'\x01\x01'), index
                if demo:
                    print('MOCK 1/5: 16 Controller + 16 Vehicle mock endpoints authenticated and ONLINE', flush=True)

                # Mỗi Controller gửi lệnh riêng cùng seq=1; mỗi Vehicle chỉ nhận
                # giá trị của pair của mình. Receipt được tạo bởi mock Vehicle.
                for index in range(1, PAIR_COUNT + 1):
                    controllers[index].sendall(control(1, index - 8, 8 - index))
                for index in range(1, PAIR_COUNT + 1):
                    expected = struct.pack('!Ihh', 1, index - 8, 8 - index)
                    assert read_frame(vehicles[index]) == (5, expected), index
                for index in range(1, PAIR_COUNT + 1):
                    vehicles[index].sendall(receipt(1))
                if demo:
                    print('MOCK 2/5: 16 isolated CONTROL_STATE routes; all 16 receipts accepted', flush=True)

                # Telemetry đi ngược đúng pair; không forward CONTROL_RECEIVED.
                for index in range(1, PAIR_COUNT + 1):
                    telemetry = struct.pack('!IIhh', 1, 1, index - 8, 8 - index)
                    vehicles[index].sendall(frame(8, telemetry))
                for index in range(1, PAIR_COUNT + 1):
                    telemetry = struct.pack('!IIhh', 1, 1, index - 8, 8 - index)
                    assert read_frame(controllers[index]) == (8, telemetry), index
                if demo:
                    print('MOCK 3/5: 16 isolated TELEMETRY responses', flush=True)

                # STOP phải vượt qua một receipt barrier cũ của đúng pair,
                # nhưng không làm ảnh hưởng barrier/cặp khác.
                c1, v1 = controllers[1], vehicles[1]
                c1.sendall(control(2, 25, -15))
                assert read_frame(v1) == (5, struct.pack('!Ihh', 2, 25, -15))
                c1.sendall(stop(3, 1))
                assert read_frame(v1) == (7, struct.pack('!IB', 3, 1))
                v1.sendall(receipt(2))
                c1.sendall(control(4, -20, 15))
                assert read_frame(v1) == (5, struct.pack('!Ihh', 4, -20, 15))
                v1.sendall(receipt(4))

                # Một kết quả UNSTOP hợp lệ chỉ forward cho Controller của pair.
                c2, v2 = controllers[2], vehicles[2]
                c2.sendall(unstop(2))
                assert read_frame(v2) == (11, struct.pack('!I', 2))
                v2.sendall(frame(12, struct.pack('!IB', 2, 2)))  # NOT_READY
                assert read_frame(c2) == (12, struct.pack('!IB', 2, 2))
                if demo:
                    print('MOCK 4/5: STOP preserves receipt barrier; UNSTOP_RESULT correlation verified', flush=True)

                # Vehicle của pair 03 đóng => chỉ Controller 03 OFFLINE.
                vehicles[3].close()
                assert read_frame(controllers[3]) == (4, b'\x00\x02')
                controllers[4].sendall(control(2, 7, 9))
                assert read_frame(vehicles[4]) == (5, struct.pack('!Ihh', 2, 7, 9))
                vehicles[4].sendall(receipt(2))
                assert process.poll() is None
                if demo:
                    print('MOCK 5/5: disconnect pair 03; pair 04 still routes CONTROL_STATE', flush=True)
            except BaseException:
                output.flush()
                output.seek(0)
                print('ROUTER DIAGNOSTICS:\n' + output.read(), file=sys.stderr)
                raise
            finally:
                for sock in opened:
                    try:
                        sock.close()
                    except OSError:
                        pass
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)

    print('PASS M3 mock TCP: 16 ACTIVE pairs/32 endpoints, receipts, telemetry, STOP, UNSTOP, isolation')


def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] != '--demo'):
        raise SystemExit('Usage: test_routing_16pairs_tcp.py ROUTER_BINARY [--demo]')
    verify(sys.argv[1], demo=len(sys.argv) == 3)


if __name__ == '__main__':
    main()
