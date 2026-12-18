#pragma once

#include "vehicle/agent_network.hpp"
#include "common/diagnostic_output.hpp"
#include "backends/vehicle_hardware_interface.hpp"

#include <array>
#include <memory>

namespace vctl::vehicle {

// One process-lifetime core and exclusively owned backend incarnation. Construct
// before AgentNetwork, destroy after it. No backend replacement/callback API.
// Backend implementations are injected; no test fake is linked into production.
class TelemetrySequence {
public:
    explicit TelemetrySequence(std::uint32_t last = 0) noexcept : last_(last) {}
    std::optional<std::uint32_t> next() noexcept {
        if (last_ == UINT32_MAX) return std::nullopt;
        return ++last_;
    }
private:
    std::uint32_t last_;
};

class AgentApplication final : public NetworkApplication {
public:
    // safe_confirmation_grace == 0 (default) keeps the HW01 rule: an unresolved SAFE at a 100 ms telemetry
    // sample retires the session. A device backend whose SAFE confirmation takes longer than one telemetry
    // period (BLE) may opt in to a bounded grace; see docs/PROPOSAL_SAFE_CONFIRMATION_GRACE.md.
    explicit AgentApplication(std::unique_ptr<backend::VehicleHardwareInterface> backend,
                              std::chrono::milliseconds safe_confirmation_grace = std::chrono::milliseconds(0),
                              std::chrono::milliseconds startup_timeout = std::chrono::milliseconds(0),
                              bool trace_drive = false, const DiagnosticOutput* diagnostics = nullptr);
    ~AgentApplication() override;
    AgentApplication(const AgentApplication&) = delete;
    AgentApplication& operator=(const AgentApplication&) = delete;

    void network_event(const NetworkEvent& event) noexcept override;
    bool dispatch(const protocol::Message& message) noexcept override;
    void check_time() noexcept override;
    void service() noexcept override;
    std::optional<TimePoint> next_deadline() const noexcept override;
    std::optional<protocol::Message> take_required() noexcept override;
    std::optional<protocol::Telemetry> telemetry() const noexcept override { return telemetry_; }
    void telemetry_started(std::uint32_t sequence) noexcept override;
    bool healthy() const noexcept override { return !failed_; }
    void begin_shutdown() noexcept;
    bool shutdown_safe() const noexcept;
    bool startup_ready() const noexcept { return ready_ && !faulted_ && confirmed_neutral(); }
    void finish_shutdown() noexcept;

    const VehicleSafety& safety() const noexcept { return safety_; }
    std::optional<backend::FaultCode> last_fault() const noexcept { return last_fault_; }
    std::size_t queued_events() const noexcept { return count_; }

private:
    friend struct AgentApplicationTestAccess;
    void request_safe(backend::SafeCause cause, TimePoint now) noexcept;
    void fault(backend::FaultCode code, TimePoint now) noexcept;
    void tick(TimePoint now) noexcept;
    void turn() noexcept;
    void submit(const VehicleSafety::BackendCommand& command, TimePoint now) noexcept;
    void event(const backend::Event& event, TimePoint now) noexcept;
    bool confirmed_neutral() const noexcept;
    bool coherent_snapshot() const noexcept;
    bool tolerate_pending_safe(TimePoint now) const noexcept;
    void sample_telemetry() noexcept;
    bool enqueue(protocol::Message message) noexcept;
    void status(bool activation = false) noexcept;

    std::unique_ptr<backend::VehicleHardwareInterface> backend_;
    std::chrono::milliseconds safe_grace_{0};
    std::optional<TimePoint> startup_deadline_;
    bool trace_drive_ = false;
    const DiagnosticOutput* diagnostics_ = nullptr;
    std::optional<TimePoint> safe_unresolved_since_; // oldest unresolved SAFE; never restarted by newer fences
    VehicleSafety safety_{false};
    std::optional<VehicleSafety::BackendCommand> candidate_;
    std::optional<VehicleSafety::BackendCommand> active_;
    std::optional<TimePoint> telemetry_deadline_;
    std::optional<protocol::Telemetry> telemetry_;
    TelemetrySequence telemetry_sequence_;
    bool telemetry_started_session_ = false;
    bool telemetry_deferred_for_safe_ = false;
    std::optional<protocol::VehicleStatus> last_status_;
    std::optional<backend::FaultCode> last_fault_;
    std::array<protocol::Message, 16> events_{};
    std::size_t head_ = 0, count_ = 0;
    std::uint64_t connection_ = 0;
    std::uint64_t fence_ = 0, confirmed_fence_ = 0, retired_epoch_ = 0;
    bool authenticated_ = false, ready_ = false, faulted_ = false, failed_ = false;
    bool shutting_down_ = false, shutdown_ = false;
    bool fault_safe_pending_ = false;
};
} // namespace vctl::vehicle
