# INTEGRATION-02 candidate decisions — pending joint review

This is an implementation record for the disposable software candidate. It does not approve
R01–R06, modify originating VCTL behavior, authorize landing or accept the software.

| Decision | Candidate proposal and remaining review |
|---|---|
| R01 | Continue Dev2 PR #26 through the exact repaired INTEGRATION-01 export. Keep the standalone Agent viewer and the isolated physics sandbox. Both owners review lineage, scope and build/CI wiring before landing. No ownership reassignment. |
| R02 | Use the existing browser dashboard → loopback Controller HTTP and explicit GUI-only sampled input, rather than also building the proposed private pipe/Tk frontend. Values Space +40, left +35, right −35; both/neither straight. Approve local schema, trusted UI, idle amendment and actual desktop environment. CLI Enter/2000 ms remains authoritative. |
| R03 | Per-Controller sampled role fixed by that arm. Old then destination STOP, one shared 1 s local selection confirmation window, no remote STOP ACK. Receiver arm and motion expiry use the existing 100–1000 ms lease, default 300 ms; ticket validity is `min(lease,150 ms)`. AUTO expiry and the exact fail-closed workflow remain proposed. |
| R04 | Keep the Agent-owned SpatialBackend and current collision/SAFE recovery. Optional immutable fleet `120 × 90 m` uses the existing 4×4 spawn grid and two static obstacles; default standalone `20 × 15 m` remains available. Joint review the world profile/precision, slots and existing fault recovery. |
| R05 | Reuse Agent read-only WebVisualizer; map polls one local observation snapshot, preserving standalone SSE. No datagram/POSE1 stack, pose on VCTL, remote relay or Controller→map control dependency. Review the local schema, roster/identity trust and monotonic clock/age assumptions below. |
| R06 | A hosts dashboard/browser and Controllers; B hosts production Server, Agents and aggregate map. HTTP is loopback. Joint desktop keyboard, B real rendering, two-host LAN loss/recovery and acceptance are still required. See [runbook](INTEGRATION02_DEMO.md). |

## R02/R03: local Web Drive

Use the existing `POST /api/drive` endpoint, JSON, loopback Host/Origin and `X-VCTL-Token`.
Each object has exactly the keys shown. These records are private to this candidate;
integers are decimal, epoch and ticket are `1..4294967295`.

| Object | Meaning |
|---|---|
| `{"action":"arm-keys1","epoch":E}` | Deliberate manual UNSTOP. |
| `{"action":"arm-auto1","epoch":E}` | Deliberate AUTO UNSTOP after enabling a nonselected pair in the UI. |
| `{"action":"keys-ticket1","epoch":E}` | For the current eligible sampled arm only, issue one short-lived ticket (HTTP 200 with `epoch` and `ticket`). Supersedes any unused ticket and conveys no lease or idle credit by itself. |
| `{"action":"keys1","epoch":E,"ticket":T,"mask":M}` | Valid mask 0–7: bit 0 Space, bit 1 Left, bit 2 Right. Decode targets on the Controller. First eligible sample must be all-up; the frontend requires a new trusted event after successful all-up. |
| `{"action":"auto1","epoch":E,"ticket":T,"mask":M}` | Valid index 0–3 selecting `(40,0)`, `(40,35)`, `(40,-35)`, `(0,0)`. Browser draws about every 500 ms with no pose input. |

The matching current full-TX UNSTOP OK enables a sampled role; `GET /api/status` exposes
`keys_armed` for the manual arm. HTTP admission is neither network delivery nor backend
acceptance. Tickets do not wrap within a process; current epoch/role, single-use and age are
validated on receipt. Lease age starts at ticket issuance, before the browser captures the
key state, to include HTTP and queue time. The receiver checks expiry before API/RX/TX
and ordinary publication. STOP, peer/connection/lifecycle revocation and relevant Vehicle SAFE
retire the role; partial TCP frames follow existing complete-or-retire rules. Normal release
publishes neutral throttle with any held steering retained. All-up gives one idle credit only
on a true down→up transition, then ordinary idle resumes. The first all-up and repeated all-up
do not start publication or extend quiet idle. AUTO never credits operator activity, uses the
earlier ordinary idle deadline or 2 s absolute cap after matched OK, and must retain fresh
sample/lease admission. No timer or reconnect can arm.

The browser uses `isTrusted` down/up events, no repeat edges, stage focus, document focus and
visibility around capture, per-pair local generation and a single in-flight capture operation.
An outstanding action response from a spent generation cannot grant motion. Browser focus and
held key state are assertions made by the trusted local dashboard; tickets bound the age and
order of submissions, but cannot verify physical key state, distinguish a modified
token-bearing client, or replace real desktop qualification. Lost keys after blur are treated
conservatively: release and press again after a deliberate re-arm. Legacy Web `unstop`/`set`/
`renew` retain request grammar and bounded admission on their own arm; they do not generate
GUI idle credit. A configured CLI on stdin remains a deliberate operator entrypoint and retires
sampled authority if it takes over with a valid set. No VCTL bytes change.

## R05: read-only local observation

The Agent's `GET /observation-v1` is on the existing viewer's IPv4 loopback port. Exact numeric
loopback Host is required; browser origins get no access to this producer endpoint. Legacy
read-only `/stream`, `/arena` and `/obstacles` remain for standalone use and the prior optional
local dashboard overlay. They are not map inputs. The new endpoint exists only in Agent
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
