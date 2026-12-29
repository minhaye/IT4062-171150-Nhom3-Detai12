# INTEGRATION-02 candidate decisions — pending joint review

This is an implementation record for the disposable software candidate. It does not approve
R01–R06, modify originating VCTL behavior, authorize landing or accept the software.

| Decision | Candidate proposal and remaining review |
|---|---|
| R01 | Continue Dev2 PR #26 through the exact repaired INTEGRATION-01 export. Keep the standalone Agent viewer and the isolated physics sandbox. Both owners review lineage, scope and build/CI wiring before landing. No ownership reassignment. |
| R02 | Superseded by [PR #30](https://github.com/minhaye/IT4062_Topic12_Code/pull/30) (agreed by both owners): the browser dashboard → loopback Controller HTTP sends WASD as ordinary Web `set` setpoints. W/↑ +50, S/↓ −50, Shift ±100; A/← steering +75, D/→ −75. A Web `set` counts as operator activity again; the 2000 ms idle STOP applies once all keys are released. The sampled-input ticket API (`keys1`) stays in the Controller, but no dashboard uses it. CLI Enter/2000 ms is unchanged. Real desktop keyboard qualification is still required. |
| R03 | One selected pair takes manual keys. Changing selection releases keys, sends a neutral `set` to the old pair (no STOP) and revokes AUTO on the destination. Every Web `set` is admitted under the existing 100–1000 ms lease, default 300 ms; the dashboard repeats it every 80 ms while a key is held. STOP, peer/connection loss and Vehicle SAFE revoke the epoch. Auto-Patrol only drives pairs the operator armed and enabled; it never arms. |
| R04 | Keep the Agent-owned SpatialBackend and current collision/SAFE recovery. Optional immutable fleet `120 × 90 m` uses the existing 4×4 spawn grid and two static obstacles; default standalone `20 × 15 m` remains available. Joint review the world profile/precision, slots and existing fault recovery. |
| R05 | Reuse Agent read-only WebVisualizer; map polls one local observation snapshot, preserving standalone SSE. No datagram/POSE1 stack, pose on VCTL, remote relay or Controller→map control dependency. Review the local schema, roster/identity trust and monotonic clock/age assumptions below. |
| R06 | A hosts dashboard/browser and Controllers; B hosts production Server, Agents and aggregate map. HTTP is loopback. Joint desktop keyboard, B real rendering, two-host LAN loss/recovery and acceptance are still required. See [runbook](INTEGRATION02_DEMO.md). |

## R02/R03: local Web Drive

Use the existing `POST /api/drive` endpoint, JSON, loopback Host/Origin and `X-VCTL-Token`.
Each object has exactly the keys shown; epoch is `1..4294967295`. The WASD dashboard sends:

| Object | Meaning |
|---|---|
| `{"action":"unstop","epoch":E}` | Deliberate UNSTOP (key U, the unlock button, or U on a row). No timer or reconnect arms. |
| `{"action":"set","throttle":T,"steering":S,"epoch":E,"source":"manual"}` | Held-key setpoint, repeated every 80 ms while a key is held; releasing all keys sends `(0,0)`. |
| `{"action":"set","throttle":55,"steering":35,"epoch":E,"source":"auto"}` | Auto-Patrol every 100 ms, only for a nonselected pair that is armed and has AUTO enabled. |
| `{"action":"stop"}` | STOP for the selected pair (Space) or for every pair (Escape, STOP ALL). |

HTTP admission is neither network delivery nor backend acceptance. The Controller checks the
current epoch and armed state, and admits one source (manual or auto) per lease. A Web `set`
is operator activity and restarts the 2000 ms idle window, as a CLI `set` does; `renew` is
accepted only for the unchanged live target and gives no idle credit. If no admitted `set`
arrives within the lease, the Controller publishes STOP(OPERATOR_IDLE). STOP,
peer/connection/lifecycle revocation and relevant Vehicle SAFE change the epoch, so a late
request or response from the old epoch cannot move the vehicle. Window blur and a hidden page
release all keys. The Agent 250 ms watchdog and VehicleSafety rules are unchanged.

The dashboard does not check `event.isTrusted`, so it cannot tell a physical key from a script
in the same page; the token, loopback Host/Origin and epoch are the boundary. The
`arm-keys1`, `arm-auto1`, `keys-ticket1`, `keys1` and `auto1` objects remain in the Controller
and in `tests/test_controller_web_drive.py`, but no dashboard sends them. A configured CLI on
stdin remains a deliberate operator entrypoint. No VCTL bytes change.

The WASD dashboard draws poses from each Agent viewer (`/stream`, `/arena`, `/obstacles`) at
`vis` + index. When no viewer is reachable (for example `vis=0` on host A), driving still works
but the dashboard shows no positions; use the aggregate map on B.

## R05: read-only local observation

The Agent's `GET /observation-v1` is on the existing viewer's IPv4 loopback port. Exact numeric
loopback Host is required; browser origins get no access to this producer endpoint. Legacy
read-only `/stream`, `/arena` and `/obstacles` remain for standalone use and the WASD dashboard
pose overlay. They are not map inputs. The new endpoint exists only in Agent
composition; the local physics sandbox's actuator cannot be part of the map.

Map `map-roster-v1` is a header followed by 1–16 tab-separated `Vehicle ID`, `observer port`,
`spawn slot` records. Unique canonical Vehicle IDs (VCTL ASCII), ports, and slots, plus
trusted local operator configuration, bind observation sources explicitly. Fleet slots are
0–15; the `default` single-vehicle profile uses slot 0. For fleet mode, all Agents use
`VCTL_OPEN_ARENA=1 VCTL_FLEET_WORLD=1` with dimensions `120 × 90`; spawn coordinates are
`(48 + 8*(slot % 4), 33 + 8*(slot // 4), 0 rad)`. `--world default` selects the existing
standalone arena. The map verifies the full immutable observation/rendering profile
(dimensions, geometry, dynamics and ordered static obstacles) and reported slot before admitting
a sample. The roster is the local trust root; a hostile local process impersonating a roster
port and ID is out of scope. No auth or remote safety claims come from the map.

Exact packet keys: `schema` (integer 1), `id`, `slot`, `incarnation_ns`, `sample_ns`, `seq`,
`arena`, `obstacles`, `pose`. Arena uses named numeric dimensions/dynamics and `drive:false`;
obstacles are ordered `x0,y0,x1,y1` boxes. The Agent copies the authoritative latest snapshot;
poses are finite `{x,y,th,v,steer}` in metres, radians and m/s, or `null` (unknown). Age
and incarnation use Linux same-host `CLOCK_MONOTONIC` (C++ steady clock / Python monotonic
clock); host suspend time is outside this clock and desktop qualification should cover the
actual operating environment. No cross-host clock comparison. Reject older incarnations,
non-increasing sequence within an incarnation, non-increasing source time, and future/expired
samples. A fresh matching restart can reset sequence. A sample already ≥300 ms old is rejected,
including time queued for HTTP; previous data expires independently. No position extrapolation.

The map makes at most one read per configured Vehicle per batch (≤16); an absolute 180 ms
request deadline, then 100 ms between batches, caps retries. Observer snapshots are copied
with the existing Agent try-lock/drop rule. The map serves only `/`, `/map.js`, `/poses` at
exact numeric loopback Host, with no CORS, four clients, a 4 KiB header budget and a 750 ms
absolute client deadline. Browser polling is single-flight with abort and an independent local
freshness deadline. The map distinguishes unknown from stale and hides both markers, including
when disconnected. Latest actual pose is distinct from Controller accepted correlation, and
neither displayed zero velocity nor local STOP drain certifies SAFE.
