# Runbook: multi-pair simulation demo and physical-vehicle demo

Two independent demonstrations share the same Server, Agent core and VCTL protocol and differ only at the
vehicle end:

| | Demo 1 — many pairs (simulation) | Demo 2 — one real car (BLE production) |
|---|---|---|
| Proves | Server handles many concurrent authenticated pairs, independent control/telemetry, safe lifecycle | The same control path drives a physical device |
| Vehicle end | `--backend spatial` (2D physics, **not** a vehicle) | `--backend physical` → TCP bridge on Windows → BLE (`IT4062-CAR`) → ESP32-S3 |
| Controller | web dashboard (WASD) or CLI | terminal UI (`--tui`, `W/A/S/D` + Arrows) |
| Status | Existing, unchanged (see [INTEGRATION-02 demo](INTEGRATION02_DEMO.md)) | Mock/PTY software path verified; physical vehicle acceptance pending owner test. (USB remains historical/maintenance.) |

VCTL/TCP and the bridge link are **not encrypted and the bridge has no authentication**. Use a private,
isolated network, bench conditions and per-endpoint random credentials. Never commit credentials.

## 1. Setup and connection

### Update the source

Start in the repository root. PR #34 remains **Draft / Hold Merge**. For an existing Windows
checkout, fetch the published branch. Only fast-forward a clean working tree; the local F5/F7/F8
candidate can include reviewed changes outside the published commit.

```powershell
git fetch origin
if ($LASTEXITCODE -ne 0) { throw 'Git fetch failed' }
if ((git branch --show-current) -ne 'feature/final-demo-01') { throw 'Open the FINAL-DEMO-01 checkout' }
git status --short
if (-not (git status --porcelain)) {
    git pull --ff-only origin feature/final-demo-01
    if ($LASTEXITCODE -ne 0) { throw 'Branch could not be fast-forwarded' }
}
```

For a Linux VM with an existing clean checkout, update the same published source:

```bash
git fetch origin
git switch feature/final-demo-01
git pull --ff-only origin feature/final-demo-01
git status --short
```

To run the exact local Windows candidate with uncommitted changes, transfer the working
source separately. From PowerShell in the Windows repository, with the VM's SSH service
available:

```powershell
$VmSsh = Read-Host 'VM SSH destination (user@VM-IP)'
$Archive = Join-Path $env:TEMP 'it4062-final-demo-source.tar'
git -c core.quotePath=false ls-files --cached --others --exclude-standard |
    Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
    tar.exe -cf $Archive -T -
if ($LASTEXITCODE -ne 0) { throw 'Source archive failed' }
scp $Archive "${VmSsh}:it4062-final-demo-source.tar"
if ($LASTEXITCODE -ne 0) { throw 'Source transfer failed' }
```

In the VM use a fresh directory for the archive to preserve any existing checkout:

```bash
candidate_dir="$(mktemp -d "$HOME/it4062-final-demo.XXXXXX")"
tar -xf "$HOME/it4062-final-demo-source.tar" -C "$candidate_dir"
cd "$candidate_dir"
printf 'Use this source directory in each VM terminal: %s\n' "$candidate_dir"
```

### Install dependencies and build

Linux VM (Ubuntu/Debian), from the selected source directory:

```bash
sudo apt-get update
sudo apt-get install -y build-essential python3 libssl-dev openssl iproute2
flags='-std=c++17 -Wall -Wextra -Wpedantic -Werror -O0 -g'
make CXXFLAGS="$flags" check-toolchain api-check all
make CXXFLAGS="$flags" test          # includes bridge, physical backend, TUI and end-to-end mock tests
make CXXFLAGS="$flags" test-firmware-native
```

Windows PowerShell, with Python 3.11+ and Arduino CLI on `PATH`:

```powershell
py -3 -m venv .venv
$Py = '.\.venv\Scripts\python.exe'
& $Py -m pip install 'pyserial>=3.5,<4'
arduino-cli core update-index --additional-urls 'https://espressif.github.io/arduino-esp32/package_esp32_index.json'
arduino-cli core install 'esp32:esp32@4.0.0' --additional-urls 'https://espressif.github.io/arduino-esp32/package_esp32_index.json'
```

### Prepare and calibrate the 4WD car (Dev1)

Lift all four wheels. Keep the motor-power cutoff within reach. Confirm polarity, common ground,
motor supply rating, loaded voltage/current, and USB power separation on the actual board. Both
DRV8833 EEP pins are tied to 3.3 V. Check the driver input pulldowns and all eight GPIO levels during
power-up, reset, bootloader, and USB connection with motor power isolated first. The firmware drives
both inputs LOW for coast. With EEP fixed high there is no software-controlled hardware cutoff.
A PWM error latches a fault and tries to detach PWM and drive all eight pins LOW individually. Cut
motor power on a PWM fault, unexpected motion, or uncertain output. A confirmed STOP reports
accepted zero PWM commands at the device, and the wheels can still coast.

| Motor | Side | Driver | Final Physical (`IT4062_PINMAP=2`, default) | Legacy (`IT4062_PINMAP=0`) | Alt (`IT4062_PINMAP=1`) |
|---|---|---|---|---|---|
| M1 | Left (front-left) | DRV8833 #1 OUT1/OUT2 | GPIO4 (`IN1`) / GPIO5 (`IN2`) | GPIO4 / GPIO5 | GPIO4 / GPIO5 |
| M2 | Right (front-right) | DRV8833 #1 OUT3/OUT4 | GPIO6 (`IN3`) / GPIO7 (`IN4`) | GPIO6 / GPIO7 | GPIO13 / GPIO14 |
| M3 | Left (rear-left) | DRV8833 #2 OUT1/OUT2 | GPIO12 (`IN1`) / GPIO11 (`IN2`) | GPIO8 / GPIO9 | GPIO1 / GPIO2 |
| M4 | Right (rear-right) | DRV8833 #2 OUT3/OUT4 | GPIO10 (`IN3`) / GPIO9 (`IN4`) | GPIO10 / GPIO11 | GPIO48 / GPIO47 |

`IT4062_PINMAP=2` is the default for `ESP32_BLE_Car` and `MotorCalibration`. Initial direction signs (`DIR_M1..DIR_M4 = +1`) and pin definitions are centralized in `firmware/libraries/It4062Drive/src/motor_outputs.h`. If you change signs or pinmaps there, regenerate bundled sketch headers with `python3 firmware/sync_drive_headers.py`. If one DRV8833 driver is damaged or absent, isolate it electrically before powering the vehicle; the firmware continues driving all four logical channels in mode `Z` without fabricating feedback.

Arduino IDE 2.x setup:

1. Add `https://espressif.github.io/arduino-esp32/package_esp32_index.json` under **Additional boards manager URLs**.
   Use the ESP32 Arduino core for `ESP32_BLE_Car` and `MotorCalibration`. USB was compiled with
   ESP32 core 4.0.0; the BLE and BENCH fallbacks also use NimBLE-Arduino (compiled with 2.6.0).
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
    Compile the USB sketch below. Owner only: upload it with motor power disconnected,
    then close Serial Monitor before handing the native USB port to the tester or bridge.

ESP32-S3 has eight LEDC channels. The sketch uses `ledcAttach(pin, 1000, 8)` and
`ledcWrite(pin, duty)`. Each of the eight inputs gets its own channel. The native tests can run
on the VM without Arduino installed (`make test-firmware-native`).

### Select and validate the Windows COM port

Use the native USB Serial/JTAG connector and a data-capable cable. Compare the list before
and after connecting the ESP32-S3. Close Serial Monitor. Run this in the PowerShell session
you use for uploading, motor testing, and the production bridge:

```powershell
& $Py -m serial.tools.list_ports -v
if ($LASTEXITCODE -ne 0) { throw 'Serial port enumeration failed' }
$EspPort = (Read-Host 'ESP32-S3 native USB port (COM name or number)').Trim().ToUpperInvariant()
if ($EspPort -match '^[1-9][0-9]*$') { $EspPort = "COM$EspPort" }
if ($EspPort -notmatch '^COM[1-9][0-9]*$' -or
    $EspPort -notin [System.IO.Ports.SerialPort]::GetPortNames()) {
    throw "Serial port '$EspPort' is not present"
}
```

### Compile and upload (BLE production firmware)

Use these PowerShell commands to flash the BLE production firmware (`IT4062-CAR`, `IT4062_PINMAP=2`, `IT4062_USB=0`, `IT4062_BENCH=0`):

```powershell
$Board = 'esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,USBMode=hwcdc,CDCOnBoot=cdc,DebugLevel=none'
$BleFlags = 'compiler.cpp.extra_flags=-DIT4062_USB=0 -DIT4062_BENCH=0 -DIT4062_PINMAP=2'
arduino-cli compile --fqbn $Board --build-property $BleFlags firmware/ESP32_BLE_Car
# Owner only: isolate motor power before uploading
arduino-cli compile --upload --port $EspPort --fqbn $Board --build-property $BleFlags firmware/ESP32_BLE_Car
```

After flashing, disconnect the USB cable safely and power the vehicle from its independent regulated supply.
The separate calibration sketch compiles with `arduino-cli compile --fqbn $Board firmware/MotorCalibration`.
Historical USB mode uses `-DIT4062_USB=1 -DIT4062_BENCH=0`; BLE BENCH calibration uses `-DIT4062_USB=0 -DIT4062_BENCH=1` (500–10000 ms, default 1000 ms).

For motor-control changes, edit the canonical headers in `firmware/libraries/It4062Drive/src/`.
Run `python3 firmware/sync_drive_headers.py` from the repository root and commit the regenerated
sketch headers with the source change. `make test-firmware-native` and CI check that both sketches
use the generated headers for the current revision.

## 2. USB motor testing

Stop the Agent and production bridge, and close Serial Monitor. Lift all four wheels and
keep the motor power cutoff within reach. USB testing and the bridge use exclusive serial
opens; switch between them by exiting the current owner. Each new session starts with a
confirmed disarmed STOP.

In PowerShell with `$Py` and `$EspPort` from setup:

```powershell
$Duty = Read-Host 'Signed PWM duty (-255..-1 or 1..255; start low)'
& $Py bridge\usb_bench.py --usb-port $EspPort --interactive --duty $Duty
```

The default limit is 1000 ms. For extended testing, first verify that the wheels rotate freely
and establish the electrical limits of the motors, drivers and power supply. Then select a finite
limit in milliseconds (at most 10000) and deliberately enable extended mode:

```powershell
$MaxMs = Read-Host 'Maximum pulse duration in milliseconds (1..10000)'
& $Py bridge\usb_bench.py --usb-port $EspPort --interactive --duty $Duty --extended --max-duration-ms $MaxMs
```

Enter `m` followed by any nonempty combination of distinct motor numbers `1` through `4`,
then a space and the duration in **milliseconds**. Examples: `m1 1000`, `m2 2000`, `m12 5000`,
`m14 10000`, `m1234 10000`. Values over the configured limit are rejected. Negative duty uses the
reverse of each motor's calibrated direction. Unselected outputs stay zero. Duty is a PWM request;
ramp and direction dwell can reduce the time at the selected duty.

Enter `stop` during a pulse to cut it short or `q` to stop and quit. Ctrl+C cancels and attempts
the same STOP confirmation. Wait for `STOP confirmed` before another pulse. If a motor stalls,
abort and **cut motor power immediately**. There is no automatic stall detection. Cut motor power
also if STOP is unconfirmed. A confirmed STOP means all eight PWM inputs read zero; wheels can coast.
The firmware independently expires each pulse and keeps the DRIVE lease and watchdog active.

If the ESP32 is directly attached to a Linux bench host instead of Windows, select its persistent
serial device and use the same tester. Use an account with permission to open the device.

```bash
sudo apt-get install -y python3-serial
ls -l /dev/serial/by-id/
read -r -p 'ESP32 device path from /dev/serial/by-id/: ' esp_port
read -r -p 'Signed PWM duty: ' duty
if [[ -c "$esp_port" && -r "$esp_port" && -w "$esp_port" ]]; then
    python3 bridge/usb_bench.py --usb-port "$esp_port" --interactive --duty "$duty"
else
    printf 'ESP32 serial port is missing or inaccessible: %s\n' "$esp_port" >&2
fi
```

## 3. One-command physical BLE TUI demonstration

```
Windows:  .\scripts\dev\vctl-physical.ps1  (starts Bridge in background + SSH TTY to VM)
            -> bridge/vctl_ble_bridge.py  --BLE (IT4062-CAR)-->  ESP32-S3 car
Linux VM: scripts/dev/vctl-physical.sh
            -> vctl-server (127.0.0.1:9001) + vctl-vehicle-agent --backend physical + vctl-controller --tui
```

Normal operation (from PowerShell in the Windows repository root):

```powershell
.\scripts\dev\vctl-physical.ps1
```

First-time setup prompts for the Windows VM-facing private IPv4 (for example `192.168.250.1`), saves non-secret settings to `%LOCALAPPDATA%\IT4062\vctl-physical-config.json` (see `scripts/dev/vctl-physical.config.example.json`), and prints an optional narrowly scoped Administrator `New-NetFirewallRule` command. Useful flags: `-Configure`, `-Diagnose` (preflight + BLE scan without starting), and `-Mock` (clearly labeled mock mode without Bluetooth).

Logs:
- Windows Bridge logs: `%LOCALAPPDATA%\IT4062\logs\<timestamp>\bridge.{stdout,stderr}.log`
- VM supervisor logs: `~/.local/state/vctl-physical-demo/logs/<timestamp>/{server,agent,controller.stderr}.log`

### Legacy manual BLE BENCH and VM commands (reference)

### Generate the shared VM credentials once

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

### Route VM TCP to Windows and check mock first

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
& $Py bridge\vctl_ble_bridge.py --mock --listen-host $BridgeIp --listen-port 9500 --log-level DEBUG
```

Run the three VM commands below with the mock
bridge first, then verify `R`, arrows, and `Space` in the TUI. The Windows bridge prints
`*** MOCK MODE: no Bluetooth, no vehicle will move ***`. A quick VM route-only check can also use
`nc -vz "$bridge_host" 9500` with the mock bridge before the Agent starts. The real bridge serves one
client, so reserve it for the Agent.

#### Start the USB production bridge

Stop the mock bridge and Agent. Exit the USB tester and close Serial Monitor before starting the
real bridge. In the same Windows PowerShell session, with `$Py`, `$BridgeIp` and `$EspPort` set:

```powershell
$MotorMode = (Read-Host 'Motor mode (X, Y or Z)').Trim().ToUpperInvariant()
if ($MotorMode -notin 'X','Y','Z') { throw 'Select X, Y or Z' }
& $Py bridge\vctl_ble_bridge.py --usb-port $EspPort --motor-mode $MotorMode --listen-host $BridgeIp --listen-port 9500 --log-level DEBUG
```

Use `X` for M1/M2, `Y` for M3/M4 and `Z` for all four. To change modes, stop with `Q`,
confirm STOP, stop the Agent and bridge, then restart with the new mode. The bridge opens COM
when the Agent connects, negotiates a fresh session, selects the mode at neutral and confirms
startup STOP before telling the Agent it is ready. If the COM port is missing, busy or appears
under a new name after reset, correct the port and start a fresh Agent/bridge session.

#### Legacy BLE BENCH fallback and PWM log

Stop the bridge and other BLE clients. Lift all wheels and keep the motor-power cutoff in
reach. Build and upload the BLE sketch with `IT4062_BENCH=1`. It advertises as
`IT4062-BENCH` and exposes only the BENCH GATT service. The default build advertises as
`IT4062-CAR` and exposes only the production service.

```powershell
$Board = 'esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc'
& $Py -m pip install 'bleak>=1.0,<4'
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

For BLE fallback, load the BLE production firmware (`-DIT4062_BENCH=0`, USB disabled).
The board should advertise `IT4062-CAR` with no other BLE client connected. The bridge first
subscribes and confirms STOP.

```powershell
& $Py bridge\vctl_ble_bridge.py --listen-host $BridgeIp --listen-port 9500 --log-level DEBUG
```

### Start the three VM terminals in order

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
bridge has one 30 s budget for COM open, USB session/mode setup and startup STOP (or BLE discovery,
connection and subscription followed by STOP on the fallback path).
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

### Multiple simulated vehicles (separate demo)

See [INTEGRATION02_DEMO.md](INTEGRATION02_DEMO.md). Start 1, 3 or 16 pairs on a single Linux machine:

```bash
umask 077
export VCTL_FLEET_DIR="$(mktemp -d)" VCTL_MAP_PORT=8301
bash scripts/dev/vctl-fleet.sh start 3        # or 1 / 16
bash scripts/dev/vctl-fleet.sh status         # open the private URL in "$VCTL_FLEET_DIR/dashboard_url.txt"
# observe: every pair independent; STOP ALL; each Agent SAFE and standing still; map is read-only
bash scripts/dev/vctl-fleet.sh stop           # removes the generated PSKs/token
```

Verify independent telemetry, deliberate UNSTOP, STOP returning each vehicle to SAFE, and loss
of one peer isolated to that pair. Server-only mock evidence: `make demo-mocks`. Heavier workload:
`make qualify-spatial-sixteen`.

## 4. Control keys and safe shutdown

| Key | Effect |
|---|---|
| `R` | Deliberate UNSTOP. Wait for `ARMED locally`, then give a new direction. This displays VCTL permission. Check the bridge log for device ARM. |
| `W`/`S`/`A`/`D` or ↑ ↓ ← → | Forward, reverse, left, right. Fresh events renew the default 300 ms input pulse. Terminal key repeat can have gaps. Releasing gives neutral on expiry, then idle STOP after 2 s without operator activity. |
| `+` / `=` , `-` / `_` | Power 30–100 in steps of 5, with neutral request and fresh neutral accepted feedback. Startup power is 30% (can be raised to ~60% after arming when conditions permit). |
| `Space` / `X` | STOP. |
| `Q` | Send STOP, then quit and restore the terminal. |

Requested and accepted axes are normalized setpoints. The TUI shows the age of accepted telemetry and
marks it stale after 500 ms. Missing telemetry means accepted state is unknown. The bridge logs
acknowledged device exchanges and measured exchange RTT. Use that log to verify device STOP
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
    mixed signed duties and request ID. The bridge `DEBUG` log gives this ID, duty and device RTT.
2. USB sends framed device data only. On the Windows bridge use `--log-level DEBUG` to see the
   device request ID, read/write phase, and bytes received during a failed exchange. Firmware USB
   diagnostics are on a **separate 3.3 V UART0 TX** (GPIO43, common ground, 115200 8N1; adapter
   RX only, no adapter power). They report reset reason and bounded events for TX pressure, short
   writes, timeouts, request order, parser faults, watchdog/lease and unplug. Keep the USB COM
   port reserved for the protocol. For optional firmware PWM diagnostics, build the BLE sketch with
   `--build-property "compiler.cpp.extra_flags=-DIT4062_PWM_TRACE=1"` with Arduino CLI, or
   temporarily add `#define IT4062_PWM_TRACE 1` at the top of the sketch in Arduino IDE.
   Serial Monitor at 115200 shows the command sequence, mailbox age at target changes and
   LEDC readback when PWM reaches the requested level. STOP, watchdog and faults are
   event-driven. Use the dedicated BENCH build above for per-run PWM measurements.
3. At Power 100%, fresh straight-ahead input mixes to `255,255`. A single arrow's 300 ms lease
   includes time spent waiting for device ARM, so the motors may only see part of the ramp. The ramp
   rises by 24 duty counts per 10 ms step and observes a 100 ms neutral dwell where required.
   Compare repeated fresh TUI input with the bounded pulse recorded earlier in the BENCH build. If the bench reaches full
   duty on both sides and TUI does not, check the lease, VCTL freshness and BLE RTT logs. If each
   side works on its own but both sides stall with the expected PWM, measure loaded voltage at
   both DRV8833 supplies and check current limiting and ESP32 resets. The hardware observations
   so far do not establish a cause for the stall.

### Hardware acceptance (P13, Dev1)

Record real Windows/VM/USB observations in the [integration report](PHYSICAL_INTEGRATION_REPORT.md)
only after the owner performs them:

1. Verify power and reset checks, calibrate M1–M4 with lifted wheels, and load the USB build.
2. In the USB tester, verify each motor and each mask, direction at both duty signs, the inactive
   channels, the duration limit and cancellation. Exit the tester and verify mock routing before
   starting the production chain with the same firmware.
3. Start at low power with wheels lifted. Check each direction against the calibrated wheel signs and
   record supplies, current/load, and any unexpected motion. Check X/Y/Z in separate sessions,
   including the outside-wheel-only behavior when turning in X and Y. Repeat each STOP key and deliberate rearm.
4. Alternate motion and neutral repeatedly for at least two minutes while logging USB RTT. Record
   STOP/coast and shutdown separately from ACK times. If a command times out, capture the host
   exchange log and UART0 output before resetting, then verify fresh startup STOP and no replay.
5. With the cutoff ready, test Controller, Agent, Server, bridge exit, USB unplug and board reset. Record each recovery
   and verify disarmed startup, no replay, and a fresh `R` plus direction before any resumed drive.

### Recovery and cleanup

On Agent fault, stop using the Controller and cut motor power if output is uncertain. Check bridge and
Agent logs. Restore the bridge/car link, restart the Agent if it exited, and wait for its confirmed ready
line before restarting the Controller. A firmware watchdog or lost ACK can require a new device session.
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
