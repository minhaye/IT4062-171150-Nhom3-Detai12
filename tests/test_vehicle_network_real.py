#!/usr/bin/env python3
"""I-03A real canonical Server + actual Agent network implementation.

Controller is explicitly a Python TCP MOCK, solely for readiness/control fault
injection. No Vehicle mock, VehicleSafety/backend, telemetry or application E2E.
Credentials are random, owner-only, outside Git, removed on completion.
"""
import contextlib
import os
from pathlib import Path
import secrets
import select
import shlex
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest

from test_auth_listener import auth_client, frame, read_frame

SERVER = 'build/bin/vctl-server'
HARNESS = 'build/tests/vehicle-network-harness'


class Process:
    def __init__(self, command, env=None):
        print('I-03A command:', shlex.join(command), flush=True)
        self.child = subprocess.Popen(command, env=env, stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT)
        self.output = b''
        self.searched = 0

    def wait_line(self, text, timeout=5):
        end = time.monotonic() + timeout
        while True:
            # A pipe read need not contain a whole diagnostic line.
            lines = self.output.decode().split('\n')[:-1]
            for index in range(self.searched, len(lines)):
                if text in lines[index]:
                    self.searched = index + 1
                    return lines[index]
            left = end - time.monotonic()
            if left <= 0:
                raise AssertionError('process observation deadline: ' + text)
            if not select.select([self.child.stdout], [], [], left)[0]:
                raise AssertionError('process observation timed out: ' + text)
            chunk = os.read(self.child.stdout.fileno(), 4096)
            if not chunk:
                raise AssertionError('process ended before observation: ' + text)
            self.output += chunk

    def finish(self, terminate=False):
        if terminate and self.child.poll() is None:
            self.child.terminate()
        try:
            rest, _ = self.child.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            self.child.kill()
            self.child.communicate()
            raise AssertionError('process exceeded bounded shutdown') from None
        self.output += rest
        return self.child.returncode


class RealServerNetwork(unittest.TestCase):
    def setUp(self):
        self.keys = [secrets.token_bytes(32) for _ in range(3)]

    def safe_output(self, process):
        text = process.output.decode()
        self.assertTrue(all(key.hex() not in text and key.hex().upper() not in text
                            for key in self.keys), 'credential redaction check failed')
        print(text.strip(), flush=True)

    @contextlib.contextmanager
    def server(self):
        root = Path('/tmp/opencode') if Path('/tmp/opencode').is_dir() else None
        with tempfile.TemporaryDirectory(prefix='vctl-i03a-', dir=root) as directory:
            config = Path(directory) / 'pairs.tsv'
            # Open owner-only from the first write, not chmod after disclosure.
            fd = os.open(config, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            with os.fdopen(fd, 'w', encoding='ascii') as stream:
                stream.write('\t'.join(('pair_01', 'controller_01', self.keys[0].hex(),
                                        'vehicle_01', self.keys[1].hex())) + '\n')
            server = Process([SERVER, '--listen', '127.0.0.1', '--port', '0',
                              '--pairs-file', str(config)])
            try:
                line = server.wait_line('LISTENING ')
                port = int(line.split()[-1])
                yield port
            finally:
                self.assertEqual(server.finish(terminate=True), 0, 'canonical Server exit')
                self.safe_output(server)

    def launch(self, port, key=None, *extra):
        env = os.environ.copy()
        env['VCTL_PSK_HEX'] = (self.keys[1] if key is None else key).hex()
        process = Process([HARNESS, '--host', '127.0.0.1', '--port', str(port),
                           '--id', 'vehicle_01', '--run-ms', '15000', *extra], env)
        self.addCleanup(self.cleanup_process, process)
        return process

    def cleanup_process(self, process):
        if process.child.poll() is None:
            process.finish(terminate=True)

    def controller(self, port):
        print('I-03A Python MOCK Controller: authentication/readiness only', flush=True)
        controller, _ = auth_client(port, 'controller_01', self.keys[0])
        self.addCleanup(controller.close)
        self.assertEqual(read_frame(controller), (3, b'\x00'))
        return controller

    def test_vehicle_first_lifecycle(self):
        with self.server() as port:
            agent = self.launch(port)
            for label in ('TCP_CONNECTED', 'AUTH_CHALLENGE_VALID', 'AUTH_RESPONSE_SENT',
                          'AUTH_RESULT_OK_WAITING', 'PEER_OFFLINE_OBSERVED'):
                agent.wait_line(label)
            controller = self.controller(port)
            self.assertEqual(read_frame(controller), (4, b'\x00\x00'))
            self.assertEqual(read_frame(controller), (4, b'\x01\x01'))
            online = agent.wait_line('PEER_ONLINE_OBSERVED')
            self.assertIn('peer_lifecycle=1', online)
            controller.close()
            agent.wait_line('PEER_OFFLINE_OBSERVED')
            # OFFLINE then a new MOCK Controller yields a new local peer lifecycle.
            controller = self.controller(port)
            self.assertEqual(read_frame(controller), (4, b'\x00\x00'))
            self.assertEqual(read_frame(controller), (4, b'\x01\x01'))
            online = agent.wait_line('PEER_ONLINE_OBSERVED')
            self.assertIn('peer_lifecycle=2', online)
            self.assertEqual(agent.finish(terminate=True), 0, 'authenticated observation exit')
            self.safe_output(agent)
        print('PASS I-03A REAL TCP: canonical Server HMAC; Vehicle-first OFFLINE/ONLINE/'
              'OFFLINE/ONLINE; MOCK Controller; NO backend/E2E', flush=True)

    def test_controller_first_and_fail_closed(self):
        with self.server() as port:
            controller = self.controller(port)
            self.assertEqual(read_frame(controller), (4, b'\x00\x00'))
            agent = self.launch(port)
            agent.wait_line('AUTH_RESULT_OK_WAITING')
            agent.wait_line('PEER_ONLINE_OBSERVED')
            self.assertEqual(read_frame(controller), (4, b'\x01\x01'))
            print('I-03A MOCK Controller injects CONTROL_STATE: must close, no fabricated receipt',
                  flush=True)
            controller.sendall(frame(5, struct.pack('!Ihh', 1, 20, -10)))
            agent.wait_line('failure=unsupported-application')
            self.assertEqual(agent.finish(), 1, 'unimplemented application must fail closed')
            self.assertEqual(read_frame(controller)[0], 4, 'Server reports failed Vehicle lifecycle')
            self.safe_output(agent)
        print('PASS I-03A REAL TCP: Controller-first auth/readiness; CONTROL_STATE fail-closed; '
              'NO VehicleSafety/backend/E2E', flush=True)

    def test_real_auth_rejection(self):
        with self.server() as port:
            for identity, key, code in [('vehicle_01', self.keys[2], 2),
                                        ('unknown_vehicle', self.keys[1], 1)]:
                args = [] if identity == 'vehicle_01' else ['--id', identity]
                agent = self.launch(port, key, *args)
                agent.wait_line('AUTH_RESPONSE_SENT')
                agent.wait_line(f'code={code} reason=0 failure=auth-rejected')
                self.assertEqual(agent.finish(), 2, 'credential rejection exit')
                self.safe_output(agent)
            # Failed credentials did not acquire/poison the configured identity.
            agent = self.launch(port)
            agent.wait_line('PEER_OFFLINE_OBSERVED')
            self.assertEqual(agent.finish(terminate=True), 0)
            self.safe_output(agent)
        print('PASS I-03A REAL TCP: wrong PSK/unknown identity rejected; valid identity still authenticates',
              flush=True)

    def test_invalid_config_no_connection(self):
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.listen()
            port = listener.getsockname()[1]
            env = os.environ.copy()
            for value in (None, '', 'a' * 63, 'a' * 65, 'g' * 64):
                if value is None:
                    env.pop('VCTL_PSK_HEX', None)
                else:
                    env['VCTL_PSK_HEX'] = value
                command = [HARNESS, '--id', 'vehicle_01', '--port', str(port)]
                result = subprocess.run(command, env=env, capture_output=True, timeout=3)
                self.assertEqual(result.returncode, 2)
                self.assertFalse(select.select([listener], [], [], 0)[0], 'invalid PSK attempted TCP')
            env['VCTL_PSK_HEX'] = self.keys[1].hex()
            for extra in (['--backend', 'simulated'], ['--port', '0'], ['--id', 'bad id'],
                          ['--auth-timeout-ms', '0'], ['--connect-timeout-ms', '-1'],
                          ['--unknown', 'value'], ['--port', '65536'], ['--id']):
                result = subprocess.run([HARNESS, '--id', 'vehicle_01', '--port', str(port), *extra],
                                        env=env, capture_output=True, timeout=3)
                self.assertEqual(result.returncode, 2)
                self.assertFalse(select.select([listener], [], [], 0)[0], 'invalid CLI attempted TCP')
        print('PASS I-03A HARNESS CONFIG: missing/malformed PSK and invalid CLI rejected before TCP',
              flush=True)


if __name__ == '__main__':
    if len(sys.argv) > 1 and not sys.argv[1].startswith('-'):
        SERVER = sys.argv.pop(1)
    if len(sys.argv) > 1 and not sys.argv[1].startswith('-'):
        HARNESS = sys.argv.pop(1)
    unittest.main(verbosity=2)
