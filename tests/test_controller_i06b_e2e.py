#!/usr/bin/env python3
"""Bounded one-pair production E2E; Python orchestrates, never speaks VCTL.

Requires preinstalled strace and stdbuf. Raw syscall/auth material and fresh
credentials stay in a private temporary directory outside Git and are removed.
Only decoded non-auth command/telemetry/result observations are exported.
Run from repository root with an external evidence output directory argument.
This observational smoke is deliberately NOT part of the stable make test gate.
"""
import argparse
import errno
import hashlib
import json
import os
from pathlib import Path
import pty
import re
import secrets
import select
import shutil
import signal
import struct
import subprocess
import tempfile
import time


class Run:
    def __init__(self):
        self.processes = []
        self.streams = {}
        self.logs = {}
        self.actions = []

    def launch(self, name, argv, env=None, terminal=False):
        if terminal:
            master, slave = pty.openpty()
            stdout = slave
        else:
            master = slave = None
            stdout = subprocess.PIPE
        try:
            child = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=stdout,
                                     stderr=subprocess.PIPE, env=env, start_new_session=True)
        finally:
            if slave is not None:
                os.close(slave)
        self.processes.append((name, child))
        self.logs[name] = bytearray()
        self.streams[master if terminal else child.stdout.fileno()] = name
        self.streams[child.stderr.fileno()] = name
        self.actions.append(dict(event='launch', name=name, argv=argv, pid=child.pid,
                                 epoch=time.time(), monotonic=time.monotonic()))
        return child

    def pump(self, duration):
        end = time.monotonic() + duration
        while self.streams and time.monotonic() < end:
            ready, _, _ = select.select(list(self.streams), [], [], max(0, end-time.monotonic()))
            for fd in ready:
                try:
                    data = os.read(fd, 8192)
                except OSError as error:
                    if error.errno != errno.EIO:
                        raise
                    data = b''
                if data:
                    self.logs[self.streams[fd]].extend(data)
                else:
                    del self.streams[fd]

    def wait(self, name, marker, offset=0, timeout=5):
        end = time.monotonic() + timeout
        while marker not in self.logs[name][offset:]:
            assert time.monotonic() < end, f'{name}: missing {marker!r}'
            self.pump(min(0.05, max(0, end-time.monotonic())))
        return bytes(self.logs[name][offset:])

    def command(self, child, text):
        self.actions.append(dict(event='input', text=text, epoch=time.time(), monotonic=time.monotonic()))
        child.stdin.write((text+'\n').encode())
        child.stdin.flush()

    def finish(self, name, child, terminate=True):
        if terminate and child.poll() is None:
            child.terminate()
        end = time.monotonic()+5
        while child.poll() is None:
            assert time.monotonic() < end, f'{name} did not exit within 5s'
            self.pump(0.02)
        self.pump(0.05)
        self.actions.append(dict(event='exit', name=name, code=child.returncode, epoch=time.time()))
        assert child.returncode == 0, f'{name} exit={child.returncode}'

    def cleanup(self):
        for name, child in reversed(self.processes):
            if child.poll() is None:
                os.killpg(child.pid, signal.SIGTERM)
                end = time.monotonic()+2
                while child.poll() is None and time.monotonic() < end:
                    self.pump(0.02)
                if child.poll() is None:
                    os.killpg(child.pid, signal.SIGKILL)
                child.wait(timeout=3)
        self.pump(0.1)


def decode_trace(path):
    """Read only actual successful syscall bytes; omit all auth payloads."""
    buffers = {'TX': bytearray(), 'RX': bytearray()}
    frames = []
    for line in path.read_text().splitlines():
        match = re.match(r'([0-9.]+) (sendto|recvfrom)\(\d+, "((?:\\x[0-9a-f]{2})*)".*\) = (\d+)$', line)
        if not match:
            continue
        stamp, call, escaped, count = match.groups()
        count = int(count)
        if not count:
            continue
        data = bytes.fromhex(escaped.replace('\\x', ''))[:count]
        assert len(data) == count, 'trace truncation'
        direction = 'TX' if call == 'sendto' else 'RX'
        buf = buffers[direction]
        buf.extend(data)
        while len(buf) >= 8:
            assert buf[:5] == b'VCTL\x03', 'unexpected wire boundary'
            kind, size = buf[5], struct.unpack('!H', buf[6:8])[0]
            assert size <= 256
            if len(buf) < 8+size:
                break
            payload = bytes(buf[8:8+size])
            del buf[:8+size]
            item = dict(epoch=float(stamp), direction=direction, type=kind)
            if kind in (5, 7, 11, 12):
                item['sequence'] = struct.unpack('!I', payload[:4])[0]
                if kind == 5:
                    item['axes'] = list(struct.unpack('!hh', payload[4:]))
                elif kind in (7, 12):
                    item['reason' if kind == 7 else 'result'] = payload[4]
            elif kind == 8:
                seq, applied, throttle, steering = struct.unpack('!IIhh', payload)
                item.update(sequence=seq, applied=applied, axes=[throttle, steering])
            elif kind in (3, 4, 9, 10):
                item['values'] = list(payload)
            else:
                item['payload'] = 'OMITTED authentication material'
            frames.append(item)
    assert not any(buffers.values()), 'trace ended with partial frame'
    return frames


def validate_retirement(frames, actions):
    """E06 evidence gate, not a global ERROR whitelist or error/seq correlation."""
    def action(event, name):
        matches = [a for a in actions if a['event'] == event and a.get('name') == name]
        assert len(matches) == 1, f'missing/ambiguous {event} {name}'
        return matches[0]

    retired = action('retire_vehicle', 'vehicle-1')['epoch']
    exited = action('exit', 'vehicle-1')
    replacement = action('launch', 'vehicle-2')['epoch']
    assert exited['code'] == 0 and retired < exited['epoch'] < replacement
    inputs = [a for a in actions if a['event'] == 'input']
    desired = [a for a in inputs if a['text'].startswith('set ') and a['epoch'] < retired][-1]
    old_axes = list(map(int, desired['text'].split()[1:]))
    offline = [i for i, f in enumerate(frames) if f['direction'] == 'RX' and
               f['type'] == 4 and f.get('values') == [0, 2] and
               retired <= f['epoch'] <= replacement]
    assert len(offline) == 1, 'no unique Vehicle-retirement OFFLINE'
    off = offline[0]
    on = next(i for i in range(off+1, len(frames)) if frames[i]['direction'] == 'RX' and
              frames[i]['type'] == 4 and frames[i].get('values') == [1, 1])
    assert frames[on]['epoch'] >= replacement
    prior = [f for f in frames[:off] if f['direction'] == 'TX' and f['type'] in (5, 7, 11)]
    assert prior and prior[-1]['type'] == 5, 'Vehicle not retired during publication'
    controls = [f for f in prior if f['type'] == 5 and desired['epoch'] < f['epoch'] and f['axes'] == old_axes]
    confirmed = [f for f in frames[:off] if f['direction'] == 'RX' and f['type'] == 8 and
                 desired['epoch'] < f['epoch'] and f['axes'] == old_axes and
                 any(c['sequence'] == f['applied'] for c in controls)]
    assert len(controls) >= 2 and confirmed, 'no confirmed active publication episode'
    # Unconfirmed by telemetry is only a possible in-flight set, NOT a receipt
    # ledger. ERROR has no sequence; never assign it one or assert which failed.
    watermark = max(f['applied'] for f in confirmed)
    possible = [f for f in controls if f['sequence'] > watermark]
    errors = [(i, f) for i, f in enumerate(frames) if f['direction'] == 'RX' and f['type'] == 10]
    for i, error in errors:
        assert error.get('values') == [3, 5], 'unexpected Server ERROR code/type'
        assert off < i < on, 'Server ERROR outside Vehicle-retirement OFFLINE interval'
        assert possible, 'no pre-OFFLINE in-flight control evidence for ERROR'
    assert len(errors) <= len(possible), 'more ERRORs than possible in-flight controls'

    human = next(a for a in inputs if a['text'] == 'unstop' and a['epoch'] > frames[on]['epoch'])
    fresh = next(a for a in inputs if a['text'].startswith('set ') and a['epoch'] > human['epoch'])
    unstop = [i for i in range(off+1, len(frames)) if frames[i]['direction'] == 'TX' and
              frames[i]['type'] == 11 and frames[i]['epoch'] < fresh['epoch']]
    assert len(unstop) == 1, 'automatic/extra UNSTOP during replacement'
    arm = frames[unstop[0]]
    assert on < unstop[0] and human['epoch'] <= arm['epoch'] < fresh['epoch']
    assert arm['sequence'] > max(f['sequence'] for f in prior), 'Controller sequence reset'
    assert any(f['direction'] == 'RX' and f['type'] == 12 and f['sequence'] == arm['sequence'] and
               f['result'] == 0 and arm['epoch'] <= f['epoch'] < fresh['epoch'] for f in frames)
    assert not any(f['direction'] == 'TX' and f['type'] == 5 and f['epoch'] < fresh['epoch']
                   for f in frames[off+1:]), 'control after OFFLINE before fresh rearmed input'
    waiting = [f for f in frames[on+1:] if f['epoch'] < fresh['epoch'] and f['direction'] == 'RX']
    samples = [f for f in waiting if f['type'] == 8]
    assert samples and samples[0]['sequence'] == 1
    assert all(f['applied'] == 0 and f['axes'] == [0, 0] for f in samples), 'stale motion/correlation replay'
    statuses = [f for f in waiting if f['type'] == 9]
    assert statuses and all(f['values'][0] == 0 for f in statuses), 'replacement not SAFE'
    axes = list(map(int, fresh['text'].split()[1:]))
    fresh_controls = [f for f in frames[on+1:] if f['direction'] == 'TX' and f['type'] == 5]
    assert fresh_controls and all(f['epoch'] >= fresh['epoch'] and f['sequence'] > arm['sequence'] and
                                  f['axes'] == axes for f in fresh_controls), 'stale control after rearm'
    assert any(f['direction'] == 'RX' and f['type'] == 8 and f['axes'] == axes and
               any(c['sequence'] == f['applied'] and c['epoch'] <= f['epoch'] for c in fresh_controls)
               for f in frames[on+1:]), 'no fresh reconnect acceptance correlation'
    return dict(accepted_retirement_errors=len(errors), possible_in_flight_count=len(possible),
                offline_epoch=frames[off]['epoch'], online_epoch=frames[on]['epoch'],
                qualification='ERROR carries no command_seq; only lifecycle consistency is established')


def test_retirement_verifier():
    """Synthetic evidence only: no processes, sockets, credentials or timing sleeps."""
    from copy import deepcopy
    def f(epoch, direction, kind, **fields):
        return dict(epoch=epoch, direction=direction, type=kind, **fields)
    actions = [dict(event='input', text='set -25 15', epoch=1),
               dict(event='retire_vehicle', name='vehicle-1', epoch=2),
               dict(event='exit', name='vehicle-1', code=0, epoch=2.4),
               dict(event='launch', name='vehicle-2', epoch=2.5),
               dict(event='input', text='unstop', epoch=4),
               dict(event='input', text='set -20 15', epoch=5)]
    frames = [f(1.1, 'TX', 5, sequence=10, axes=[-25, 15]),
              f(1.2, 'RX', 8, sequence=10, applied=10, axes=[-25, 15]),
              f(2.05, 'TX', 5, sequence=11, axes=[-25, 15]),
              f(2.1, 'RX', 4, values=[0, 2]), f(3, 'RX', 4, values=[1, 1]),
              f(3.1, 'RX', 8, sequence=1, applied=0, axes=[0, 0]),
              f(3.2, 'RX', 9, values=[0, 2]),
              f(4.1, 'TX', 11, sequence=12), f(4.2, 'RX', 12, sequence=12, result=0),
              f(5.1, 'TX', 5, sequence=13, axes=[-20, 15]),
              f(5.2, 'RX', 8, sequence=2, applied=13, axes=[-20, 15])]
    validate_retirement(frames, actions)
    print('Verifier A PASS: no ERROR accepted')
    valid = deepcopy(frames); valid.insert(4, f(2.2, 'RX', 10, values=[3, 5]))
    assert validate_retirement(valid, actions)['accepted_retirement_errors'] == 1
    print('Verifier B PASS: one evidenced retirement ERROR accepted, no sequence invented')
    def reject(label, data, events=actions):
        try:
            validate_retirement(data, events)
        except (AssertionError, StopIteration, IndexError):
            print(f'Verifier {label} PASS: invalid evidence rejected')
        else:
            raise AssertionError(f'Verifier {label} accepted invalid evidence')
    wrong = deepcopy(valid); wrong[4]['values'] = [5, 5]; reject('C wrong code', wrong)
    wrong = deepcopy(valid); wrong[4]['values'] = [3, 11]; reject('D wrong type', wrong)
    wrong = deepcopy(frames); wrong.insert(1, f(1.15, 'RX', 10, values=[3, 5])); reject('E before transition', wrong)
    wrong = deepcopy(frames); wrong.append(f(6, 'RX', 10, values=[3, 5])); reject('E after transition', wrong)
    wrong = deepcopy(valid); wrong.insert(4, f(2.15, 'TX', 5, sequence=12, axes=[-25, 15])); reject('F after OFFLINE', wrong)
    wrong = deepcopy(valid); wrong[1]['applied'] = 11; reject('G no in-flight evidence', wrong)
    wrong = deepcopy(valid); wrong.insert(5, f(2.3, 'RX', 10, values=[3, 5])); reject('H excess errors', wrong)
    wrong = deepcopy(valid); wrong.insert(7, f(3.3, 'TX', 11, sequence=12)); reject('I automatic UNSTOP', wrong)
    wrong = deepcopy(valid); wrong[6]['axes'] = [-25, 15]; reject('J stale telemetry', wrong)
    wrong = deepcopy(valid); wrong[-1]['applied'] = 11; reject('K old acceptance correlation', wrong)
    reject('L missing retirement evidence', valid, [a for a in actions if a['event'] != 'retire_vehicle'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('evidence', type=Path, nargs='?')
    parser.add_argument('--test-verifier', action='store_true', help='Run deterministic lifecycle verifier cases only')
    args = parser.parse_args()
    if not __debug__:
        raise RuntimeError('Assertions must be enabled')
    if args.test_verifier:
        test_retirement_verifier()
        return 0
    if args.evidence is None:
        parser.error('external evidence output directory required')
    assert shutil.which('strace') and shutil.which('stdbuf'), 'preinstalled strace/stdbuf required'
    root = Path.cwd().resolve()
    binaries = {name: root/'build/bin'/name for name in
                ('vctl-controller', 'vctl-server', 'vctl-vehicle-agent')}
    assert all(path.is_file() for path in binaries.values())
    args.evidence.mkdir(parents=True, exist_ok=False)
    hashes = {name: hashlib.sha256(path.read_bytes()).hexdigest() for name, path in binaries.items()}
    run = Run()
    results = {f'E{i:02}': 'NOT RUN' for i in range(1, 7)}
    active = 'E01'
    passed = False
    keys = [secrets.token_bytes(32), secrets.token_bytes(32)]
    assert keys[0] != keys[1]
    frames = []
    retirement = {}
    try:
        with tempfile.TemporaryDirectory(prefix='i06b-private-') as private:
            os.chmod(private, 0o700)
            config = Path(private)/'pairs.tsv'
            fd = os.open(config, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            with os.fdopen(fd, 'w') as stream:
                stream.write(f'pair_01\tcontroller_01\t{keys[0].hex()}\tvehicle_01\t{keys[1].hex()}\n')
            trace = Path(private)/'controller.trace'
            server = run.launch('server', ['stdbuf', '-oL', str(binaries['vctl-server']),
                                '--listen', '127.0.0.1', '--port', '0', '--pairs-file', str(config)])
            line = run.wait('server', b'LISTENING ')
            port = re.search(rb'LISTENING 127\.0\.0\.1 (\d+)', line)[1].decode()
            controller = run.launch('controller', ['strace', '-ttt', '-xx', '-s', '4096',
                '-e', 'trace=sendto,recvfrom', '-o', str(trace), str(binaries['vctl-controller']),
                '--host', '127.0.0.1', '--port', port, '--id', 'controller_01'],
                dict(os.environ, VCTL_PSK_HEX=keys[0].hex()), terminal=True)
            run.wait('controller', 'XÁC THỰC THÀNH CÔNG'.encode())

            def launch_agent(name):
                return run.launch(name, [str(binaries['vctl-vehicle-agent']), '--host', '127.0.0.1',
                    '--port', port, '--id', 'vehicle_01', '--backend', 'simulated'],
                    dict(os.environ, VCTL_PSK_HEX=keys[1].hex()))

            agent = launch_agent('vehicle-1')
            run.wait('vehicle-1', b'Vehicle network: kind=3')
            run.wait('vehicle-1', b'Vehicle network: kind=4 connection=1 code=1')
            run.wait('controller', b'ONLINE!')
            run.wait('server', b'PAIR_ACTIVE pair_01')
            run.wait('controller', 'lệnh khớp=0'.encode())
            results[active] = 'INCONCLUSIVE'  # Final syscall assertions still required.

            def arm(name):
                c0, a0 = len(run.logs['controller']), len(run.logs[name])
                run.command(controller, 'unstop')
                run.wait('controller', b'ARMED!', c0)
                run.wait(name, b'armed=1 mode=0', a0)
                run.pump(0.2)

            def motion(name, text, axes):
                c0, a0 = len(run.logs['controller']), len(run.logs[name])
                run.command(controller, text)
                run.wait(name, f'armed=1 mode=1 reason=3 ready=1 faulted=0 known=1 safe_pending=0 throttle={axes[0]} steering={axes[1]}'.encode(), a0)
                run.wait('controller', f'ga thực tế={axes[0]}% | lái thực tế={axes[1]}'.encode(), c0)
                run.pump(0.15)  # Observe continued publication, not exact timing.

            def neutral(name, c0, a0):
                run.wait(name, b'armed=0 mode=0 reason=4', a0)
                run.wait(name, b'safe_pending=0 throttle=0 steering=0', a0)
                run.wait('controller', 'ga thực tế=0% | lái thực tế=0'.encode(), c0)

            active = 'E02'
            arm('vehicle-1')
            results[active] = 'INCONCLUSIVE'
            active = 'E03'
            motion('vehicle-1', 'set 40 10', (40, 10))
            run.pump(0.3)
            results[active] = 'INCONCLUSIVE'
            active = 'E04'
            c0, a0 = len(run.logs['controller']), len(run.logs['vehicle-1'])
            run.command(controller, 'stop')
            neutral('vehicle-1', c0, a0)
            run.pump(0.3)
            results[active] = 'INCONCLUSIVE'
            active = 'E05'
            arm('vehicle-1')
            motion('vehicle-1', 'set 40 10', (40, 10))
            c0, a0 = len(run.logs['controller']), len(run.logs['vehicle-1'])
            run.wait('controller', 'Tự động kích hoạt PHANH KHẨN CẤP'.encode(), c0, timeout=4)
            neutral('vehicle-1', c0, a0)
            run.pump(0.4)
            results[active] = 'INCONCLUSIVE'
            active = 'E06'
            arm('vehicle-1')
            motion('vehicle-1', 'set -25 15', (-25, 15))
            c0 = len(run.logs['controller'])
            run.actions.append(dict(event='retire_vehicle', name='vehicle-1', epoch=time.time(), monotonic=time.monotonic()))
            run.finish('vehicle-1', agent)
            run.wait('controller', b'OFFLINE!', c0)
            c0 = len(run.logs['controller'])
            run.command(controller, 'set 90 90')
            run.wait('controller', 'Xe đang bị khóa'.encode(), c0)  # OFFLINE is locally stopped/neutral.
            c0 = len(run.logs['controller'])
            replacement = launch_agent('vehicle-2')
            run.wait('controller', b'ONLINE!', c0)
            run.wait('vehicle-2', b'Vehicle network: kind=3')
            run.wait('vehicle-2', b'applied=0 armed=0 mode=0')
            run.wait('controller', 'lệnh khớp=0'.encode(), c0)
            locked_start = time.time()
            c0 = len(run.logs['controller'])
            run.command(controller, 'set 90 90')
            run.wait('controller', 'Xe đang bị khóa'.encode(), c0)
            run.pump(0.25)
            arm('vehicle-2')
            motion('vehicle-2', 'set -20 15', (-20, 15))
            c0, a0 = len(run.logs['controller']), len(run.logs['vehicle-2'])
            run.command(controller, 'stop')
            neutral('vehicle-2', c0, a0)
            run.command(controller, 'quit')
            run.finish('controller', controller, terminate=False)
            run.finish('vehicle-2', replacement)
            run.finish('server', server)
            frames = decode_trace(trace)
            tx = [f for f in frames if f['direction'] == 'TX' and f['type'] in (5, 7, 11)]
            rx = [f for f in frames if f['direction'] == 'RX']
            assert tx[0]['type'] == 11 and tx[0]['sequence'] == 1
            assert all(b['sequence'] > a['sequence'] for a, b in zip(tx, tx[1:]))
            assert sum(f['type'] == 7 and f['reason'] == 3 for f in tx) == 1
            assert sum(f['type'] == 11 for f in tx) == 4
            assert sum(f['type'] == 7 and f['reason'] == 1 for f in tx) == 2
            inputs = [a for a in run.actions if a['event'] == 'input']
            sets = [a for a in inputs if a['text'].startswith('set ') and a['text'] != 'set 90 90']
            unstop_inputs = [a for a in inputs if a['text'] == 'unstop']
            arms = [f for f in tx if f['type'] == 11]
            assert sum(f['direction'] == 'TX' and f['type'] == 2 for f in frames) == 1
            for unstop, fresh, human in zip(arms, sets, unstop_inputs):
                assert human['epoch'] <= unstop['epoch'] < fresh['epoch'], 'automatic UNSTOP'
                assert not any(f['type'] == 5 and unstop['epoch'] < f['epoch'] < fresh['epoch'] for f in tx)
                assert any(f['type'] == 12 and f['sequence'] == unstop['sequence'] and f['result'] == 0
                           and unstop['epoch'] <= f['epoch'] < fresh['epoch'] for f in rx)
            for stop in (f for f in tx if f['type'] == 7):
                next_set = next((a['epoch'] for a in sets if a['epoch'] > stop['epoch']), float('inf'))
                assert not any(f['type'] == 5 and stop['epoch'] < f['epoch'] < next_set for f in tx)
                assert any(f['type'] == 8 and f['axes'] == [0, 0] and stop['epoch'] < f['epoch'] < next_set for f in rx)
            assert not any(f['type'] == 5 and locked_start <= f['epoch'] < sets[-1]['epoch'] for f in tx)
            assert arms[-1]['sequence'] > max(f['sequence'] for f in tx if f['epoch'] < locked_start)
            replaced = next(a['epoch'] for a in run.actions if a['event'] == 'launch' and a['name'] == 'vehicle-2')
            first_new_sample = next(f for f in rx if f['type'] == 8 and f['epoch'] >= replaced)
            assert first_new_sample['sequence'] == 1 and first_new_sample['applied'] == 0 and first_new_sample['axes'] == [0, 0]
            for axes in ([40, 10], [-25, 15], [-20, 15]):
                controls = [f['sequence'] for f in tx if f['type'] == 5 and f['axes'] == axes]
                assert len(controls) >= 2, f'no continued routed publication: {axes}'
                assert any(f['type'] == 8 and f['applied'] in controls and f['axes'] == axes for f in rx)
            retirement = validate_retirement(frames, run.actions)
            results = dict.fromkeys(results, 'PASS')
            passed = True
    except BaseException as error:
        results[active] = 'FAIL'
        print(f'{active}: {type(error).__name__}: {error}', flush=True)
    finally:
        run.cleanup()
        # Exact keys (hex/raw) must never enter exported diagnostics.
        for name, data in run.logs.items():
            assert all(k.hex().encode() not in data and k.hex().upper().encode() not in data and k not in data for k in keys)
            (args.evidence/(name+'.txt')).write_bytes(data)
        # Private file paths contain no secret; do not copy private file contents.
        (args.evidence/'actions.json').write_text(json.dumps(run.actions, indent=2)+'\n')
        (args.evidence/'wire-observations.json').write_text(json.dumps(frames, indent=2)+'\n')
        summary = dict(results=results, binaries=hashes, source_root=str(root), retirement_validation=retirement,
                       observation='strace of exact unmodified production Controller; no VCTL mock/proxy; not realtime or hardware proof')
        (args.evidence/'summary.json').write_text(json.dumps(summary, indent=2)+'\n')
        for case, result in results.items():
            print(f'{case}: {result}', flush=True)
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
