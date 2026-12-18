# Production BLE V1 and diagnostic BENCH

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

## Dedicated BENCH build

`IT4062_BENCH=1` selects `IT4062-BENCH` and GATT UUID suffixes `0011` (service),
`0012` (write with response) and `0013` (notify), using the prefix above. Only one mode
is compiled into a given image. BENCH uses the same opcodes, sequence, statuses, Gate,
SideRamp and GPIO mappings as BLE V1.

A BENCH command is 8 bytes, little-endian: opcode u8, sequence u16, signed duty i16,
motor mask u8 and duration in ms u16. DRIVE accepts signed magnitudes 1–255, one
selected motor or a left (`0x05`), right (`0x0a`) or both (`0x0f`) mask, and 500–1000 ms.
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
