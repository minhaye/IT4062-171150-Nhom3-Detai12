#!/usr/bin/env python3
"""Actual production Server + production Agent/SimulatedBackend over TCP.
Only the Controller is a Python mock. No test backend, wrapper or Vehicle proxy.
Use frame/process observations, bounded deadlines and temporary private keys.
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


def scenario(server_binary, agent_binary, controller_first):
    keys = [secrets.token_bytes(32), secrets.token_bytes(32)]
    processes = []
    agent = controller = None
    samples = []
    with tempfile.TemporaryDirectory(prefix='vctl-i03d-') as directory:
        config = Path(directory) / 'pairs.tsv'
        fd = os.open(config, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, 'w', encoding='ascii') as stream:
            stream.write(f'pair_01\tcontroller_01\t{keys[0].hex()}\tvehicle_01\t{keys[1].hex()}\n')

        def launch_server(port):
            p = Process([server_binary, '--listen', '127.0.0.1', '--port', str(port), '--pairs-file', str(config)])
            processes.append(p)
            actual_port = int(p.wait_line('LISTENING ').split()[-1])
            return p, actual_port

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
                    assert sample[0] > (samples[-1][0] if samples else 0), sample
                    samples.append(sample)
                    print(f'I-03D TELEMETRY seq={sample[0]} accepted={sample[1]} '
                          f'axes=({sample[2]},{sample[3]})', flush=True)
                    if kind == 8 and (payload is None or sample[1:] == payload):
                        return sample
                elif typ == kind and (payload is None or body == payload):
                    return body
                else:
                    raise AssertionError(f'unexpected frame type={typ} payload={body.hex()}')
            raise AssertionError('bounded frame budget exhausted')

        def arm(seq):
            controller.sendall(frame(11, struct.pack('!I', seq)))
            assert until(12) == struct.pack('!IB', seq, 0), 'correlated UNSTOP result'
            print(f'I-03D correlated UNSTOP_RESULT seq={seq} result=OK (arm only)', flush=True)

        def control(seq, throttle, steering, status=True):
            controller.sendall(frame(5, struct.pack('!Ihh', seq, throttle, steering)))
            if status:
                until(9, b'\x01\x03')
            return until(8, (seq, throttle, steering))

        try:
            server, port = launch_server(0)
            if controller_first:
                controller = connect_controller()
            env = os.environ.copy(); env['VCTL_PSK_HEX'] = keys[1].hex()
            agent = Process([agent_binary, '--host', '127.0.0.1', '--port', str(port),
                             '--id', 'vehicle_01', '--backend', 'simulated', '--reconnect-ms', '100'], env)
            processes.append(agent)
            agent.wait_line('Vehicle state: applied=0 armed=0 mode=0 reason=2 ready=1 faulted=0 known=1 safe_pending=0 throttle=0 steering=0 fence=1')
            agent.wait_line('Vehicle network: kind=3')
            agent.wait_line('Vehicle network: kind=4 connection=1 code=0')
            if not controller_first:
                controller = connect_controller()
            assert read_frame(controller) == (4, b'\x01\x01')
            until(9, b'\x00\x02')
            assert until(8, (0, 0, 0))[0] == 1
            arm(1)
            agent.wait_line('Vehicle state: applied=0 armed=1 mode=0 reason=2 ready=1 faulted=0 known=1 safe_pending=0 throttle=0 steering=0')
            control(2, 30, -10)
            control(3, -25, 5, status=False)
            print('I-03D receipt gate2->3 released by actual Agent CONTROL_RECEIVED; '
                  'production acceptance3 confirmed by telemetry (receipt is NOT routed to Controller)', flush=True)
            controller.sendall(frame(7, struct.pack('!IB', 4, 1)))
            until(9, b'\x00\x04'); until(8, (3, 0, 0))
            # Adjacent STOP then UNSTOP. Production application gate is unchanged.
            controller.sendall(frame(7, struct.pack('!IB', 5, 1)) + frame(11, struct.pack('!I', 6)))
            assert until(12) == struct.pack('!IB', 6, 0)
            until(8, (3, 0, 0))
            control(7, 45, -15)
            t0 = time.monotonic()
            until(9, b'\x00\x05'); until(8, (7, 0, 0))
            elapsed = time.monotonic() - t0
            assert elapsed < 1.5, 'freshness timeout did not make timely live progress'
            print(f'I-03D timeout SAFE without STOP; observed after active sample={elapsed:.3f}s '
                  '(exact249/250ms proven by deterministic test)', flush=True)
            controller.sendall(frame(5, struct.pack('!Ihh', 8, 99, 99)))
            until(8, (7, 0, 0))
            arm(9); before_disconnect = control(10, 60, -20)
            controller.shutdown(socket.SHUT_RDWR); controller.close(); controller = None
            agent.wait_line('Vehicle network: kind=4 connection=1 code=0')
            agent.wait_line('Vehicle state: applied=10 armed=0 mode=0 reason=2 ready=1 faulted=0 known=1 safe_pending=0 throttle=0 steering=0')
            print('I-03D Controller disconnect: production logical SAFE observed before reconnect', flush=True)
            controller = connect_controller()
            assert read_frame(controller) == (4, b'\x01\x01')
            until(9, b'\x00\x02')
            fresh = until(8, (0, 0, 0))
            assert fresh[0] > before_disconnect[0], 'Vehicle-session telemetry sequence must continue'
            until(8, (0, 0, 0))
            controller.sendall(frame(5, struct.pack('!Ihh', 1, 99, 99)))
            until(8, (0, 0, 0))
            arm(2); control(3, 55, -35)
            # Definitive own Server loss, no last STOP; actual process retries.
            server.child.kill(); assert server.finish() == -9
            agent.wait_line('Vehicle network: kind=6 connection=1')
            agent.wait_line('Vehicle state: applied=3 armed=0 mode=0 reason=2 ready=1 faulted=0 known=1 safe_pending=0 throttle=0 steering=0')
            controller.close(); controller = None
            print('I-03D killed Server: immediate logical SAFE observed, no STOP/250ms dependency', flush=True)
            server, restarted_port = launch_server(port)
            assert restarted_port == port
            agent.wait_line('Vehicle network: kind=3 connection=')
            agent.wait_line(' code=0 reason=0 failure=none')
            controller = connect_controller()
            assert read_frame(controller) == (4, b'\x01\x01')
            samples.clear()  # new Vehicle authentication, not Controller-only reset
            until(9, b'\x00\x02')
            assert until(8, (0, 0, 0))[0] == 1
            until(8, (0, 0, 0))
            controller.sendall(frame(5, struct.pack('!Ihh', 1, 100, 100)))
            until(8, (0, 0, 0))
            arm(2); control(3, -35, 25)
            print('I-03D reconnect: fresh auth/telemetry1, no stale setpoint/sample replay; '
                  'locked input ignored for actuation until new UNSTOP+control', flush=True)
            assert agent.finish(terminate=True) == 0, 'production confirmed-SAFE signal shutdown'
            assert b'Vehicle shutdown: exit=0' in agent.output
            until(4, b'\x00\x02')
            # Vehicle-only process replacement: the same Controller TCP session
            # survives and its command counter must NOT restart at1.
            agent = Process([agent_binary, '--host', '127.0.0.1', '--port', str(port),
                             '--id', 'vehicle_01', '--backend', 'simulated', '--reconnect-ms', '100'], env)
            processes.append(agent)
            assert until(4) == b'\x01\x01'
            samples.clear()
            until(9, b'\x00\x02')
            assert until(8, (0, 0, 0))[0] == 1
            controller.sendall(frame(5, struct.pack('!Ihh', 53, 90, 90)))
            until(8, (0, 0, 0))
            arm(54); control(55, -20, 30)
            print('I-03D Vehicle-only replacement: Controller session survives, continued53/54/55 '
                  'sequences, telemetry restarts1, no automatic motion/replay', flush=True)
            assert agent.finish(terminate=True) == 0
            controller.close(); controller = None
            assert server.finish(terminate=True) == 0
            order = 'Controller-first' if controller_first else 'Vehicle-first'
            print(f'PASS I-03D PRODUCTION TCP ({order}): real Server+Agent+SimulatedBackend; '
                  'HMAC/ACTIVE, correlated arm, receipt gate, accepted axes/telemetry, STOP/latest SAFE, '
                  'freshness, Controller loss, Server loss/reconnect, no replay, clean shutdown. '
                  'MOCK Controller only; NOT real Controller CLI/hardware E2E.', flush=True)
        finally:
            if controller is not None:
                controller.close()
            for process in reversed(processes):
                if process.child.poll() is None:
                    process.finish(terminate=True)
                text = process.output.decode()
                assert all(key.hex() not in text and key.hex().upper() not in text for key in keys)
                print(text.strip(), flush=True)


if __name__ == '__main__':
    for controller_first in (False, True):
        scenario(*sys.argv[1:], controller_first)
