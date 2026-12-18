# Runbook: multi-pair simulation demo and physical-vehicle demo

Two independent demonstrations share the same Server, Agent core and VCTL protocol and differ only at the
vehicle end:

| | Demo 1 — many pairs (simulation) | Demo 2 — one real car (BLE) |
|---|---|---|
| Proves | Server handles many concurrent authenticated pairs, independent control/telemetry, safe lifecycle | The same control path drives a physical device |
| Vehicle end | `--backend spatial` (2D physics, **not** a vehicle) | `--backend physical` → TCP bridge on Windows → BLE V1 → ESP32 |
| Controller | web dashboard (WASD) or CLI | terminal UI (`--tui`) |
| Status | Existing, unchanged (see [INTEGRATION-02 demo](INTEGRATION02_DEMO.md)) | Mock end-to-end passed. Hardware UAT confirmed calibration, advertising and Windows discovery. Full real BLE control and STOP require retest. |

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

### 0. Prepare and calibrate the 4WD car (Dev1)

Lift all four wheels. Keep the motor-power cutoff within reach. Confirm polarity, common ground,
motor supply rating, loaded voltage/current, and USB power separation on the actual board. Both
DRV8833 EEP pins are tied to 3.3 V. Check the driver input pulldowns and all eight GPIO levels during
power-up, reset, bootloader, and USB connection with motor power isolated first. The firmware drives
both inputs LOW for coast. With EEP fixed high there is no software-controlled hardware cutoff.
A PWM error latches a fault and tries to detach PWM and drive all eight pins LOW individually. Cut
motor power on a PWM fault, unexpected motion, or uncertain output. A confirmed STOP reports
accepted zero PWM commands at the device, and the wheels can still coast.

| Motor | Side | Driver | ESP32-S3 inputs |
|---|---|---|---|
| M1 | Left | DRV8833 #1 A | GPIO4/GPIO5 |
| M2 | Right | DRV8833 #1 B | GPIO6/GPIO7 |
| M3 | Left | DRV8833 #2 A | GPIO8/GPIO9 |
| M4 | Right | DRV8833 #2 B | GPIO10/GPIO11 |

Arduino IDE 2.x setup:

1. Add `https://espressif.github.io/arduino-esp32/package_esp32_index.json` under **Additional boards manager URLs**.
   Install **esp32 by Espressif Systems 3.3.7** in Boards Manager and **NimBLE-Arduino 2.3.9**
   in Library Manager for `ESP32_BLE_Car`. `MotorCalibration` only needs the ESP32 core.
2. Open each sketch directly from a clone or extracted repository ZIP. Each sketch folder includes
   its motor headers under `src/` and can also be moved or shared on its own. Keep the folder name
   and all its contents together. No `It4062Drive` installation is required. Select
   **ESP32S3 Dev Module**, **Flash Size 16 MB**, **PSRAM OPI**, and **USB CDC On Boot Enabled**
   when using the native USB connector. Choose the board's serial port. Keep motor power disconnected
   during upload and reset.
3. Open and upload `firmware/MotorCalibration/MotorCalibration.ino`. Open Serial Monitor at
   **115200 baud** with **Newline** or **Both NL & CR**. With all wheels lifted and the cutoff in
   reach, apply motor power. Send `1`, `2`, `3`, `4` individually. Each line pulses one motor at
   duty 64/255 for at most 500 ms. `0` stops all outputs. Try the negative selection if the
   corresponding positive pulse points backward. Wait between pulses and record the sign that
   moves each wheel forward relative to the chassis.
4. Disconnect motor power. Set `DIR_M1` through `DIR_M4` near the top of
   `firmware/ESP32_BLE_Car/ESP32_BLE_Car.ino` to those signs (each must be +1 or -1).
   The demo chassis measured `+1, +1, -1, -1` in M1–M4 order. The production sketch uses those signs.
   Upload the production sketch. Close Serial Monitor before handing the port to another app.
   The production sketch advertises `IT4062-CAR` after safe GPIO/PWM initialization.

ESP32-S3 has eight LEDC channels. Arduino core 3.x uses `ledcAttach(pin, 1000, 8)` and
`ledcWrite(pin, duty)`. Each of the eight inputs gets its own channel. The native tests can run
on the VM without Arduino installed. To compile both sketches with Arduino CLI 1.3.1:

```bash
make test-firmware-native
index=https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core update-index --additional-urls "$index"
arduino-cli core install esp32:esp32@3.3.7 --additional-urls "$index"
arduino-cli lib install NimBLE-Arduino@2.3.9
board='esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc'
arduino-cli compile --fqbn "$board" firmware/ESP32_BLE_Car
arduino-cli compile --fqbn "$board" firmware/MotorCalibration
```

For motor-control changes, edit the canonical headers in `firmware/libraries/It4062Drive/src/`.
Run `python3 firmware/sync_drive_headers.py` from the repository root and commit the regenerated
sketch headers with the source change. `make test-firmware-native` and CI check that both sketches
use the generated headers for the current revision.

### 1. Generate the shared VM credentials once

From the repository root, run this in any VM terminal. The directory persists across shells.
Use the same Linux user in all three VM terminals.

```bash
(
  set -eu
  umask 077
  demo_dir="$HOME/.local/state/vctl-physical-demo"
  mkdir -p -- "$(dirname -- "$demo_dir")"
  mkdir -m 700 -- "$demo_dir"
  openssl rand -hex 32 > "$demo_dir/ctl_01"
  openssl rand -hex 32 > "$demo_dir/veh_01"
  printf 'pair_01\tctl_01\t%s\tveh_01\t%s\n' "$(<"$demo_dir/ctl_01")" "$(<"$demo_dir/veh_01")" > "$demo_dir/pairs.tsv"
)
```

Keep the files private. If the directory already exists, the setup command exits before overwriting
it. Use the matching existing credentials or perform the cleanup below to generate a fresh pair.

### 2. Route VM TCP to Windows and check mock first

In Windows PowerShell, from the repository root, use `Get-NetIPAddress -AddressFamily IPv4` to
identify the VM-facing private IPv4 interface. Select the corresponding IP and interface alias.
The VM connects to that Windows IP. `127.0.0.1` inside the VM addresses the VM itself. The bridge accepts
loopback and RFC 1918 private IPv4 bind addresses. Configure the specific interface and a single VM
address under the Windows Private firewall profile. Run firewall commands as an administrator.

```powershell
$BridgeIp = Read-Host 'Windows IPv4 on the VM-facing adapter'
$BridgeAdapter = Read-Host 'VM-facing Windows interface alias'
$VmIp = Read-Host 'Linux VM IPv4'
New-NetFirewallRule -Name 'IT4062PhysicalDemo-Tcp9500' -DisplayName 'IT4062 bridge (VM only)' `
  -Direction Inbound -Protocol TCP -LocalPort 9500 -LocalAddress $BridgeIp -InterfaceAlias $BridgeAdapter `
  -RemoteAddress $VmIp -Profile Private -Action Allow
```

In the Windows shell used for the bridge:

```powershell
$BridgeIp = Read-Host 'Windows IPv4 on the VM-facing adapter'
py -3 -m venv .venv
$Py = '.\.venv\Scripts\python.exe'
& $Py -m pip install 'bleak>=1.0,<4'
& $Py bridge\vctl_ble_bridge.py --mock --listen-host $BridgeIp --listen-port 9500 --log-level DEBUG
```

Installation of Bleak is needed for real mode. Run the three VM commands in section 3 with the mock
bridge first, then verify `R`, arrows, and `Space` in the TUI. The Windows bridge prints
`*** MOCK MODE: no Bluetooth, no vehicle will move ***`. A quick VM route-only check can also use
`nc -vz "$bridge_host" 9500` with the mock bridge before the Agent starts. The real bridge serves one
client, so reserve it for the Agent.

#### Standalone BENCH firmware and Windows PWM log

Stop the bridge and other BLE clients. Lift all wheels and keep the motor-power cutoff in
reach. Build and upload the BLE sketch with `IT4062_BENCH=1`. It advertises as
`IT4062-BENCH` and exposes only the BENCH GATT service. The default build advertises as
`IT4062-CAR` and exposes only the production service.

```powershell
$Board = 'esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc'
$EspPort = 'COM5' # Replace with the ESP32 port
arduino-cli compile --upload --port $EspPort --fqbn $Board `
  --build-property 'compiler.cpp.extra_flags=-DIT4062_BENCH=1' firmware/ESP32_BLE_Car
& $Py bridge\ble_bench.py
foreach ($Motor in 1..4) {
    & $Py bridge\ble_bench.py --motor $Motor --duty 30 --duration-ms 500 --log-file .\ble-bench.log
    if ($LASTEXITCODE -ne 0) { break }
}
& $Py bridge\ble_bench.py --motor 4 --duty -30 --duration-ms 500 --log-file .\ble-bench.log
& $Py bridge\ble_bench.py --side both --duty 30 --duration-ms 1000 --log-file .\ble-bench.log
```

With Arduino IDE 2.x, temporarily put `#define IT4062_BENCH 1` at the top of the BLE
sketch before uploading. For a production upload, omit the CLI define or remove the IDE define.

Select one of `--motor 1|2|3|4` or `--side left|right|both`. Either sign of
`--duty` accepts magnitudes 1–255. Positive and negative use the calibrated direction of
each motor. Start at low duty, confirm direction and that the unselected wheels stay still,
then repeat at higher duty including 255. Use 500–1000 ms per pulse. Ctrl+C ends a run.
A fresh connection and ARM are required for each pulse. The firmware enforces the
deadline and the Gate lease even if the host stops sending.

The Windows log records the request, peak LEDC duty and cumulative nonzero PWM time for
M1–M4, BLE RTT per exchange, stop reason and confirmation. Each unselected motor should
report peak and time both zero. The Serial Monitor at 115200 records ARM, DRIVE, target
PWM, STOP/fault/watchdog and a firmware summary. Serial events can be dropped when USB stalls.
Use the Serial summary if the link drops before the Windows tool receives the final STOP report. Cut motor power if STOP is unconfirmed.
LEDC readback measures peripheral duty. Check wheel motion, driver inputs and supply voltage
under load separately.

Reflash the default production firmware, then start the one Windows bridge process. The board should be advertising with no other BLE client
connected. The bridge first subscribes and confirms STOP.

```powershell
& $Py bridge\vctl_ble_bridge.py --listen-host $BridgeIp --listen-port 9500 --log-level DEBUG
```

### 3. Start the three VM terminals in order

Run each block from the repository root. Build first using the Linux instructions above.

```bash
# Terminal 1
demo_dir="$HOME/.local/state/vctl-physical-demo"
build/bin/vctl-server --listen 127.0.0.1 --port 9000 --pairs-file "$demo_dir/pairs.tsv"
```

```bash
# Terminal 2
demo_dir="$HOME/.local/state/vctl-physical-demo"
read -r -p 'Windows VM-facing IPv4: ' bridge_host
VCTL_PSK_HEX="$(<"$demo_dir/veh_01")" build/bin/vctl-vehicle-agent \
  --host 127.0.0.1 --port 9000 --id veh_01 --backend physical \
  --bridge-host "$bridge_host" --bridge-port 9500
```

The current hardware UAT used VM IP `192.168.250.2`, Windows IP `192.168.250.1`, bridge port
`9500` and Server port `9001`. For that setup use `--port 9001` on all three VM commands. The VM
Server can still listen on loopback when both clients run inside that VM.

Wait for `ready=1 faulted=0 known=1 safe_pending=0`. On first physical startup the Agent allows up to
35 s for the bridge and its own STOP fence. The TCP connect attempt still has a 3 s limit. The
bridge has one 30 s budget for scan, connect/GATT discovery, ACK subscription and its startup STOP.
Once the bridge is ready the Agent sends its own STOP with the normal 600 ms exchange limit.
Only after the matching STOP ACK does the Agent connect to the Server. A Controller started early
sees the Vehicle offline. Look for the failing phase in the bridge and Agent logs. After fixing it,
restart the Agent and wait for the new STOP confirmation before deliberately rearming.

```bash
# Terminal 3
demo_dir="$HOME/.local/state/vctl-physical-demo"
VCTL_PSK_HEX="$(<"$demo_dir/ctl_01")" build/bin/vctl-controller \
  --host 127.0.0.1 --port 9000 --id ctl_01 --tui
```

### 4. Drive and stop from the Controller only

| Key | Effect |
|---|---|
| `R` | Deliberate UNSTOP. Wait for `ARMED locally`, then give a new direction. This displays VCTL permission. Check the bridge log for BLE ARM. |
| ↑ ↓ ← → | Forward, reverse, left, right. Fresh events renew the default 300 ms input pulse. Terminal key repeat can have gaps. Releasing gives neutral on expiry, then idle STOP after 2 s without operator activity. |
| `+` `-` | Power 30–100 in steps of 5, with neutral request and fresh neutral accepted feedback. Start at 30 on the lifted bench after checking the motor calibration. Default is 70. |
| `Space` / `X` | STOP. |
| `Q` | Send STOP, then quit and restore the terminal. |

Requested and accepted axes are normalized setpoints. The TUI shows the age of accepted telemetry and
marks it stale after 500 ms. Missing telemetry means accepted state is unknown. The bridge logs
acknowledged device exchanges and measured BLE exchange RTT. Use that log to verify BLE STOP
(`armed=0`) before repeating `R`, then give a new arrow press. The vehicle status describes Agent
safety state. Use the cutoff if the device state is uncertain.

The Agent fences input immediately on STOP. Only the physical backend opts in to dropping due telemetry
while awaiting a healthy, owned SAFE confirmation, capped at the earlier of the Agent's 1500 ms or
backend deadline. The network command freshness limit remains 250 ms. At high latency a single input
can expire before serial ARM and DRIVE finish. Fresh eligible input events can keep a deliberate control
episode active. If ARM alone ages the unsent setpoint to the freshness limit, the physical adapter faults
and fences it. Recovery requires confirming neutral and deliberately rearming.

#### Trace a short pulse

1. Set `VCTL_DRIVE_TRACE=1` on the Agent and Controller commands. Keep the Controller stdout on
   its terminal and add `2> >(cat >tui-drive.log)` in Bash to capture the nonblocking trace. Compare TUI arrow/lease events and
   published CONTROL_STATE sequences against the matching Agent sequence, VCTL freshness,
   mixed signed duties and request ID. The bridge `DEBUG` log gives this ID, duty and BLE RTT.
2. For production firmware diagnostics, build the BLE sketch with
   `--build-property "compiler.cpp.extra_flags=-DIT4062_PWM_TRACE=1"` with Arduino CLI, or
   temporarily add `#define IT4062_PWM_TRACE 1` at the top of the sketch in Arduino IDE.
   Serial Monitor at 115200 shows the command sequence, mailbox age at target changes and
   LEDC readback when PWM reaches the requested level. STOP, watchdog and faults are
   event-driven. Use the dedicated BENCH build above for per-run PWM measurements.
3. At Power 100%, fresh straight-ahead input mixes to `255,255`. A single arrow's 300 ms lease
   includes time spent waiting for BLE ARM, so the motors may only see part of the ramp. The ramp
   rises by 24 duty counts per 10 ms step and observes a 100 ms neutral dwell where required.
   Compare repeated fresh TUI input with the bounded pulse recorded earlier in the BENCH build. If the bench reaches full
   duty on both sides and TUI does not, check the lease, VCTL freshness and BLE RTT logs. If each
   side works on its own but both sides stall with the expected PWM, measure loaded voltage at
   both DRV8833 supplies and check current limiting and ESP32 resets. The hardware observations
   so far do not establish a cause for the stall.

### 5. Hardware acceptance (P13, Dev1)

Record real Windows/VM/BLE observations in the [integration report](PHYSICAL_INTEGRATION_REPORT.md)
only after the owner performs them:

1. Verify power and reset checks, calibrate M1–M4 with lifted wheels, and flash the BENCH build.
2. Record STOP/PING, each motor in both directions, the three inactive channels, and left/right/both.
   Record Ctrl+C and BLE link-loss stops. Verify natural timeout and watchdog on the firmware log.
   Flash the production build, verify Windows mock routing and the TUI, then start the production chain.
3. Start at low power with wheels lifted. Check each direction against the calibrated wheel signs and
   record supplies, current/load, and any unexpected motion. Repeat each STOP key and deliberate rearm.
4. Record BLE RTT distribution from the bridge log over two minutes. Record neutral, STOP/coast and
   shutdown behavior separately from ACK times.
5. With the cutoff ready, test Controller, Agent, Server, bridge, BLE and power loss. Record each recovery
   and verify disarmed startup, no replay, and a fresh `R` plus direction before any resumed drive.

### 6. Recovery and cleanup

On Agent fault, stop using the Controller and cut motor power if output is uncertain. Check bridge and
Agent logs. Restore the bridge/car link, restart the Agent if it exited, and wait for its confirmed ready
line before restarting the Controller. A firmware watchdog or lost ACK can require a new BLE session.
A PWM fault requires power cutoff and fixing the cause before resetting the board. Treat normal STOP
retiring the Agent as a failed acceptance check.

Shut down in order: `Q` in Controller, wait for STOP/confirmation in bridge logs, Ctrl+C Agent, Ctrl+C
bridge, then Ctrl+C Server. Remove only the generated credentials and the named demo firewall rule:

```bash
demo_dir="$HOME/.local/state/vctl-physical-demo"
rm -f -- "$demo_dir/ctl_01" "$demo_dir/veh_01" "$demo_dir/pairs.tsv"
rmdir -- "$demo_dir"
```

```powershell
Remove-NetFirewallRule -Name 'IT4062PhysicalDemo-Tcp9500'
```

Use `reset` if a killed Controller leaves its terminal in raw mode. For fallback, use the Windows mock
bridge or `make test-physical-e2e` and `make test-controller-tui`. The existing `--backend simulated`
and `--backend spatial` commands are in [INTEGRATION-02](INTEGRATION02_DEMO.md).
