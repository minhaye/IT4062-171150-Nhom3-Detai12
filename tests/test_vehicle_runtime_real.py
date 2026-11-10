#!/usr/bin/env python3
"""Real canonical Server + production runtime; TEST-ONLY C++ Fake Backend and
Python MOCK Controller. Frame/line coordination, no sleep-based correctness proof.
"""
import os
from pathlib import Path
import secrets
import socket
import struct
import sys
import tempfile
import time

from test_auth_listener import auth_client, frame, read_frame
from test_vehicle_network_real import Process


def scenario(server_binary, harness, controller_first):
    keys = [secrets.token_bytes(32), secrets.token_bytes(32)]
    with tempfile.TemporaryDirectory(prefix='vctl-i03c-', dir='/tmp/opencode') as directory:
        config = Path(directory) / 'pairs.tsv'
        fd = os.open(config, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, 'w', encoding='ascii') as stream:
            stream.write(f'pair_01\tcontroller_01\t{keys[0].hex()}\tvehicle_01\t{keys[1].hex()}\n')
        server = Process([server_binary, '--listen', '127.0.0.1', '--port', '0', '--pairs-file', str(config)])
        agent = controller = None
        samples = []

        def connect_controller():
            peer, _ = auth_client(port, 'controller_01', keys[0])
            assert read_frame(peer) == (3, b'\x00')
            assert read_frame(peer) == (4, b'\x00\x00')
            return peer

        def until(kind, payload=None):
            for _ in range(32):
                typ, body = read_frame(controller)
                if typ == 8:
                    sample = struct.unpack('!IIhh', body)
                    assert sample[0] > (samples[-1][0] if samples else 0)
                    samples.append(sample)
                    print(f'ROUTED TELEMETRY seq={sample[0]} last_applied={sample[1]} '
                          f'throttle={sample[2]} steering={sample[3]}', flush=True)
                    if kind == 8 and (payload is None or sample[1:] == payload):
                        return sample
                elif typ == kind and (payload is None or body == payload):
                    return body
                else:
                    raise AssertionError(f'unexpected non-telemetry message type={typ}')
            raise AssertionError('frame budget exhausted')

        try:
            port = int(server.wait_line('LISTENING ').split()[-1])
            if controller_first:
                controller = connect_controller()
            env = os.environ.copy(); env['VCTL_PSK_HEX'] = keys[1].hex()
            agent = Process([harness, '--host', '127.0.0.1', '--port', str(port), '--id', 'vehicle_01',
                             '--backend', 'simulated', '--reconnect-ms', '0'], env)
            agent.wait_line('NETWORK kind=3')
            agent.wait_line('NETWORK kind=4 code=0')
            if not controller_first:
                controller = connect_controller()
            assert read_frame(controller) == (4, b'\x01\x01')
            until(9, b'\x00\x02')
            first = until(8, (0, 0, 0))
            assert first[0] == 1
            # Neutral/armed alone never fabricates acceptance.
            controller.sendall(frame(11, struct.pack('!I', 1)))
            until(12, struct.pack('!IB', 1, 0))
            agent.wait_line('STATE applied=0 armed=1 mode=0 reason=2 submissions=0 neutral=1')
            controller.sendall(frame(5, struct.pack('!Ihh', 2, 30, -10)))
            until(9, b'\x01\x03')
            agent.wait_line('FAKE_SUBMIT receipt_queued=1 prior_applied=0')
            agent.wait_line('STATE applied=2 armed=1 mode=1 reason=3 submissions=1 neutral=0')
            until(8, (2, 30, -10))
            # seq3 can reach backend only after actual serialized receipt2 releases
            # the real Server's one-control gate; not an invented receipt model.
            controller.sendall(frame(5, struct.pack('!Ihh', 3, -25, 5)))
            agent.wait_line('FAKE_SUBMIT receipt_queued=1 prior_applied=2')
            agent.wait_line('STATE applied=3 armed=1 mode=1 reason=3 submissions=2 neutral=0')
            until(8, (3, -25, 5))
            controller.sendall(frame(7, struct.pack('!IB', 4, 1)))
            until(9, b'\x00\x04')
            agent.wait_line('STATE applied=3 armed=0 mode=0 reason=4 submissions=2 neutral=1')
            neutral = until(8, (3, 0, 0))
            # Live cadence observation only. Exact 99/100ms is deterministic C++.
            t0 = time.monotonic(); until(8, (3, 0, 0)); elapsed = time.monotonic() - t0
            assert 0.02 < elapsed < 0.5, elapsed
            controller.shutdown(socket.SHUT_RDWR); controller.close(); controller = None
            agent.wait_line('NETWORK kind=4 code=0')
            # New Controller lifecycle: no cached old axes/correlation. Vehicle
            # telemetry counter continues; this is NOT a new Vehicle auth session.
            controller = connect_controller()
            assert read_frame(controller) == (4, b'\x01\x01')
            until(9, b'\x00\x04')
            fresh = until(8, (0, 0, 0))
            assert fresh[0] > neutral[0]
            controller.sendall(frame(5, struct.pack('!Ihh', 1, 100, 100)))
            # Locked input is receipted, never automatically submitted/replayed.
            until(8, (0, 0, 0))
            controller.shutdown(socket.SHUT_RDWR); controller.close(); controller = None
            agent.wait_line('NETWORK kind=4 code=0')
            assert agent.finish(terminate=True) == 0
            assert b'SHUTDOWN backend_stopped=1 exit=0' in agent.output
            assert server.child.poll() is None
            order = 'Controller-first' if controller_first else 'Vehicle-first'
            print(f'PASS I-03C REAL SERVER SMOKE ({order}): TCP auth/ONLINE, UNSTOP/result, '
                  f'receipt gate2->3, genuine fake acceptance, routed telemetry/SAFE, peer retirement; '
                  f'cadence observation={elapsed:.3f}s; NOT production backend/full E2E', flush=True)
        finally:
            if controller is not None:
                controller.close()
            if agent is not None and agent.child.poll() is None:
                agent.finish(terminate=True)
            assert server.finish(terminate=True) == 0
            for process in (agent, server):
                if process is not None:
                    text = process.output.decode()
                    assert all(key.hex() not in text and key.hex().upper() not in text for key in keys)
                    print(text.strip(), flush=True)


if __name__ == '__main__':
    for controller_first in (False, True):
        scenario(*sys.argv[1:], controller_first)
