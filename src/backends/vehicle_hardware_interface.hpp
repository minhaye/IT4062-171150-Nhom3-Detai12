#pragma once

// Exact internal declarations from HARDWARE_BACKEND_CONTRACT.md §2.
// Dev1 scoped I-03B authorization; not a public VCTL API or a backend implementation.
#include "vehicle/vehicle_safety.hpp"
#include <chrono>
#include <cstdint>
#include <optional>
#include <variant>

namespace vctl::backend {
using Clock = vehicle::VehicleSafety::Clock;
using TimePoint = Clock::time_point;
using Command = vehicle::VehicleSafety::BackendCommand;

struct Token {
    std::uint32_t sequence;
    std::uint64_t epoch;
};
enum class SubmitResult { Queued, NotReady, Faulted, InvalidCommand };
enum class SafeCause { Startup, SessionChange, Stop, PeerOffline, TransportLost,
                       ControlTimeout, BackendFault, Shutdown };
struct SafeRequest {
    std::uint64_t request_id;
    SafeCause cause;
};
enum class FaultCode { Initialization, LinkLost, AcceptanceTimeout,
                       SafeTimeout, DeviceFault, EventOverflow,
                       InconsistentAcceptance };
struct Ready {};
struct Recovered {};
struct Accepted {
    Token token;
    std::int16_t throttle;
    std::int16_t steering;
};
struct SafeApplied { std::uint64_t request_id; };
struct Fault { FaultCode code; };
using Event = std::variant<Ready, Recovered, Accepted, SafeApplied, Fault>;

struct Snapshot {
    bool ready = false;
    bool faulted = false;
    bool applied_known = false;
    bool safe_pending = true;
    std::optional<Token> active_control;
    std::int16_t throttle = 0;
    std::int16_t steering = 0;
    std::uint64_t last_safe_request_id = 0;
};

class VehicleHardwareInterface {
public:
    virtual ~VehicleHardwareInterface() = default;
    virtual void initialize(TimePoint now) noexcept = 0;
    virtual SubmitResult submit_control(const Command& command,
                                        TimePoint now) noexcept = 0;
    virtual void request_safe(SafeRequest request, TimePoint now) noexcept = 0;
    virtual void service(TimePoint now) noexcept = 0;
    virtual std::optional<Event> take_event() noexcept = 0;
    virtual Snapshot snapshot() const noexcept = 0;
    virtual std::optional<TimePoint> next_deadline() const noexcept = 0;
    virtual void shutdown(TimePoint now) noexcept = 0;
};
} // namespace vctl::backend
