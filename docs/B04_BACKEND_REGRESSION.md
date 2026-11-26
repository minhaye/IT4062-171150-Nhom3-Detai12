# B04 backend compatibility regression

Candidate shared test/build/CI integration; joint review is still required.
This document describes tests, not a new backend or architecture contract.

## Run

```sh
mkdir -p /tmp/opencode
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' \
  check-toolchain api-check all
make CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g' test
# Focused execution:
make test-backend-compatibility
```

GNU Make, a C++17 compiler, Python 3, Linux sockets and OpenSSL development
headers/libcrypto are required. Tests use loopback ephemeral ports; no device,
display, external physics checkout or private deployment credentials are needed.
Some existing deterministic fixtures use `/tmp/opencode`; create it before tests.

## Scope and maintenance

`tests/test_backend_compatibility.cpp` reuses the maintained production-runtime
fixture from `tests/test_simulated_backend.cpp` and the existing linker-only
syscall/steady-clock seams. Include-and-rename follows the existing B02 test
pattern. Both original test binaries still execute independently, preserving
their assertions. Changes to included fixtures must rebuild both binaries.

The test-only wrapper forwards logical work to the actual production
`SimulatedBackend`. Optional scheduling gates delay its service, retain a genuine
Accepted event, or advance the fake clock to model callback duration. Defaults
do not impair existing tests. No physics, replacement Safety, network state
machine, threads, real sleeps or CPU thresholds are introduced.

Eight new groups cover:

- Single delayed acceptance, nearest-deadline polling and aligned successor.
- **Expected negative:** a second eligible control before acceptance faults.
- STOP/EOF cancellation while activation is pending; no replay in backoff.
- Delayed SAFE followed by UNSTOP: correlated rejection, neutral recovery,
  consumed sequence and a new deliberate UNSTOP; no automatic rearm.
- Held genuine acceptance at telemetry sampling: fault/neutralization and
  session retirement without fabricated telemetry.
- **Expected negative:** an overlong callback cannot be preempted; checks fail
  closed only after return. This is not a performance or responsiveness proof.
- Pending shutdown: confirmed success at 40 ms, no early completion, failure
  exactly at the 1000 ms budget, and one backend shutdown.
- A genuine activation due exactly at the 250 ms watchdog loses to fencing,
  after remaining pending at 249 ms; a late deadline cannot rescue control.

Existing application/runtime/Safety/backend tests remain authoritative for
prompt coalesced acceptance, exact token/epoch/axes, retired events, readiness
loss/recovery, unknown truth, 249/250/251 ms freshness, bounded queues/service
and resource ownership. New tests supplement rather than duplicate that matrix.

Passing negative tests proves rejection, not asynchronous operational support.
The maintained suite exercises actual Agent/Safety/logical-backend code against
a deterministic fake Server boundary. Existing real-TCP suites separately label
mock endpoints. None establishes actual Dev2 physics, integrated spatial
multi-vehicle behavior, observer safety, cross-machine or hardware readiness.

## CI

The stable job builds with warnings as errors and executes `make test`, including
B02, Controller, Agent, Safety, backend and B04 tests. Test prerequisites not in
`all` are also built with the same strict flags during `make test`. The separate
manual observational backpressure job remains non-mandatory. No soak, CPU
measurement, external prototype or hardware requirement becomes a stable gate.
Hosted Actions results must be reported separately from local execution.

Alternative A and fast-adapter adoption still await Dev2/joint agreement.
Controller EOF repair and physics/world/visualizer implementation remain Dev2
work; generic asynchronous R1/R2/R3 remediation needs separate authorization.
