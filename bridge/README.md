# VCTL physical bridge (Windows host) — private TCP to USB Serial or BLE

Status: Software tests use simulated BLE and COM devices. See the
[physical demo runbook](../docs/PHYSICAL_DEMO_RUNBOOK.md) for USB hardware acceptance.

The bridge is not a VCTL peer. The Linux Vehicle Agent (`PhysicalBackend`) keeps all VCTL
authentication, sequencing, SAFE fencing and freshness. The bridge turns each request into exactly
one USB or BLE device exchange and returns exactly one reply. It never retries, replays or refreshes motion.

```
Linux VM: Agent / PhysicalBackend --TCP (this file)--> Windows: vctl_ble_bridge.py --USB or BLE--> ESP32 car
```

USB (`usb_car.py`) and BLE share the existing 7-byte commands, 5-byte ACKs, 350 ms exchange
budget and one exchange in flight. See [firmware/PROTOCOL.md](../firmware/PROTOCOL.md) for USB
framing and the BLE device contract. Use Python 3.11+.

## Run

```text
# no Bluetooth, nothing can move (prints "MOCK MODE", replies carry mock=1)
python vctl_ble_bridge.py --mock --listen-host <private-IP> --listen-port 9500

# USB production build; replace COM5 with the board's native USB COM port
python -m pip install "pyserial>=3.5,<4"
python -m serial.tools.list_ports -v
python vctl_ble_bridge.py --usb-port COM5 --motor-mode X --listen-host 192.168.250.1 --listen-port 9500 --log-level DEBUG

# BLE fallback with the BLE production build
python -m pip install "bleak>=1.0,<4"
python vctl_ble_bridge.py --listen-host <private-IP> --listen-port 9500
```

* `--listen-host` must be a literal IP of the interface reachable from the VM (host-only/NAT/bridged
  adapter). Bind candidates are loopback and RFC 1918 private IPv4. The bridge endpoint has no authentication.
  Restrict the Windows firewall rule to the VM's IP. Default is loopback.
* One client at a time. A second connection is closed immediately. The bridge uses one 30 s startup
  budget for COM open, USB session setup and STOP, or for BLE discovery, connection/GATT,
  subscription and STOP. The Agent confirms a separate STOP before joining the VCTL pair.
* USB does not load Bleak. `--motor-mode X|Y|Z` is selected during neutral USB startup (default `Z`).
  Change mode by stopping the demo and starting a fresh bridge and Agent session.
* `--mock-start-ms 4500` simulates slow discovery without Bluetooth.
* With the bridge stopped and the board flashed in BENCH mode, `python ble_bench.py` runs
  STOP/PING from Windows. Use `--motor 1 --duty 30 --log-file bench.log` for a bounded
  single-motor pulse. See the
  [runbook](../docs/PHYSICAL_DEMO_RUNBOOK.md) for bounded left/right/both-side motion and PWM diagnostics.
* `--idle-stop-ms` (default 450, range 50–599): if the device is armed and no fresh ARM/DRIVE arrives
  for this long, the bridge sends STOP and reports `err=8`. It never re-sends the last duty.
* `--ble-name`, `--ble-address`, `--scan-timeout` select the device; no MAC is hard-coded.

## TCP wire format (little endian, fixed size, no resynchronisation)

Request, 10 bytes `<BBIhh`: `magic=0xB5, op, id(u32), left(i16), right(i16)`.
Reply, 13 bytes `<BBIBBBBBH`: `magic=0xB6, op, id, ok, err, armed, ready, mock, rtt_ms(u16)`.

| op | meaning | args |
|---|---|---|
| 1 ARM | Device ARM (no movement) | left=right=0 |
| 2 DRIVE | signed duty −255..255 each side (0/0 = neutral, stays armed) | left, right |
| 3 STOP | disarm; always forwarded | 0, 0 |
| 4 PING | no motion refresh | 0, 0 |
| 0x10 STATUS (reply only, id 0) | unsolicited: startup ready, device fault, idle watchdog | – |

* `id` is chosen by the client, strictly increasing per connection (no wrap, no reuse). It is
  independent of VCTL sequences and of the device sequence (which the bridge owns, starting at 1).
* `ok=1` means the **device acknowledged** that exact exchange (ACK status 0, matching op and
  sequence). A socket write is never a success. `armed` is the device-confirmed state after it.
  `rtt_ms` is the measured write-to-ACK time, not motor response time.
* `ready=1` only after USB session/mode setup or BLE subscription, followed by a confirmed STOP.
  A fresh connection is always disarmed.

| err | name | session effect |
|---|---|---|
| 0 | ok | – |
| 2 | range | request refused (|duty|>255, or arguments on a non-DRIVE op); session continues |
| 3 | not-ready | DRIVE while disarmed, ARM while armed, or session not ready; no device write |
| 4 | device | Timeout/wrong or duplicate ACK/rejection/link loss: session fault, STATUS(ready=0), STOP attempted, TCP closed |
| 5 | superseded | request was never sent to the device because a newer one (or STOP) replaced it |
| 7 | session-closed | pending request dropped by a device fault |
| 8 | idle-watchdog | STATUS only: bridge sent STOP (`armed=0`) |
| 9 | start-failed | STATUS only: device start failed, TCP closed |

A bad magic, unknown op or non-increasing id closes the connection without a reply (a fixed-size
stream cannot be resynchronised) and attempts STOP.

## Ordering and priority

One device exchange is in flight. Beyond it the bridge keeps **one** latest unsent ARM/DRIVE/PING slot
and **one** STOP slot, so memory is bounded and no stale motion is queued. A new request supersedes
the unsent one (reply `err=5`). STOP supersedes everything unsent and runs next; it cannot cancel an
exchange already sent to the device (up to the 350 ms ACK timeout).

On client EOF, malformed input, send failure or any device fault the bridge makes a bounded
best-effort STOP and closes. If the device is unreachable the firmware lease (300 ms) and armed
heartbeat (600 ms) are the only fallback; this is not a certified stop-time bound.

## Tests

```text
python -m unittest discover -s bridge/tests -v      # or: make test-bridge
```

Real loopback TCP against `SimBleClient` (firmware-like ACKs with injected delay and faults); no
Bluetooth or Windows needed. Covers split/coalesced frames, malformed input, range, second client,
EOF, ACK delays 70/90/140/160 ms and over budget, silent/wrong/duplicate/rejected ACK, link loss,
STOP priority, latest-only under a 20 Hz stream, idle watchdog, reconnect without replay.
The USB tests use real loopback TCP and a fake COM port. They cover framing and correlation,
startup faults, reconnect/reset, cancellation ordering and 10 seconds of fresh DRIVE requests.
These suites do not exercise real Windows COM/BLE, VM-to-host routing or the car.
