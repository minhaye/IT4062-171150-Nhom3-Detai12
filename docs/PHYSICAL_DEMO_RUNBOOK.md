# Runbook: multi-pair simulation demo and physical-vehicle demo

Two independent demonstrations share the same Server, Agent core and VCTL protocol and differ only at the
vehicle end:

| | Demo 1 — many pairs (simulation) | Demo 2 — one real car (BLE) |
|---|---|---|
| Proves | Server handles many concurrent authenticated pairs, independent control/telemetry, safe lifecycle | The same control path drives a physical device |
| Vehicle end | `--backend spatial` (2D physics, **not** a vehicle) | `--backend physical` → TCP bridge on Windows → BLE V1 → ESP32 |
| Controller | web dashboard (WASD) or CLI | terminal UI (`--tui`) |
| Status | Existing, unchanged (see [INTEGRATION-02 demo](INTEGRATION02_DEMO.md)) | Software qualified against a **mock** bridge only; real BLE/car **NOT TESTED** (see [report](PHYSICAL_INTEGRATION_REPORT.md)) |

VCTL/TCP and the bridge link are **not encrypted and the bridge has no authentication**. Use a private,
isolated network, bench conditions and per-endpoint random credentials. Never commit credentials.

## Build (Linux)

```bash
flags='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g'
make CXXFLAGS="$flags" check-toolchain api-check all
make CXXFLAGS="$flags" test          # includes bridge, physical backend, TUI and end-to-end mock tests
```

Requirements: GNU Make, GCC (C++17), Python 3.11+, OpenSSL headers and `libcrypto`, `iproute2`. The Windows
bridge needs only Python 3 and `bleak` (real BLE mode); `--mock` needs nothing.

## Demo 1 — multiple simulated vehicles

Unchanged; commands, what to observe and shutdown are in [INTEGRATION02_DEMO.md](INTEGRATION02_DEMO.md).
Quick start (1, 3 or 16 pairs on one machine):

```bash
umask 077
export VCTL_FLEET_DIR="$(mktemp -d)" VCTL_MAP_PORT=8301
bash scripts/dev/vctl-fleet.sh start 3        # or 1 / 16
bash scripts/dev/vctl-fleet.sh status         # open the private URL in "$VCTL_FLEET_DIR/dashboard_url.txt"
# observe: every pair independent; STOP ALL; each Agent SAFE and standing still; map is read-only
bash scripts/dev/vctl-fleet.sh stop           # removes the generated PSKs/token
```

What the audience should see: N authenticated Controller/Agent pairs, each moving only after its own deliberate
UNSTOP, independent telemetry per pair, STOP returning that vehicle to SAFE, and loss of one peer not affecting
the others. Distinguish production processes (Server, Controller, Agent) from the **simulated** vehicle.
Server-only mock evidence: `make demo-mocks`. Heavier workload: `make qualify-spatial-sixteen`.

## Demo 2 — one Controller, one physical car

```
Linux VM:  Controller --tui  --VCTL/TCP-->  Server  --VCTL/TCP-->  Agent --backend physical
                                                                      |  private TCP (bridge/README.md)
Windows:                                         bridge/vctl_ble_bridge.py  --BLE V1-->  ESP32 car
```

Four processes plus the firmware. The Controller and the Agent are the only VCTL peers; the bridge never
authenticates and never sees VCTL.

### Safety preconditions (Dev1)

Wheels lifted or the car on a stand, driver power on a switch within reach, a clear bench, and a human at the
power cutoff. The firmware is a frozen bench baseline: its lease (300 ms) and heartbeat (600 ms) are fallbacks,
not a certified stop-time bound, and loaded watchdog/STOP behaviour has not been qualified. ACK latency is
not motor response time.

### 0. Credentials (VM, once per demo)

```bash
umask 077
PRIV="$(mktemp -d)"; export PRIV
openssl rand -hex 32 > "$PRIV/ctl_01"; openssl rand -hex 32 > "$PRIV/veh_01"
printf 'pair_01\tctl_01\t%s\tveh_01\t%s\n' "$(<"$PRIV/ctl_01")" "$(<"$PRIV/veh_01")" > "$PRIV/pairs.tsv"
```

### 1. Find a route from the VM to the Windows host (do not assume `localhost` crosses a VM)

Pick the Windows address on the VM-facing interface (host-only, NAT or bridged adapter): `<WINDOWS_HOST_IP>`.
The bridge refuses wildcard addresses; bind exactly that IP. Allow only the VM, only on a private network
(Windows PowerShell, administrator):

```powershell
New-NetFirewallRule -DisplayName "VCTL bridge (VM only)" -Direction Inbound -Protocol TCP -LocalPort 9500 `
  -RemoteAddress <VM_IP> -Profile Private -Action Allow
```

Do not turn off Windows application-control features to make BLE work. If Python's WinRT BLE module is
blocked by policy, use an approved package or ask the administrator.

### 2. Bridge on Windows — mock first

```powershell
py -3 -m venv .venv ; .\.venv\Scripts\Activate.ps1
pip install "bleak>=1.0,<4"                      # real mode only
python bridge\vctl_ble_bridge.py --mock --listen-host <WINDOWS_HOST_IP> --listen-port 9500
# banner must say: *** MOCK MODE: no Bluetooth, no vehicle will move ***
```

Reachability check from the VM: the bridge accepts **one** client and starts a BLE session for it, so do not
probe a real-mode bridge with `nc`. Probe the **mock** bridge, then stop it:

```bash
nc -vz <WINDOWS_HOST_IP> 9500        # then Ctrl+C the mock bridge and wait for "client closed the connection"
```

Real mode (car powered, advertising as `IT4062-CAR`, no other BLE client connected, e.g. a phone):

```powershell
python bridge\vctl_ble_bridge.py --listen-host <WINDOWS_HOST_IP> --listen-port 9500 --log-level DEBUG
```

### 3. Start order on the VM (the order is mandatory)

```bash
# Terminal 1 — Server
build/bin/vctl-server --listen 127.0.0.1 --port 9000 --pairs-file "$PRIV/pairs.tsv"
# Terminal 2 — Agent (run it in a terminal: it prints its state lines only to a TTY/pipe)
VCTL_PSK_HEX="$(<"$PRIV/veh_01")" build/bin/vctl-vehicle-agent --host 127.0.0.1 --port 9000 --id veh_01 \
  --backend physical --bridge-host <WINDOWS_HOST_IP> --bridge-port 9500
```

Wait until the Agent prints `ready=1 faulted=0 known=1 safe_pending=0` (in real mode the bridge scans and
connects first: seconds). **Only then** start the Controller:

```bash
# Terminal 3 — Controller terminal UI (needs a real terminal; not usable over a plain pipe)
VCTL_PSK_HEX="$(<"$PRIV/ctl_01")" build/bin/vctl-controller --host 127.0.0.1 --port 9000 --id ctl_01 --tui
```

If the Controller goes ONLINE before the backend has confirmed its first SAFE fence, the unchanged Agent
core fails closed (process exit 1). Restart the Agent and wait for `ready=1` again.

### 4. Drive (all human input is in the Controller terminal)

| Key | Effect |
|---|---|
| `R` | Deliberate UNSTOP. Wait for `ARMED locally`. This is network permission, **not** a BLE ARM and not measured hardware state |
| ↑ ↓ ← → | Forward / reverse / left / right at power `p`. A **fresh key event** renews a ~300 ms lease; terminals report no key release, so releasing returns to neutral and, 2 s later, STOP. OS key-repeat delay can make motion pulse |
| `+` `-` | Power 30–100 % in steps of 5, **only while stationary** (default 70) |
| `Space` or `X` | STOP |
| `Q` | STOP, then exit and restore the terminal |

Rules: after `R` OK a **new** direction is required; opposite arrows give neutral until released; a lone ESC,
partial or modified escape sequences and unknown keys never move the car; nothing re-arms after a reconnect.

Mapping (isolated in `PhysicalBackend::mix`): `L = clamp(t+s)`, `R = clamp(t−s)`, duty `= |v|·255/100` rounded
to nearest with ties toward zero. At 70 %: forward (178,178), reverse (−178,−178), left (−178,178), right
(178,−178). The screen shows **requested** (your intent) apart from **accepted axes** (genuine telemetry); neither
is measured speed. `Telemetry: none` means unknown, never zero.

### 5. What the lecturer should observe

`Peer: ONLINE` → `R` → `ARMED` → arrow → `Vehicle status: CONTROLLED [FRESH_CONTROL]`, accepted axes equal to the
request, and the bridge DEBUG log showing one ARM then DRIVE exchanges with `armed=1`. Release → neutral →
STOP by idle. `Space` → SAFE, bridge shows STOP with `armed=0`. A new `R` plus a new arrow resumes; nothing resumes
by itself. Killing the bridge (Ctrl+C) or powering the car off makes the Agent fail closed and the car stop.

### 6. Known limitation you will hit with the unchanged Agent core

STOP (and a Controller going ONLINE) issues a SAFE fence whose confirmation over BLE takes about one device
round trip (89–104 ms measured on Windows, outliers 158 ms). The HW01 Agent samples telemetry every 100 ms
and treats an unresolved SAFE at a sample as inconsistent, which **ends the Agent process (exit 1)**. With a
mock ACK of 20/40 ms this happened in 2/10 and 3–4/10 STOPs (two runs); at 90/160 ms in 10/10. The opt-in fix is
PROPOSAL_SAFE_CONFIRMATION_GRACE.md (`docs/PROPOSAL_SAFE_CONFIRMATION_GRACE.md` on branch `proposal/hw01-safe-confirmation-grace`; not part of this branch) (0/10 in the same measurement). It
is **not** applied here and needs both owners' approval. Once it is merged, enable it in `src/vehicle/main.cpp`
right after the configuration is parsed:

```cpp
if (config.backend == "physical") config.safe_grace = std::chrono::milliseconds(1500);
```

Until then restart the Agent after it exits, and wait for `ready=1` before restarting the Controller.

### 7. Cleanup

`Q` in the Controller, Ctrl+C the Agent, Ctrl+C the bridge (it sends a best-effort STOP), stop the Server, then
`rm -rf "$PRIV"`; remove the firewall rule with
`Remove-NetFirewallRule -DisplayName "VCTL bridge (VM only)"`. If a terminal is left in raw mode after a crash
or `kill -9` of the Controller, run `reset`.

### 8. Fallback without hardware

* Mock bridge (above) or `make test-physical-e2e` / `make test-controller-tui`: the whole path with no Bluetooth.
* Logical Agent, no bridge: `--backend simulated` (and the TUI works with it).
* Visual pose: `--backend spatial` with `VCTL_VISUALIZER_PORT=8101` as in [INTEGRATION02_DEMO.md](INTEGRATION02_DEMO.md).

### 9. Hardware acceptance checklist (P13 — not run; record results here)

Run in order, stop at the first surprise, and note the time and bridge DEBUG lines for each.

1. Mock bridge reachable from the VM; Agent reaches `ready=1`; `R`, arrows, `Space` work (no car).
2. Real bridge: banner says REAL; startup STOP acknowledged; Agent `ready=1`; `Telemetry` appears after `R` + arrow.
3. Wheels lifted: each arrow, then check which wheels turn and in which direction; note unequal torque or loose
   connections (suspected on the current build, not proven).
4. Record DRIVE `rtt=` from the bridge log over 2 minutes of driving (min/median/max); compare with the 250 ms
   freshness and 100 ms telemetry periods. The first ARM+DRIVE after `R` takes about two exchanges.
5. Release all keys: observe stopping (coast), neutral timing, then idle STOP at 2 s.
6. `Space`/`X`/`Q` while driving. Record whether the Agent exited (section 6).
7. Ctrl+C the bridge while driving; power the car off while driving; `kill -9` the Agent while driving; close the
   Controller while driving. Record time to stop for each (firmware lease 300 ms is the last fallback).
8. After each recovery confirm nothing moves until a new `R` and a new arrow.

## Troubleshooting

| Symptom | Likely cause / action |
|---|---|
| Agent exited with code 1 after STOP or at Controller ONLINE | Section 6 (SAFE confirmation slower than one telemetry period) or Controller started before `ready=1`; restart Agent, wait for `ready=1` |
| Bridge logs `rejecting second client` | One client at a time; a probe or an old Agent still holds the session. Wait for `client closed the connection` |
| Agent never reaches `ready=1` | Bridge not reachable (route/firewall/IP), bridge still scanning BLE, or wrong `--bridge-host/--bridge-port` |
| Bridge `BLE session start failed` | Car off/not advertising, another BLE client connected, or Windows BLE blocked by policy; Dev1's notify-`Unreachable` history applies |
| `--tui` exits immediately | Needs a TTY on stdin and stdout; not combinable with `--drive-port` |
| Terminal garbled after a crash | `reset` (the process cannot undo `SIGKILL`) |
| Motion pulses while holding a key | OS key-repeat delay exceeds the lease; adjust `--input-lease-ms` (100–1000) or the OS repeat settings |
