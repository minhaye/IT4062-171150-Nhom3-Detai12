#!/usr/bin/env python3
"""Production executable configuration negatives and real simulated startup."""
import os
import secrets
import select
import socket
import subprocess
import sys


def main(binary):
    secret = secrets.token_hex(32)
    env = os.environ.copy()
    env['VCTL_PSK_HEX'] = secret
    valid = ['--id', 'vehicle_01', '--backend', 'simulated']
    cases = [([], 2), (['--id', 'vehicle_01'], 2)]
    for flag, value in [('--host', ''), ('--port', '0'), ('--port', '65536'),
                        ('--port', '-1'), ('--port', '1x'), ('--id', 'bad id'),
                        ('--backend', 'esp32'), ('--backend', 'fake'),
                        ('--connect-timeout-ms', '0'), ('--auth-timeout-ms', '-1'),
                        ('--reconnect-ms', '-1'), ('--reconnect-ms', '2147483648'),
                        ('--psk', 'not-a-credential'), ('--unknown', '1')]:
        cases.append((valid + [flag, value], 2))
    cases += [(valid + ['--host'], 2)]
    # --bridge-* belong to the physical backend only and must be literal IPv4 / a real port; never ignored.
    physical = ['--id', 'vehicle_01', '--backend', 'physical']
    cases += [(valid + ['--bridge-port', '9500'], 2), (valid + ['--bridge-host', '127.0.0.1'], 2),
              (physical + ['--bridge-host', 'localhost'], 2), (physical + ['--bridge-host', ''], 2),
              (physical + ['--bridge-port', '0'], 2), (physical + ['--bridge-port', '65536'], 2),
              (physical + ['--bridge-port', '1x'], 2), (physical + ['--bridge-host'], 2)]
    for args, expected in cases:
        result = subprocess.run([binary, *args], env=env, capture_output=True, timeout=5)
        assert result.returncode == expected, (args[:4], result.returncode)
        output = (result.stdout + result.stderr).decode()
        assert secret not in output and secret.upper() not in output
        assert 'invalid vehicle configuration' in output.lower()
    result = subprocess.run([binary, *valid, '--host', 'invalid host that must not resolve'],
                            env=env, capture_output=True, timeout=5)
    # Preserve AgentRuntime::start's existing preparation-failure exit2 policy.
    assert result.returncode == 2 and b'failure=resolution' in result.stderr
    # Without a bridge, the physical Agent waits outside the VCTL session.
    # An operator shutdown during this wait exits within the bounded shutdown, with hardware state unknown.
    with socket.socket() as listener, socket.socket() as unused:
        unused.bind(('127.0.0.1', 0))          # reserved then left closed: nothing listens on the bridge port
        bridge_port = unused.getsockname()[1]
        unused.close()
        listener.bind(('127.0.0.1', 0)); listener.listen()
        command = [binary, *physical, '--bridge-port', str(bridge_port), '--port',
                   str(listener.getsockname()[1]), '--reconnect-ms', '0']
        child = subprocess.Popen(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            assert not select.select([listener], [], [], 0.4)[0], 'Agent connected without startup STOP'
            assert child.poll() is None
            child.terminate()
            out, err = child.communicate(timeout=5)
            assert child.returncode == 1, child.returncode
            assert b'ready=0 faulted=0 known=0 safe_pending=1' in err, err
            assert secret.encode() not in out + err and secret.upper().encode() not in out + err
        finally:
            if child.poll() is None:
                child.kill(); child.communicate()
    # No ambient port9000 dependency: a local listener observes actual startup.
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0)); listener.listen()
        command = [binary, *valid, '--port', str(listener.getsockname()[1]), '--reconnect-ms', '0']
        child = subprocess.Popen(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            assert select.select([listener], [], [], 5)[0], 'production simulated backend did not connect'
            peer, _ = listener.accept()
            with peer:
                child.terminate()
                out, err = child.communicate(timeout=5)
            assert child.returncode == 0
            assert b'known=1 safe_pending=0 throttle=0 steering=0 fence=1' in err
            assert secret.encode() not in out + err and secret.upper().encode() not in out + err
        finally:
            if child.poll() is None:
                child.kill(); child.communicate()
    # A full, deliberately unread BLOCKING inherited stderr must not delay
    # production startup/safety shutdown. Diagnostics use their own nonblocking
    # description and may drop lines; they are not required network events.
    read_fd, write_fd = os.pipe()
    try:
        os.set_blocking(write_fd, False)
        while True:
            try:
                os.write(write_fd, b'x' * 4096)
            except BlockingIOError:
                break
        os.set_blocking(write_fd, True)
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0)); listener.listen()
            command = [binary, *valid, '--port', str(listener.getsockname()[1]), '--reconnect-ms', '0']
            child = subprocess.Popen(command, env=env, stdout=subprocess.PIPE, stderr=write_fd)
            try:
                assert select.select([listener], [], [], 5)[0], 'full diagnostic pipe blocked startup'
                peer, _ = listener.accept()
                with peer:
                    child.terminate(); child.communicate(timeout=5)
                assert child.returncode == 0 and os.get_blocking(write_fd)
            finally:
                if child.poll() is None:
                    child.kill(); child.communicate()
    finally:
        os.close(write_fd); os.close(read_fd)
    read_fd, write_fd = os.pipe()
    os.close(read_fd)  # EPIPE/SIGPIPE on the diagnostic sink must not kill Agent
    try:
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0)); listener.listen()
            child = subprocess.Popen([binary, *valid, '--port', str(listener.getsockname()[1]),
                                      '--reconnect-ms', '0'], env=env,
                                     stdout=subprocess.PIPE, stderr=write_fd)
            try:
                assert select.select([listener], [], [], 5)[0], 'closed diagnostic pipe killed Agent'
                peer, _ = listener.accept()
                with peer:
                    child.terminate(); child.communicate(timeout=5)
                assert child.returncode == 0
            finally:
                if child.poll() is None:
                    child.kill(); child.communicate()
    finally:
        os.close(write_fd)
    for value in [None, '', 'g' * 64, 'a' * 63, 'a' * 65]:
        if value is None:
            env.pop('VCTL_PSK_HEX', None)
        else:
            env['VCTL_PSK_HEX'] = value
        result = subprocess.run([binary, *valid], env=env, capture_output=True, timeout=5)
        assert result.returncode == 2
    print('PASS I-03C/I-03D production CLI: defaults/required flags/ranges/credentials; simulated neutral startup/TCP, full/closed diagnostics safe, config/preparation exit2; no secrets echoed')


if __name__ == '__main__':
    main(sys.argv[1])
