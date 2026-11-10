#!/usr/bin/env python3
"""Production executable must validate privately and refuse absent real backend."""
import os
import secrets
import subprocess
import sys


def main(binary):
    secret = secrets.token_hex(32)
    env = os.environ.copy()
    env['VCTL_PSK_HEX'] = secret
    valid = ['--id', 'vehicle_01', '--backend', 'simulated']
    cases = [(valid, 1), ([], 2), (['--id', 'vehicle_01'], 2)]
    for flag, value in [('--host', ''), ('--port', '0'), ('--port', '65536'),
                        ('--port', '-1'), ('--port', '1x'), ('--id', 'bad id'),
                        ('--backend', 'esp32'), ('--backend', 'fake'),
                        ('--connect-timeout-ms', '0'), ('--auth-timeout-ms', '-1'),
                        ('--reconnect-ms', '-1'), ('--reconnect-ms', '2147483648'),
                        ('--psk', 'not-a-credential'), ('--unknown', '1')]:
        cases.append((valid + [flag, value], 2))
    cases += [(valid + ['--host'], 2), (valid + ['--reconnect-ms', '0'], 1),
              (valid + ['--host', 'invalid host that must not resolve'], 1)]
    for args, expected in cases:
        result = subprocess.run([binary, *args], env=env, capture_output=True, timeout=5)
        assert result.returncode == expected, (args[:4], result.returncode)
        output = (result.stdout + result.stderr).decode()
        assert secret not in output and secret.upper() not in output
        assert 'no supported production backend' in output.lower() if expected == 1 else 'invalid vehicle configuration' in output.lower()
    for value in [None, '', 'g' * 64, 'a' * 63, 'a' * 65]:
        if value is None:
            env.pop('VCTL_PSK_HEX', None)
        else:
            env['VCTL_PSK_HEX'] = value
        result = subprocess.run([binary, *valid], env=env, capture_output=True, timeout=5)
        assert result.returncode == 2
    print('PASS I-03C production CLI: defaults/required flags/ranges/credentials; unavailable backend exit1, config exit2; no secrets echoed')


if __name__ == '__main__':
    main(sys.argv[1])
