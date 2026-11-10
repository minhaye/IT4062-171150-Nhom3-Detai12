#!/usr/bin/env python3
"""Actual canonical Server + integrated C++ Agent, TEST-ONLY fake backend.

Python Controller is a MOCK. No production simulator, real Controller, telemetry,
hardware or full real E2E claim. Process coordination uses observable lines/frames.
"""
import os
from pathlib import Path
import secrets
import socket
import struct
import sys
import tempfile

from test_auth_listener import auth_client, frame, read_frame
from test_vehicle_network_real import Process


def scenario(server_binary, harness, controller_first):
    keys = [secrets.token_bytes(32), secrets.token_bytes(32)]
    with tempfile.TemporaryDirectory(prefix='vctl-i03b-', dir='/tmp/opencode') as directory:
        config = Path(directory) / 'pairs.tsv'
        fd = os.open(config, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        with os.fdopen(fd, 'w', encoding='ascii') as stream:
            stream.write(f'pair_01\tcontroller_01\t{keys[0].hex()}\tvehicle_01\t{keys[1].hex()}\n')
        server = Process([server_binary, '--listen', '127.0.0.1', '--port', '0', '--pairs-file', str(config)])
        agent = None
        controller = None
        try:
            port = int(server.wait_line('LISTENING ').split()[-1])
            if controller_first:
                controller, _ = auth_client(port, 'controller_01', keys[0])
                assert read_frame(controller) == (3, b'\x00')
                assert read_frame(controller) == (4, b'\x00\x00')
            env = os.environ.copy(); env['VCTL_PSK_HEX'] = keys[1].hex()
            agent = Process([harness, '--host', '127.0.0.1', '--port', str(port), '--id', 'vehicle_01'], env)
            agent.wait_line('NETWORK kind=3')  # actual AUTH_RESULT OK
            agent.wait_line('NETWORK kind=4 code=0')
            print('I-03B Python MOCK Controller; deterministic TEST-ONLY C++ fake backend', flush=True)
            if not controller_first:
                controller, _ = auth_client(port, 'controller_01', keys[0])
                assert read_frame(controller) == (3, b'\x00')
                assert read_frame(controller) == (4, b'\x00\x00')
            assert read_frame(controller) == (4, b'\x01\x01')
            assert read_frame(controller) == (9, b'\x00\x02')
            # Two routed locked controls prove receipt barrier retirement: the
            # Server cannot forward seq2 until genuine serialized receipt1 arrives.
            for seq in (1, 2):
                controller.sendall(frame(5, struct.pack('!Ihh', seq, 30, -10)))
                agent.wait_line(f'DISPATCH type=5 seq={seq} valid=1')
            controller.sendall(frame(11, struct.pack('!I', 3)))
            assert read_frame(controller) == (12, struct.pack('!IB', 3, 0))
            agent.wait_line('STATE applied=0 armed=1 mode=0 reason=2 submissions=0 neutral=1')
            controller.sendall(frame(5, struct.pack('!Ihh', 4, 30, -10)))
            assert read_frame(controller) == (9, b'\x01\x03')
            agent.wait_line('STATE applied=4 armed=1 mode=1 reason=3 submissions=1 neutral=0')
            controller.sendall(frame(7, struct.pack('!IB', 5, 1)))
            assert read_frame(controller) == (9, b'\x00\x04')
            agent.wait_line('STATE applied=4 armed=0 mode=0 reason=4 submissions=1 neutral=1')
            controller.sendall(frame(11, struct.pack('!I', 6)))
            assert read_frame(controller) == (12, struct.pack('!IB', 6, 0))
            controller.sendall(frame(5, struct.pack('!Ihh', 7, -25, 5)))
            assert read_frame(controller) == (9, b'\x01\x03')
            agent.wait_line('STATE applied=7 armed=1 mode=1 reason=3 submissions=2 neutral=0')
            controller.shutdown(socket.SHUT_RDWR); controller.close(); controller = None
            agent.wait_line('NETWORK kind=4 code=0')
            agent.wait_line('STATE applied=7 armed=0 mode=0 reason=2 submissions=2 neutral=1')
            assert agent.finish(terminate=True) == 0
            assert server.child.poll() is None
            order = 'Controller-first' if controller_first else 'Vehicle-first'
            print(f'PASS I-03B REAL SERVER INTEGRATION ({order}): auth, activation/status, locked receipts/barrier release, '
                  'UNSTOP result, genuine fake acceptance, STOP/rearm, Controller OFFLINE SAFE; NOT full real E2E', flush=True)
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
