#!/usr/bin/env python3
"""M2-B TCP auth-only integration tests. Không kiểm thử routing/PAIR_ACTIVE."""
import hashlib
import hmac
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time


def port_available():
    with socket.socket() as sock:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]


def frame(kind, payload=b''):
    return b'VCTL' + bytes([3, kind]) + len(payload).to_bytes(2, 'big') + payload


def read_exact(sock, length):
    result = bytearray()
    while len(result) < length:
        data = sock.recv(length - len(result))
        if not data:
            raise AssertionError('socket closed while reading frame')
        result.extend(data)
    return bytes(result)


def read_frame(sock):
    header = read_exact(sock, 8)
    assert header[:4] == b'VCTL' and header[4] == 3, header
    length = int.from_bytes(header[6:8], 'big')
    assert length <= 256, length
    return header[5], read_exact(sock, length)


def expect_close(sock):
    sock.settimeout(2.0)
    assert sock.recv(1) == b'', 'expected server to close connection'


def start_connection(port):
    sock = socket.create_connection(('127.0.0.1', port), 2.0)
    sock.settimeout(7.0)
    msg, nonce = read_frame(sock)
    assert msg == 1 and len(nonce) == 32
    return sock, nonce


def auth_response(client_id, key, nonce):
    raw_id = client_id.encode('ascii').ljust(32, b'\x00')
    mac = hmac.new(key, nonce + raw_id, hashlib.sha256).digest()
    return frame(2, raw_id + mac)


def auth_client(port, client_id, key, parts=False):
    sock, nonce = start_connection(port)
    response = auth_response(client_id, key, nonce)
    if parts:
        for part in (response[:3], response[3:11], response[11:]):
            sock.sendall(part)
    else:
        sock.sendall(response)
    return sock, nonce


def main():
    binary = sys.argv[1]
    port = port_available()
    test_keys = {}
    with tempfile.TemporaryDirectory() as tmp:
        cfg = os.path.join(tmp, 'credentials.txt')
        with open(cfg, 'w', encoding='ascii') as file:
            for i in range(1, 17):
                for kind in ('controller', 'vehicle'):
                    client_id = f'{kind}_{i:02d}'
                    key = hashlib.sha256(f'test-{client_id}'.encode()).digest()
                    test_keys[client_id] = key
                file.write(f'pair_{i:02d}\tcontroller_{i:02d}\t'
                           f'{test_keys[f"controller_{i:02d}"].hex()}\tvehicle_{i:02d}\t'
                           f'{test_keys[f"vehicle_{i:02d}"].hex()}\n')
        os.chmod(cfg, 0o600)

        # Cấu hình credential sai phải fail-closed ngay lúc khởi động.
        invalid_cfg = os.path.join(tmp, 'invalid-credentials.txt')
        with open(invalid_cfg, 'w', encoding='ascii') as f:
            f.write('controller_bad CONTROLLER pair_bad not-a-hex-psk\n')
        os.chmod(invalid_cfg, 0o600)
        rejected = subprocess.run([binary, '--credentials', invalid_cfg],
                                  capture_output=True, text=True, timeout=3)
        assert rejected.returncode == 2
        assert 'credentials error:' in rejected.stderr
        os.chmod(invalid_cfg, 0o644)
        rejected = subprocess.run([binary, '--credentials', invalid_cfg],
                                  capture_output=True, text=True, timeout=3)
        assert rejected.returncode == 2
        assert 'owner-only' in rejected.stderr

        output_path = os.path.join(tmp, 'server-output.txt')
        with open(output_path, 'w+', encoding='utf-8') as output:
            proc = subprocess.Popen([binary, '--listen', '127.0.0.1',
                                     '--port', str(port), '--credentials', cfg],
                                    stdout=output, stderr=subprocess.STDOUT)
            sockets = []
            try:
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    if proc.poll() is not None:
                        raise AssertionError('auth listener exited during startup')
                    try:
                        with socket.create_connection(('127.0.0.1', port), 0.3):
                            break
                    except OSError:
                        time.sleep(0.03)
                else:
                    raise AssertionError('auth listener did not start')

                # Auth success: challenge -> response -> result(OK) -> peer(OFFLINE).
                c, nonce1 = auth_client(port, 'controller_01', test_keys['controller_01'], True)
                sockets.append(c)
                assert read_frame(c) == (3, b'\x00')
                assert read_frame(c) == (4, b'\x00\x00')

                # Challenge MUST be fresh between independent TCP sessions.
                invalid, nonce2 = start_connection(port)
                sockets.append(invalid)
                assert nonce1 != nonce2
                invalid.sendall(auth_response('unknown_id', b'other-key', nonce2))
                assert read_frame(invalid) == (3, b'\x01')
                expect_close(invalid)

                # Replay AUTH_RESPONSE với nonce của kết nối khác phải thất bại.
                replay, _ = start_connection(port)
                sockets.append(replay)
                replay.sendall(auth_response('vehicle_01', test_keys['vehicle_01'], nonce1))
                assert read_frame(replay) == (3, b'\x02')
                expect_close(replay)

                # Wrong HMAC must not consume the real identity.
                bad, challenge = start_connection(port)
                sockets.append(bad)
                bad.sendall(auth_response('vehicle_01', b'wrong-key', challenge))
                assert read_frame(bad) == (3, b'\x02')
                expect_close(bad)

                # Duplicate auth fails, original owner stays connected.
                dup, _ = auth_client(port, 'controller_01', test_keys['controller_01'])
                sockets.append(dup)
                assert read_frame(dup) == (3, b'\x03')
                expect_close(dup)
                c.sendall(frame(5, b'\x00\x00\x00\x01\x00\x00\x00\x00'))
                assert read_frame(c) == (10, b'\x03\x05')  # PEER_OFFLINE

                # Wrong pre-auth message -> NOT_AUTHENTICATED then close.
                premature, _ = start_connection(port)
                sockets.append(premature)
                premature.sendall(frame(5, b'\x00' * 8))
                assert read_frame(premature) == (10, b'\x01\x05')
                expect_close(premature)

                # Exact AUTH_RESPONSE payload size enforced by decoder.
                malformed, _ = start_connection(port)
                sockets.append(malformed)
                malformed.sendall(frame(2, b'\x00' * 63))
                assert read_frame(malformed) == (10, b'\x07\x02')
                expect_close(malformed)

                # Malformed framing destroys only affected connection.
                corrupt, _ = start_connection(port)
                sockets.append(corrupt)
                corrupt.sendall(b'XXXX\x03\x02\x00\x40' + b'\x00' * 64)
                expect_close(corrupt)

                # 32 configured identities can authenticate without a global slot collision.
                for idx in range(1, 17):
                    for kind in ('controller', 'vehicle'):
                        name = f'{kind}_{idx:02d}'
                        if name == 'controller_01':
                            continue
                        sock, _ = auth_client(port, name, test_keys[name])
                        sockets.append(sock)
                        assert read_frame(sock) == (3, b'\x00')
                        assert read_frame(sock) == (4, b'\x00\x00')

                # Deadline is 5000ms after complete challenge transmission.
                idle, _ = start_connection(port)
                sockets.append(idle)
                assert read_frame(idle) == (3, b'\x04')
                expect_close(idle)

                # Peer lỗi không giết process hoặc khiến session tốt mất hiệu lực.
                assert proc.poll() is None
                c.sendall(frame(5, b'\x00\x00\x00\x02\x00\x00\x00\x00'))
                assert read_frame(c) == (10, b'\x03\x05')

                # Khi owner cũ rời đi, cùng ID có thể xác thực ở session mới.
                c.close()
                replacement = None
                for _ in range(30):
                    r, _ = auth_client(port, 'controller_01', test_keys['controller_01'])
                    outcome = read_frame(r)
                    if outcome == (3, b'\x00'):
                        replacement = r
                        sockets.append(r)
                        assert read_frame(r) == (4, b'\x00\x00')
                        break
                    assert outcome == (3, b'\x03')
                    r.close()
                    time.sleep(.02)
                assert replacement is not None, 'released identity not reusable'
            finally:
                for sock in sockets:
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
            assert 'M2-B AUTH-ONLY' in logs, logs
    print('PASS M2-B auth TCP: challenge, HMAC, duplicate, invalid, timeout, 32 identities')


if __name__ == '__main__':
    main()
