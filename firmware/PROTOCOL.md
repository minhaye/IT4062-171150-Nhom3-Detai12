# Production USB Serial, BLE V1 and diagnostic BENCH

Service `a1f40620-4b12-4a01-8b01-000000000001`.
Command characteristic ends in `0002` (write with response); ACK ends in `0003` (notify). Full UUIDs in [ble_car.py](../bridge/ble_car.py). BLE advertised name `IT4062-CAR`.

One command per GATT write; all integers little-endian (not the existing IT4062 TCP wire protocol). Command 7 bytes: opcode u8, sequence u16, left i16, right i16. Sequence starts at 1 per BLE session, wraps through 0. One outstanding command. ACK 5 bytes: opcode u8, sequence u16, status u8, armed u8 (0/1).

| Opcode | Action |
|---|---|
| 1 | ARM with zero args, no movement |
| 2 | DRIVE, signed left/right duties -255..255, 0/0 is neutral but stays armed |
| 3 | STOP, disarm with zero args |
| 4 | PING with zero args, no motion refresh |

Status: 0 OK, 1 bad frame, 2 bad sequence, 3 not ready/faulted, 4 expired mailbox item. Valid STOP always disarms; recognizable STOP cuts drive even with invalid sequence. Bad input, mailbox overflow, PWM fault, ACK send failure, or expiry faults the session. Use a new BLE session and ARM explicitly after a fault. Physical PWM failure is latched until reset. No motion while disarmed.

The exchange timeout on the bridge is 350 ms. Firmware expires nonzero DRIVE after 300 ms
without a new DRIVE, and faults an armed session after 600 ms without a valid command.
An ARM or PING does not refresh the DRIVE lease. A mailbox item at least 100 ms old cannot
authorize motion. Disconnect clears output and ARM when processed by the device loop.

STOP acknowledgment confirms all eight PWM inputs accepted zero duty. EEP is hardwired high,
so coast depends on the outputs and the operator retains a physical power cutoff. Ramp is
24 counts per 10 ms with at least 100 ms of neutral before reversal. ACKs describe accepted
commands and the armed bit. They do not measure wheel motion. Use this unpaired service on
the private, supervised bench described in the [runbook](../docs/PHYSICAL_DEMO_RUNBOOK.md).

### BLE Calibration Management (`0004` / `0005`)

On the same service `a1f40620-4b12-4a01-8b01-000000000001` (production BLE build only),
characteristic `0004` (`CAL_CMD`, write with response) and `0005` (`CAL_ACK`, notify) manage
the per-motor PWM gain profile (`[50..100]%` for M1–M4) independently of motion commands:

- `CAL_CMD` (12 bytes, little-endian): `magic:u8(0xC1) | op:u8(1=GET,2=SET) | seq:u16(>=1) | gains[4]:u8 | revision:u32`
- `CAL_ACK` (16 bytes, little-endian): `magic:u8(0xC2) | op:u8 | seq:u16 | status:u8(0=OK,1=BAD_FRAME,2=BAD_SEQ,3=OUT_OF_RANGE,4=NOT_READY) | applied:u8(0/1) | gains[4]:u8 | revision:u32 | profile_crc:u16`
- `profile_crc` is CRC-16/CCITT-FALSE over `[schema_version(1), g1, g2, g3, g4, sign_bits, revision_le32]`.
- Calibration operations never arm, drive, or refresh Gate watchdogs/leases, and motion/STOP commands always take priority.

## USB production and maintenance framing

Build for ESP32-S3 native **Hardware CDC and JTAG** with **USB CDC On Boot** enabled,
`IT4062_USB=1` and `IT4062_BENCH=0`. USB uses no BLE services or firmware text diagnostics
on the CDC port. Open it at 115200, 8N1, without flow control. Close the Serial Monitor first.
The existing TCP bridge and VCTL wire formats are independent of this framing.

Each record is `!` + lowercase ASCII hex (two characters per byte) + LF (`0x0a`, no CR).
The decoded bytes are `type:u8 | identity:u64 | request:u32 | payload | crc:u16`, little-endian.
CRC-16/CCITT-FALSE (polynomial `0x1021`, initial `0xffff`, no reflection or final XOR) covers the
header and payload. The type determines the exact length; maximum is 23 decoded bytes or
48 wire bytes. CRC detects corruption and the tokens identify sessions; neither authenticates a peer.

| Type | Direction | Identity and request | Exact payload |
|---|---|---|---|
| `01` HELLO | Host → board | Nonzero host nonce; request 0 | Empty |
| `02` CHALLENGE | Board → host | Echo HELLO identity and request | Nonzero board-generated token u64 |
| `03` CONFIG | Host → board | Board token; request 1 | Mode ASCII `X`, `Y`, `Z`, `B` or `E` |
| `04` CONFIG_ACK | Board → host | Echo CONFIG identity and request | Selected mode, one byte |
| `05` COMMAND | Host → board | Board token; request 2 onward | Existing 7-byte command |
| `06` ACK | Board → host | Echo COMMAND identity and request | Existing 5-byte ACK |
| `07` PULSE | Host → board | Board token; next request | Motor mask u8, duration ms u32, signed duty i16 |
| `08` PULSE_ACK | Board → host | Echo PULSE identity and request | Exact PULSE payload |
| `09` BENCH_STOP | Host → board | Board token; next request or one beyond it | Empty |
| `0a` BENCH_STOPPED | Board → host | Echo BENCH_STOP identity and request | Empty; confirms settled zero duty |

On COM open the bridge purges host buffers. HELLO retires the previous device session, disarms,
resets the device sequence to 1 and requires settled zero duty on all eight LEDC inputs
before CHALLENGE. A new token prevents queued frames from a prior session or a previous boot
from completing startup. CONFIG is allowed once, while disarmed and zero-verified. `X` selects
M1/M2, `Y` selects M3/M4, and `Z` selects all four. X/Y retain one-wheel turns; Z retains the
existing four-motor mapping. The next command must be STOP, sequence 1. A successful STOP ACK
also requires settled zero readback. Only then can the bridge announce TCP ready. No automatic ARM
or motion replay occurs.

Only one ordinary exchange may be outstanding. Request IDs advance without wrap; the existing 16-bit
command sequence advances independently and wraps. Every ACK must match the outer type/token/ID
and inner opcode/sequence/status/armed state. Malformed, wrong or additional replies fault the
bridge session. Invalid incoming device frames, wrong session/sequence and live CONFIG cause
neutral output and retire the session. A new `!` abandons an unfinished frame without allowing it
to complete; the firmware stops on malformed or expired partial input and can parse the next HELLO.
Normal STOP disarms and permits a later explicit ARM in the same healthy session. A
valid neutral DRIVE stays armed and refreshes the Gate; repeated neutral does not rewrite PWM.

The exchange budget remains 350 ms. The firmware services one framed reply without waiting for
the USB TX buffer, retaining its unsent suffix for at most 100 ms from serialization. An expired
reply retires the session and fences the output. A deadline is a failed exchange; the firmware
never retries a received command. TX pressure and short writes are logged once per affected reply
on a separate UART0 (GPIO43 TX, 115200 baud), along with bounded fault events. A successful buffer
write indicates acceptance by the driver; only the correlated reply at the host confirms delivery.
Firmware applies the existing 100 ms freshness limit from
the observed start of a frame; the 300 ms nonzero DRIVE lease and 600 ms armed watchdog run
independently of the host. A USB unplug seen by firmware also retires the session. On fault or
graceful bridge exit, the bridge attempts STOP before closing COM. If Windows or the USB link
cannot deliver it, the firmware deadlines are the fallback. PWM readback measures duty, not
wheel position or brake effectiveness.

`B` and `E` select exclusive USB maintenance sessions. The serial OS handle is exclusive
between the bridge and tester; changing the firmware session type requires a fresh HELLO,
configuration and confirmed startup STOP. The board accepts PULSE only while confirmed
neutral and disarmed in maintenance. Every nonzero mask from `0x01` to `0x0f` is allowed
(bit 0 selects M1). Duty must be nonzero with magnitude at most 255. The host chooses a
finite maximum; the board caps duration at 1000 ms in `B` and 10000 ms in `E`.
PULSE arms nothing. Explicit ARM and the first valid DRIVE follow; both DRIVE duty
fields must equal the prepared signed duty. The board starts its absolute timer on
the first accepted DRIVE and later DRIVE frames only refresh the motion lease.
On expiry the board disarms, writes zero and refuses further DRIVE for that pulse.

BENCH_STOP cuts PWM before waiting on a preceding reply and invalidates the pulse.
It may skip one request ID for a command whose write was canceled. The host can discard
only that canceled command's correlated reply while awaiting BENCH_STOPPED. Once STOP is
confirmed both sides restart the inner command sequence at 1; the outer request count
continues. The next pulse requires a new operator command. On any unconfirmed STOP, the
tester reports the failure and exits; the lease and watchdog still apply.

## Dedicated BENCH build

`IT4062_BENCH=1` selects `IT4062-BENCH` and GATT UUID suffixes `0011` (service),
`0012` (write with response) and `0013` (notify), using the prefix above. Only one mode
is compiled into a given image. BENCH uses the same opcodes, sequence, statuses, Gate,
SideRamp and GPIO mappings as BLE V1.

Compile-time GPIO mapping is selected via `IT4062_PINMAP` (default `2`: final physical
ESP32-S3-N16R8 wiring M1=4/5, M2=6/7, M3=12/11, M4=10/9; `0`: historical legacy M1=4/5,
M2=6/7, M3=8/9, M4=10/11; `1`: alternative ESP32-S3 DevKitC with RGB LED on GPIO38,
M1=4/5, M2=13/14, M3=1/2, M4=48/47). `IT4062_ALT_PINMAP=0|1` remains supported as a
compatibility alias. Wire formats, motor IDs, direction signs, X/Y/Z modes, PWM behavior,
STOP and watchdogs remain identical across USB, BLE and BENCH builds.

A BENCH command is 8 bytes, little-endian: opcode u8, sequence u16, signed duty i16,
motor mask u8 and duration in ms u16. DRIVE accepts signed magnitudes 1–255, one
selected motor or a left (`0x05`), right (`0x0a`) or both (`0x0f`) mask, and 500–10000 ms.
The lowest mask bit selects M1. ARM, STOP and PING use zero arguments. A repeat DRIVE
keeps the same mask, duty and duration and refreshes the 300 ms Gate lease. The deadline
is fixed by receipt of the first DRIVE. A terminal pulse cannot resume on that connection.

The BENCH ACK fits the default ATT MTU. It starts with the familiar five fields in five
bytes (opcode, sequence u16, status, armed), followed by four peak duty bytes, four u16
cumulative nonzero times in milliseconds (both in M1–M4 order), an end-reason byte
(0 active/no run, 1 STOP, 2 duration, 3 watchdog/lease, 4 disconnect, 5 fault, 6 ACK
fault, 7 PWM fault) and a zero-verified byte. Use the correlated final STOP ACK for the
completed report. If a STOP reply goes missing, the tool attempts STOP again and closes the
session, and the firmware stops on disconnect or lease expiry. Serial records the PWM summary
locally. The firmware samples LEDC after the duty register has had time to update.
Nonzero PWM time has firmware-loop resolution. BLE RTT is measured by the Windows bench client.
