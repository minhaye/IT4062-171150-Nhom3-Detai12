#!/usr/bin/env python3
"""DIC-1 process acceptance: actual Server with disposable TCP mock peers only."""
import contextlib
import hashlib
import os
import select
import shlex
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

from test_auth_listener import auth_client, frame, read_frame, expect_close
from test_routing_tcp import control, receipt, no_frame


BINARY = 'build/bin/vctl-server'
KEYS = {name: hashlib.sha256(('F01-disposable-' + name).encode()).digest()
        for name in ('c1', 'v1', 'c2', 'v2')}


def row(pair='p1', controller='c1', vehicle='v1'):
    return '\t'.join((pair, controller, KEYS[controller].hex(), vehicle,
                      KEYS[vehicle].hex().upper())) + '\n'


class ServerCLI(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='vctl-F01-')
        self.addCleanup(self.temp.cleanup)
        self.config = Path(self.temp.name) / 'pairs.tsv'
        self.config.write_text('# disposable test-only pairs\n\n' + row() + row('p2', 'c2', 'v2'),
                               encoding='ascii')
        self.config.chmod(0o600)

    def check_redacted(self, output):
        for key in KEYS.values():
            self.assertNotIn(key.hex(), output)
            self.assertNotIn(key.hex().upper(), output)

    def reject(self, args, code=2, diagnostic=None, label='invalid CLI/config'):
        print('F01 negative command:', shlex.join([BINARY, *args]), f'[{label}]', flush=True)
        result = subprocess.run([BINARY, *args], capture_output=True, text=True, timeout=4)
        output = result.stdout + result.stderr
        self.check_redacted(output)
        # Do not include captured values/rows in assertion output.
        self.assertEqual(result.returncode, code, 'unexpected startup exit status')
        self.assertNotIn('LISTENING ', output)
        if diagnostic:
            self.assertIn(diagnostic, output)
        print(f'F01 negative startup: exit={result.returncode}; no LISTENING; '
              f'diagnostic={output.strip()}', flush=True)

    @contextlib.contextmanager
    def server(self, *args):
        command = [BINARY, '--pairs-file', str(self.config), *args]
        print('F01 process:', shlex.join(command), flush=True)
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        output = b''
        listening = False
        try:
            deadline = time.monotonic() + 4
            while b'LISTENING ' not in output:
                self.assertLess(time.monotonic(), deadline, 'startup deadline')
                if select.select([process.stdout], [], [], 0.1)[0]:
                    chunk = os.read(process.stdout.fileno(), 4096)
                    self.assertTrue(chunk, 'Server exited before LISTENING (F01)')
                    output += chunk
            line = next(line for line in output.decode().splitlines()
                        if line.startswith('LISTENING '))
            _, ip, port = line.split()
            listening = True
            print('F01 observed:', line, flush=True)
            yield ip, int(port)
            self.assertIsNone(process.poll(), 'Server unexpectedly exited')
        finally:
            if process.poll() is None:
                process.terminate()
            try:
                rest, _ = process.communicate(timeout=4)
            except subprocess.TimeoutExpired:
                process.kill()
                process.communicate()
                self.fail('Server did not stop on SIGTERM')
            self.check_redacted((output + rest).decode())
            print(f'F01 process shutdown: exit={process.returncode}; diagnostics redacted', flush=True)
            if not listening:
                print('F01 startup diagnostic:', (output + rest).decode().strip(), flush=True)
            if listening:
                self.assertEqual(process.returncode, 0, 'Server shutdown exit status')

    def test_required_pairs_file(self):
        # With port 0 the unchanged M1 observer starts instead of failing.
        self.reject([], diagnostic='--pairs-file')
        self.reject(['--port', '0'], diagnostic='--pairs-file')
        self.reject(['--pairs-file'], diagnostic='Usage:')
        self.reject(['--pairs-file', ''], diagnostic='--pairs-file')
        self.reject(['--pairs-file', str(self.config) + '.missing'])

    def test_defaults(self):
        # A busy port is a genuine environment blocker, not a conformance PASS.
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', 9000))
        with self.server() as (ip, port):
            self.assertEqual((ip, port), ('127.0.0.1', 9000))
            sock, _ = auth_client(port, 'c1', KEYS['c1'])
            with sock:
                self.assertEqual(read_frame(sock), (3, b'\x00'))
                self.assertEqual(read_frame(sock), (4, b'\x00\x00'))

    def test_explicit_overrides(self):
        # Override the address without exposing disposable credentials off-host.
        with self.server('--listen', '127.0.0.2', '--port', '0') as (ip, port):
            self.assertEqual(ip, '127.0.0.2')
            self.assertGreater(port, 0)
            self.assertNotEqual(port, 9000)
            with socket.create_connection((ip, port), timeout=2) as sock:
                self.assertEqual(read_frame(sock)[0], 1)

    def test_cli_errors(self):
        for args in (['--unknown', 'x'], ['--listen'], ['--port'],
                     ['--credentials', str(self.config)], ['positional'],
                     ['--pairs-file', str(self.config), '--listen', 'not-an-ip']):
            self.reject(args)
        for port in ('-1', '65536', 'abc', '12x', '', '+1', ' 1'):
            self.reject(['--pairs-file', str(self.config), '--port', port])

    def test_invalid_config_before_listen(self):
        good = self.config.read_text()
        for label, text in (
                ('empty file', ''), ('malformed row', 'broken\n'),
                ('valid prefix then malformed row', good + 'broken\n'),
                ('duplicate pair ID', row() + row('p1', 'c2', 'v2')),
                ('duplicate client ID', row() + row('p2', 'c1', 'v2')),
                ('legacy incomplete pair', 'c1 CONTROLLER p1 ' + KEYS['c1'].hex() + '\n'),
                ('33-byte PSK', row().replace(KEYS['c1'].hex(), KEYS['c1'].hex() + 'aa')),
                ('non-hex PSK', row().replace(KEYS['v1'].hex().upper(), 'g' * 64))):
            self.config.write_text(text)
            # If startup attempted bind first it would exit 1, not config exit 2.
            with socket.socket() as blocker:
                blocker.bind(('127.0.0.1', 0))
                blocker.listen()
                self.reject(['--pairs-file', str(self.config), '--port',
                             str(blocker.getsockname()[1])], diagnostic='credentials error:',
                            label=label)
        self.config.write_text(good)
        self.config.chmod(0o644)
        self.reject(['--pairs-file', str(self.config)], diagnostic='owner-only')
        self.config.chmod(0o600)
        with socket.socket() as blocker:
            blocker.bind(('127.0.0.1', 0))
            blocker.listen()
            self.reject(['--pairs-file', str(self.config), '--port',
                         str(blocker.getsockname()[1])], code=1, diagnostic='bind/listen')

    def test_authentication_pairing_and_routing(self):
        with self.server('--listen', '127.0.0.1', '--port', '0') as (_, port):
            with contextlib.ExitStack() as stack:
                def login(name, key=None, expected=0):
                    sock, _ = auth_client(port, name, KEYS.get(name) if key is None else key)
                    stack.enter_context(sock)
                    self.assertEqual(read_frame(sock), (3, bytes([expected])))
                    if expected:
                        expect_close(sock)
                    else:
                        self.assertEqual(read_frame(sock), (4, b'\x00\x00'))
                    return sock

                c1 = login('c1')
                v2 = login('v2')
                no_frame(c1)
                no_frame(v2)
                login('v1', KEYS['c1'], expected=2)  # Different PSKs, no role/key confusion.
                login('unknown', KEYS['c1'], expected=1)
                v1 = login('v1')
                self.assertEqual(read_frame(c1), (4, b'\x01\x01'))
                self.assertEqual(read_frame(v1), (4, b'\x01\x01'))
                c2 = login('c2')
                self.assertEqual(read_frame(c2), (4, b'\x01\x01'))
                self.assertEqual(read_frame(v2), (4, b'\x01\x01'))
                login('c1', expected=3)
                for c, v, value in ((c1, v1, 21), (c2, v2, -17)):
                    c.sendall(control(1, value, -value))
                    self.assertEqual(read_frame(v), (5, struct.pack('!Ihh', 1, value, -value)))
                    v.sendall(receipt(1))
                    payload = struct.pack('!IIhh', 1, 1, value, -value)
                    v.sendall(frame(8, payload))
                    self.assertEqual(read_frame(c), (8, payload))
                v1.sendall(control(2))
                self.assertEqual(read_frame(v1), (10, b'\x02\x05'))
                no_frame(v2)
                v1.close()
                self.assertEqual(read_frame(c1), (4, b'\x00\x02'))
                no_frame(c2)
                print('F01 smoke: 2 configured pairs authenticated; correct roles, HMAC, '
                      'duplicate rejection, bidirectional routes and OFFLINE isolation', flush=True)


if __name__ == '__main__':
    if len(sys.argv) > 1 and not sys.argv[1].startswith('-'):
        BINARY = sys.argv.pop(1)
    unittest.main(verbosity=2)
