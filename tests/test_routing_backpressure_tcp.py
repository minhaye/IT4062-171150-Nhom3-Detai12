#!/usr/bin/env python3
"""M4: kiểm thử backpressure/fairness TCP thật cho Server routing.

Chỉ dùng mock Controller/Vehicle trên localhost và VCTL frame thật. Các PSK ở
đây là test-only, sinh trong thư mục tạm và không ghi vào Git.
"""
import contextlib
import hashlib
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

from test_auth_listener import auth_client, frame, port_available, read_frame
from test_routing_tcp import control, no_frame, receipt, stop


def status(mode=0, reason=0):
    return frame(9, struct.pack('!BB', mode, reason))


def wait_until_ready(process, port):
    for _ in range(150):
        if process.poll() is not None:
            raise AssertionError('router exited before readiness')
        try:
            with socket.create_connection(('127.0.0.1', port), timeout=0.2):
                return
        except OSError:
            time.sleep(.02)
    raise AssertionError('router did not start')


def read_until_close(sock, expected_frames=(), timeout=2.0):
    """Require boundary EOF after an allowed prefix, within one total deadline.

    expected_frames is the bounded, ordered list of complete frames that may
    precede EOF. A reset is conservatively a failure, not a substitute for EOF.
    """
    deadline = time.monotonic() + timeout
    old_timeout = sock.gettimeout()

    def read_bytes(size, boundary=False):
        data = bytearray()
        # Mỗi lần đọc tiến thêm ít nhất một byte; số vòng không vượt size.
        for _ in range(size):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError('closure deadline expired')
            sock.settimeout(remaining)
            try:
                chunk = sock.recv(size - len(data))
            except socket.timeout as exc:
                raise AssertionError('closure deadline expired') from exc
            if time.monotonic() >= deadline:
                raise AssertionError('closure deadline expired')
            if not chunk:
                if boundary and not data:
                    return None
                raise AssertionError('truncated frame before EOF')
            data.extend(chunk)
            if len(data) == size:
                break
        return bytes(data)

    try:
        # Một lần kiểm tra EOF nữa sau số frame tối đa cho phép.
        for index in range(len(expected_frames) + 1):
            header = read_bytes(8, boundary=True)
            if header is None:
                return index
            if header[:4] != b'VCTL' or header[4] != 3:
                raise AssertionError('malformed frame header before EOF')
            length = int.from_bytes(header[6:8], 'big')
            if length > 256:
                raise AssertionError('oversized frame before EOF')
            if index == len(expected_frames):
                raise AssertionError('too many frames before EOF')
            payload = read_bytes(length)
            if header + payload != expected_frames[index]:
                raise AssertionError('unexpected frame before EOF')
    finally:
        sock.settimeout(old_timeout)


class ClosureCheckTests(unittest.TestCase):
    """Regression tests for the assertion helper, not Server TX evidence."""

    def check_stream(self, data, expected=()):
        reader, writer = socket.socketpair()
        with reader, writer:
            reader.settimeout(0.5)
            writer.settimeout(0.5)
            writer.sendall(data)
            writer.shutdown(socket.SHUT_WR)
            try:
                return read_until_close(reader, expected)
            finally:
                self.assertEqual(reader.gettimeout(), 0.5)

    def test_boundary_eof(self):
        self.assertEqual(self.check_stream(b''), 0)

    def test_allowed_prefix_then_eof(self):
        expected = (status(), status(0, 1))
        self.assertEqual(self.check_stream(expected[0], expected), 1)
        self.assertEqual(self.check_stream(b''.join(expected), expected), 2)

    def test_truncated_frames_fail(self):
        encoded = status()
        for size in range(1, len(encoded)):
            with self.subTest(size=size), self.assertRaisesRegex(AssertionError, 'truncated'):
                self.check_stream(encoded[:size], (encoded,))

    def test_malformed_headers_fail(self):
        for data in (b'XXXX' + status()[4:], b'VCTL\x04' + status()[5:],
                     b'VCTL\x03\x09\x01\x01'):
            with self.subTest(data=data), self.assertRaisesRegex(AssertionError, 'malformed|oversized'):
                self.check_stream(data, (status(),))

    def test_unexpected_messages_fail(self):
        for data in (frame(10, b'\x05\x09'), frame(255), frame(9, b'\x00'),
                     status(1, 0)):
            with self.subTest(data=data), self.assertRaisesRegex(AssertionError, 'unexpected'):
                self.check_stream(data, (status(),))

    def test_extra_frames_fail(self):
        with self.assertRaisesRegex(AssertionError, 'too many'):
            self.check_stream(status() * 2, (status(),))

    def test_open_connection_times_out(self):
        reader, writer = socket.socketpair()
        with reader, writer:
            reader.settimeout(0.5)
            with self.assertRaisesRegex(AssertionError, 'deadline'):
                read_until_close(reader, timeout=0.02)
            self.assertEqual(reader.gettimeout(), 0.5)

    def test_reset_is_not_eof(self):
        sock = mock.Mock()
        sock.gettimeout.return_value = 0.5
        sock.recv.side_effect = ConnectionResetError('reset')
        with self.assertRaises(ConnectionResetError):
            read_until_close(sock)
        sock.settimeout.assert_called_with(0.5)

    def test_trickle_cannot_extend_total_deadline(self):
        clock = [0.0]
        wire = iter(status())
        sock = mock.Mock()
        sock.gettimeout.return_value = 0.5

        def trickle(_size):
            clock[0] += 0.1
            return bytes([next(wire)])

        sock.recv.side_effect = trickle
        with mock.patch.object(time, 'monotonic', side_effect=lambda: clock[0]):
            with self.assertRaisesRegex(AssertionError, 'deadline'):
                read_until_close(sock, (status(),), timeout=0.25)
        self.assertEqual(sock.recv.call_count, 3)
        budgets = [call.args[0] for call in sock.settimeout.call_args_list[:-1]]
        self.assertGreater(budgets[0], budgets[1])
        self.assertGreater(budgets[1], budgets[2])
        sock.settimeout.assert_called_with(0.5)


@contextlib.contextmanager
def router(binary, pair_count):
    port = port_available()
    keys = {}
    with tempfile.TemporaryDirectory(prefix='vctl-backpressure-') as temp:
        credentials_path = os.path.join(temp, 'credentials.txt')
        with open(credentials_path, 'w', encoding='ascii') as config:
            for number in range(1, pair_count + 1):
                for prefix in ('controller', 'vehicle'):
                    client_id = f'{prefix}_{number:02d}'
                    secret = hashlib.sha256(f'backpressure-{client_id}'.encode('ascii')).digest()
                    keys[client_id] = secret
                config.write(f'pair_{number:02d}\tcontroller_{number:02d}\t'
                             f'{keys[f"controller_{number:02d}"].hex()}\tvehicle_{number:02d}\t'
                             f'{keys[f"vehicle_{number:02d}"].hex()}\n')
        os.chmod(credentials_path, 0o600)

        log_path = os.path.join(temp, 'server.log')
        with open(log_path, 'w+', encoding='utf-8') as log:
            process = subprocess.Popen(
                [binary, '--pairs-file', credentials_path,
                 '--listen', '127.0.0.1', '--port', str(port)],
                stdout=log, stderr=subprocess.STDOUT,
            )
            opened = []
            try:
                wait_until_ready(process, port)

                def login(client_id):
                    sock, _ = auth_client(port, client_id, keys[client_id])
                    opened.append(sock)
                    assert read_frame(sock) == (3, b'\x00'), client_id
                    assert read_frame(sock) == (4, b'\x00\x00'), client_id
                    return sock

                def online(controller, vehicle):
                    assert read_frame(controller) == (4, b'\x01\x01')
                    assert read_frame(vehicle) == (4, b'\x01\x01')

                yield process, login, online
            except BaseException:
                log.flush()
                log.seek(0)
                print('BACKPRESSURE ROUTER LOG:\n' + log.read(), file=sys.stderr)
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


def test_required_queue_bound(binary):
    """Đích không đọc: 16 event bắt buộc vẫn qua, event thứ 17 đóng đúng peer."""
    with router(binary, 2) as (process, login, online):
        c1, v1 = login('controller_01'), login('vehicle_01')
        online(c1, v1)
        c2, v2 = login('controller_02'), login('vehicle_02')
        online(c2, v2)

        # Gửi burst 16 event; không suy ra chúng cùng nằm trong queue một lúc.
        v1.sendall(status() * 16)
        for _ in range(16):
            assert read_frame(c1) == (9, b'\x00\x00')
        c1.sendall(control(1, 5, -5))
        assert read_frame(v1) == (5, struct.pack('!Ihh', 1, 5, -5))
        v1.sendall(receipt(1))

        # Chỉ kỳ vọng overflow nếu RX xử lý burst trước TX; sendall không đảm bảo recv.
        # Controller 02 trì hoãn đọc đến lúc bắt đầu kiểm tra đóng kết nối.
        v2.sendall(status() * 17)
        read_until_close(c2, (status(),) * 17)
        assert read_frame(v2) == (4, b'\x00\x03')
        assert process.poll() is None

        # Pair 01 không bị ảnh hưởng bởi việc pair 02 bị đóng.
        c1.sendall(control(2, -7, 8))
        assert read_frame(v1) == (5, struct.pack('!Ihh', 2, -7, 8))
        v1.sendall(receipt(2))
    print('PASS backpressure: event queue 16/17 và cô lập pair chậm')


def test_stop_skips_unsent_control(binary):
    """STOP phải vượt CONTROL_STATE chưa gửi byte nào, rồi vẫn route control mới."""
    with router(binary, 1) as (process, login, online):
        controller, vehicle = login('controller_01'), login('vehicle_01')
        online(controller, vehicle)

        # Kỳ vọng RX xử lý control và STOP trước flush; phụ thuộc TCP batching.
        # Một sendall không đảm bảo một recv; không ép partial TX trong test này.
        controller.sendall(control(1, 10, 20) + stop(2, 1))
        assert read_frame(vehicle) == (7, struct.pack('!IB', 2, 1))
        no_frame(vehicle, duration=0.15)

        # STOP chỉ hủy snapshot chưa gửi, không khóa vĩnh viễn pair.
        controller.sendall(control(3, 30, -30))
        assert read_frame(vehicle) == (5, struct.pack('!Ihh', 3, 30, -30))
        vehicle.sendall(receipt(3))
        assert process.poll() is None
    print('PASS backpressure: STOP vượt control chưa gửi trong burst quan sát được')


def test_stop_pressure_on_slow_vehicle(binary):
    """Xe không đọc bị dồn 17 STOP: chỉ Vehicle đó đóng, pair khác vẫn chạy."""
    with router(binary, 2) as (process, login, online):
        c1, v1 = login('controller_01'), login('vehicle_01')
        online(c1, v1)
        c2, v2 = login('controller_02'), login('vehicle_02')
        online(c2, v2)

        # Kỳ vọng 17 STOP cùng gây áp lực queue trước TX; không đảm bảo batching.
        c1.sendall(b''.join(stop(seq, 1) for seq in range(1, 18)))
        read_until_close(v1, tuple(stop(seq, 1) for seq in range(1, 18)))
        assert read_frame(c1) == (4, b'\x00\x03')
        assert process.poll() is None

        c2.sendall(control(1, 3, -4))
        assert read_frame(v2) == (5, struct.pack('!Ihh', 1, 3, -4))
        v2.sendall(receipt(1))
    print('PASS backpressure: STOP queue overflow cô lập đúng pair')


def main():
    if len(sys.argv) != 2:
        raise SystemExit('Usage: test_routing_backpressure_tcp.py ROUTER_BINARY')
    binary = sys.argv[1]
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(ClosureCheckTests)
    result = unittest.TextTestRunner().run(suite)
    if not result.wasSuccessful():
        raise SystemExit(1)
    print(f'PASS closure helper: {result.testsRun} regression tests')
    test_required_queue_bound(binary)
    test_stop_skips_unsent_control(binary)
    test_stop_pressure_on_slow_vehicle(binary)
    print('PASS M4 backpressure TCP: bounded queue, slow receiver, STOP ordering, pair isolation')


if __name__ == '__main__':
    main()
