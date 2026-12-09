# Project architecture — IT4062 Topic 12

**Status:** Approved product requirements for Simulated Vehicle Control. Implementation status is tied to the [reviewed baseline](DEVELOPMENT_ROADMAP.md#reviewed-baseline). Pending technical approvals and proposed responsibilities do not amend existing contracts or authorize implementation.

```text
Controller GUI or CLI
        |
        v
Controller process <-- VCTL/TCP --> Server <-- VCTL/TCP --> Vehicle Agent process
                                                                   |
                                                         VehicleHardwareInterface
                                                                   |
                                                          one selected backend
```

The GUI supplies local input to the Controller; the CLI is an alternative input mode of the same executable. Each Controller and Agent authenticates on connection using its configured identity. The Server enforces static pairing.

| Component | Responsibility |
|---|---|
| Controller | Operator input, client authentication, command sequencing/publication, peer state and telemetry reception. In GUI mode the Controller remains the only VCTL client on that side. |
| Server | Authentication, static pairing, connection lifecycle, routing and network-side validation, ordering and bounded flow control. |
| Vehicle Agent | Device-side network session, command processing, VehicleSafety and backend coordination. `CONTROL_RECEIVED` confirms Agent admission to the Server; it does not mean backend acceptance. |
| Backend | Implements the in-process C++ `VehicleHardwareInterface`, including bounded service, acceptance, SAFE and truthful snapshots. It is neither a separate process nor a network protocol. |

| Backend | Status and role |
|---|---|
| `SimulatedBackend` | **Implemented and integrated.** Logical/reference targets and SAFE behavior for network/safety regression. No spatial motion; preserve existing behavior. |
| `PhysicsBackend` | **Planned; model already exists.** Adapt `Physics2DModel` to the same interface and provide actual simulated position, heading and velocity. Required for the final software demo; Agent and map integration is pending. |
| Linux ESP32 backend | **Optional, deferred (HW02–HW06).** A future implementation within the Linux Agent process talks to firmware over a separate device protocol (e.g. UART/USB). The VCTL path stays the same. Merged HW01 is software readiness for asynchronous acceptance and SAFE confirmation, not device or hardware evidence. |

## Operating modes

- **Standalone 1-to-1:** one reusable Controller panel, one Controller process, one Server and one Agent with a selected simulated backend (or an optional future physical backend). No multi-vehicle Demo GUI, random source, map or multi-vehicle supervision required. The CLI remains available independently.
- **Primary N-to-N demo:** Computer A runs the panel in a Demo GUI with selection, bounded random input and minimal supervision of N independent Controller processes. Computer B runs one production Server, N independent Agents with one PhysicsBackend each, and a local Map Visualizer. Selection transfers ordinary input authority; it preserves healthy authenticated sessions and static pairing. The map observes actual local pose and cannot command vehicles. See [demo behavior and evidence](DEMO_SPEC.md).

## Academic scope

Dev1 supplied the academic requirements from the course documents. Topic 12 calls for low-latency real-time control, continuous device state feedback, safe loss and recovery, and a device stop on control-signal loss. Common requirements emphasize concurrent clients, application framing over TCP, complete send/receive handling, malformed input, cleanup and operational evidence.

Prioritize socket APIs, the custom application protocol, concurrency, process management, buffering, timeouts and nonblocking I/O. Keep physics, rendering and random navigation simple. The published Topic 12 wording encourages physical hardware rather than requiring it; separate commitments to the instructor have not been waived, and no instructor approval is implied.

## Technical authority

Use [VCTL v0.4](PROTOCOL_SPEC_v0.4.md) for wire/lifecycle, [Shared API](SHARED_API_CONTRACT.md) and [C++ headers](../include/vctl/) for declarations, and the [Server](SERVER_SPEC.md), [Controller](CONTROLLER_SPEC.md), [Agent](VEHICLE_AGENT_SPEC.md), [backend](HARDWARE_BACKEND_CONTRACT.md), [HW01](HW01_ASYNC_CANDIDATE.md) and [integration](DEVELOPMENT_INTEGRATION_CONTRACT.md) documents for their scoped requirements. The originating VCTL spec stays in Project Workspace. Historical status/owner statements describe the original scope; current inventory and the reassignment proposal are in the [roadmap](DEVELOPMENT_ROADMAP.md). Where behavior is ambiguous, obtain both-owner review before editing.
