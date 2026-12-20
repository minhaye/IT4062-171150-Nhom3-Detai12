# Production Server TCP Benchmark Report (`vctl-server`)

**Scope:** Reproducible localhost TCP benchmark of the production `build/bin/vctl-server` binary using VCTL v0.4 mock Controller/Vehicle peers (`tests/benchmark_server_tcp.py` and `tests/test_routing_sustained_tcp.py`). This measures **Server TCP forwarding and round-trip observation with mock peers**, which is distinct from end-to-end keyboard-to-vehicle latency and physical hardware actuation.

## 1. Environment & Provenance

- **Base revision:** `656578c` (working branch `integration/final-submission-01`, no Server source changes)
- **Machine:** `Linux-6.8.0-149-generic-x86_64-with-glibc2.39`, 2 vCPU, 2.1 GiB RAM
- **Compiler & flags:** `g++ (Ubuntu 13.3.0-6ubuntu2~24.04.2) 13.3.0`, `-std=c++17 -Wall -Wextra -Wpedantic -O2 -g`
- **Topology:** `N` Python VCTL mock Controller sockets + `N` Python VCTL mock Vehicle sockets <-> 1 `build/bin/vctl-server` process on `127.0.0.1` (`TCP_NODELAY=1`).
- **Workload:** `2.0 s` warm-up + `10.0 s` measurement at `20 Hz` per pair (`50 ms` cadence), `3` repetitions per `N ∈ {1, 3, 8, 16}` (`2, 6, 16, 32` simultaneous TCP endpoints).

## 2. Exact Commands & Exit Codes

```bash
make -B -j2 CXXFLAGS='-std=c++17 -Wall -Wextra -Wpedantic -O2 -g' server
# Exit: 0

python3 tests/benchmark_server_tcp.py build/bin/vctl-server docs/benchmark_evidence
# Exit: 0

python3 tests/test_routing_sustained_tcp.py build/bin/vctl-server /tmp/vctl-bench-sustained --mode native --edge 5 --stall 10
# Exit: 0

python3 tests/test_routing_sustained_tcp.py build/bin/vctl-server /tmp/vctl-bench-memcheck --mode memcheck --edge 3 --stall 6
# Exit: 0
```

## 3. Multi-Pair Latency, Throughput & Resource Summary

All values below are aggregated across 3 repetitions per configuration (`docs/benchmark_evidence/benchmark_summary.csv`). Note that **offered load** (20 Hz/pair) is reported separately from **achieved validated throughput** and is not claimed as the maximum saturation capacity of `vctl-server`.

| Pairs (`N`) | TCP Clients | Offered (msg/s) | Achieved Control (msg/s) | Achieved Telemetry (msg/s) | Ctrl Fwd Median / P95 / Max (ms) | Telemetry RTT Min / Median / Mean / P95 / P99 / Max (ms) | Server CPU (%) | Max VmRSS (KiB) | FDs (init -> conn -> post) | `ss` Estab (conn -> post) | Invalid |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 2 | 19.96 | 19.96 | 19.96 | 0.153 / 0.236 / 0.862 | 0.142 / 0.284 / 0.298 / 0.390 / 0.569 / 1.134 | 0.23% | 7660 | 4 -> 6 -> 4 | 2 -> 0 | 0 |
| 3 | 6 | 59.86 | 59.86 | 59.86 | 0.112 / 0.247 / 1.316 | 0.063 / 0.242 / 0.265 / 0.394 / 0.642 / 1.483 | 0.73% | 7708 | 4 -> 10 -> 4 | 6 -> 0 | 0 |
| 8 | 16 | 159.58 | 159.58 | 159.58 | 0.104 / 0.255 / 1.716 | 0.064 / 0.225 / 0.245 / 0.400 / 0.573 / 3.064 | 2.06% | 7724 | 4 -> 20 -> 4 | 16 -> 0 | 0 |
| 16 | 32 | 319.29 | 319.29 | 319.29 | 0.101 / 0.175 / 1.146 | 0.075 / 0.222 / 0.228 / 0.325 / 0.436 / 1.588 | 4.29% | 7752 | 4 -> 36 -> 4 | 32 -> 0 | 0 |

## 4. Slow-Client Isolation & Valgrind Memcheck

From `docs/benchmark_evidence/slow_client_and_valgrind.txt`:

- **Slow-client isolation (`--mode native --edge 5 --stall 10`):**
  - Healthy pairs (`1..8`) control median/p95/max: `0.197 / 0.305 / 1.373 ms` (before), `0.148 / 0.286 / 0.703 ms` (during slow-client pressure on pairs `9..15`), `0.204 / 0.307 / 0.402 ms` (after).
  - Healthy pairs telemetry RTT median/p95/max: `0.335 / 0.455 / 1.682 ms` (before), `0.291 / 0.513 / 0.920 ms` (during), `0.341 / 0.482 / 0.799 ms` (after).
  - Server FD count: `4` (startup) -> `36` (32 connected clients) -> `4` (post-load idle) -> `36` (churn 3) -> `4` (post-churn idle). `VmHWM` / `VmRSS`: `7748 KiB`.
- **Valgrind memcheck (`--mode memcheck --edge 3 --stall 6`):**
  - `ERROR SUMMARY: 0 errors from 0 contexts (suppressed: 0 from 0)`
  - `FILE DESCRIPTORS: 3 open (3 std) at exit.`
  - `launcher_exit=0 proc_gone=True`

## 5. Retained Evidence & Limitations

- Raw/aggregated files: [`benchmark_summary.csv`](benchmark_evidence/benchmark_summary.csv), [`benchmark_runs.tsv`](benchmark_evidence/benchmark_runs.tsv), [`benchmark_raw_sample.tsv`](benchmark_evidence/benchmark_raw_sample.tsv), [`environment.txt`](benchmark_evidence/environment.txt), [`slow_client_and_valgrind.txt`](benchmark_evidence/slow_client_and_valgrind.txt).
- **Limitations:** Loopback TCP mock peers do not include browser HTTP/SSE overhead, OS X11/keyboard latency, or physical ESP32-S3 serial/BLE RTT.
