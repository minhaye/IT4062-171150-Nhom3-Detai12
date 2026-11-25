# B02 Server conformance regression

The B02-FIX candidate preserves the existing wire/public interfaces and timer
constants. Its internal expiry decisions are shared between the deadline sweep
and dispatch: authentication is checked before response handling and again before
identity acquisition; TX expiry is checked before each bounded send attempt.
Challenge/receipt timer origins remain full local transmission, not selection
or first-byte progress.

Telemetry application ranges precede sequence validation. Offline Controller
commands retain role/value precedence and use the surviving Controller-session
watermark before availability rejection. Offline rejection neither consumes
sequence nor queues work. An authorized stale STOP remains safety-effective
when active and does not lower the watermark; offline it is not retained for
later replay. Existing context-specific invalid-STOP error codes are unchanged.

## Maintained tests

```sh
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -g' test-b02
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O2 -g' test
```

- `tests/test_b02_boundaries.cpp`: original B02 additive reproducer, byte-for-byte
  preserved; 16 checks, historically seven failures at base
  `a2b72b045a737506c09fcd02c3d6dc5b239429ad`.
- `tests/test_b02_conformance.cpp`: actual production `run()` TX crossing at
  999/1000/1001 ms using real socketpair bytes, deterministic clock/accept/I/O
  seams from unchanged F04; zero send calls after expired dispatch; additional
  watermark/non-routing, STOP, timer-origin, delivery/cleanup checks.
- `tests/test_b02_validation_tcp.py`: actual production Server over localhost
  TCP with authenticated test-only Controller/Vehicle clients. It retains B02's
  live validation expectations and extends offline/reconnect/first-sequence,
  invalid-message, non-replay and endpoint coverage. It is not production Agent
  or physical-backend evidence.

`test-b02` is included in `make test`. GNU/Linux linker wrappers are test-only.
None of the injected short sends/EAGAIN is an observed kernel-pressure case.
Pressure and I-08C residual decisions belong to the separate evidence report;
this document does not claim I-08C or complete-project closure.
