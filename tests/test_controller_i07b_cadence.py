#!/usr/bin/env python3
"""Observational cadence only: actual Controller, mock TCP Server (not E2E).

No wall-clock performance threshold is a CI gate. The receiver timestamps full
frames with monotonic_ns; optional strace timestamps send syscall entry, not the
internal publication deadline. Credentials/raw auth traces are never exported.
Usage: python3 tests/test_controller_i07b_cadence.py BINARY FRESH_OUTPUT [--trace]
"""
import hashlib
import hmac
import json
import os
from pathlib import Path
import secrets
import select
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_controller_i05b_cli import frame, receive
from test_controller_i06b_e2e import decode_trace


def distribution(values):
    return dict(count=len(values), min_ms=min(values), median_ms=statistics.median(values),
                mean_ms=statistics.mean(values), max_ms=max(values)) if values else dict(count=0)


def main():
    binary, output = Path(sys.argv[1]).resolve(), Path(sys.argv[2])
    traced = '--trace' in sys.argv[3:]
    output.mkdir(parents=True, exist_ok=False)
    key, nonce = secrets.token_bytes(32), secrets.token_bytes(32)
    observations, wakes, logs = [], [], bytearray()
    with tempfile.TemporaryDirectory(prefix='i07b-private-') as private, socket.socket() as listener:
        os.chmod(private, 0o700)
        listener.bind(('127.0.0.1', 0)); listener.listen(1); listener.settimeout(5)
        argv = [str(binary), '--port', str(listener.getsockname()[1]), '--id', 'controller_i07b_mock',
                '--operator-idle-ms', '60000']
        trace = Path(private)/'controller.trace'
        if traced:
            argv = ['strace', '-ttt', '-xx', '-s', '4096', '-e', 'trace=sendto,recvfrom,poll',
                    '-o', str(trace)] + argv
        p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             env=dict(os.environ, VCTL_PSK_HEX=key.hex()))
        try:
            peer, _ = listener.accept()
            with peer:
                peer.settimeout(5)
                peer.sendall(frame(1, nonce))
                kind, payload = receive(peer)
                assert kind == 2 and hmac.compare_digest(payload[32:], hmac.digest(key, nonce+payload[:32], hashlib.sha256))
                peer.sendall(frame(3, b'\0') + frame(4, b'\1\1'))
                # Wait through one idle period; input remains open (no EOF spin).
                time.sleep(.1)
                p.stdin.write(b'unstop\n'); p.stdin.flush()
                kind, payload = receive(peer); assert kind == 11
                peer.sendall(frame(12, payload+b'\0'))
                time.sleep(.1)
                assert not select.select([peer], [], [], 0)[0], 'control before new set'
                p.stdin.write(b'set 40 10\n'); p.stdin.flush()
                start = time.monotonic(); end = start+8; wake = start+.037
                buf = bytearray(); telemetry_seq = 0
                # Periodic socket RX and partial/empty stdin wake-ups perturb the
                # poll phase without refreshing valid human operator activity.
                while time.monotonic() < end:
                    now = time.monotonic()
                    if now >= wake:
                        telemetry_seq += 1
                        peer.sendall(frame(8, struct.pack('!IIhh', telemetry_seq, 0, 0, 0)))
                        p.stdin.write(b'\n'); p.stdin.flush()
                        wakes.append(time.monotonic_ns()); wake += .1
                    readable, _, _ = select.select([peer, p.stdout], [], [], max(0, min(end, wake)-time.monotonic()))
                    if p.stdout in readable:
                        logs.extend(os.read(p.stdout.fileno(), 65536))
                    if peer in readable:
                        data = peer.recv(4096); assert data
                        stamp = time.monotonic_ns(); buf.extend(data)
                        while len(buf) >= 8:
                            assert buf[:5] == b'VCTL\x03'
                            size = struct.unpack('!H', buf[6:8])[0]
                            if len(buf) < 8+size: break
                            kind = buf[5]; payload = bytes(buf[8:8+size]); del buf[:8+size]
                            assert kind == 5
                            seq, throttle, steering = struct.unpack('!Ihh', payload)
                            assert (throttle, steering) == (40, 10)
                            observations.append(dict(monotonic_ns=stamp, sequence=seq))
                assert not buf
                p.stdin.write(b'stop\nquit\n'); p.stdin.flush()
                tail, _ = p.communicate(timeout=5); logs.extend(tail)
                assert p.returncode == 0
        finally:
            if p.poll() is None: p.kill(); p.wait(timeout=5)
        assert key not in logs and key.hex().encode() not in logs
        (output/'controller.txt').write_bytes(logs)
        (output/'receiver.json').write_text(json.dumps(observations, indent=2)+'\n')
        (output/'wakeups.json').write_text(json.dumps(wakes)+'\n')
        intervals = [(b['monotonic_ns']-a['monotonic_ns'])/1e6 for a,b in zip(observations, observations[1:])]
        result = dict(binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest(), traced=traced,
                      observation='full-frame mock receiver monotonic_ns; not Controller deadline or E2E',
                      receiver=distribution(intervals), exit=p.returncode)
        if traced:
            # Decoder ignores poll lines and omits all authentication bytes.
            frames = decode_trace(trace)
            (output/'wire.json').write_text(json.dumps(frames, indent=2)+'\n')
            controls = [f['epoch'] for f in frames if f['direction']=='TX' and f['type']==5]
            result['send_syscall_entry'] = distribution([(b-a)*1000 for a,b in zip(controls, controls[1:])])
            (output/'poll.txt').write_text('\n'.join(line for line in trace.read_text().splitlines() if 'poll(' in line)+'\n')
        (output/'summary.json').write_text(json.dumps(result, indent=2)+'\n')
        print(json.dumps(result))


if __name__ == '__main__':
    main()
