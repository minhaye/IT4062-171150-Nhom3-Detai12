#pragma once

#include "vehicle/agent_network.hpp"
#include "backends/vehicle_hardware_interface.hpp"

#include <array>
#include <memory>

namespace vctl::vehicle {

// One process-lifetime core and exclusively owned backend incarnation. Construct
// before AgentNetwork, destroy after it. No backend replacement/callback API.
// No production backend/factory or production executable is supplied by I-03B.
class AgentApplication final : public NetworkApplication {
public:
    explicit AgentApplication(std::unique_ptr<backend::VehicleHardwareInterface> backend);
    ~AgentApplication() override;
    AgentApplication(const AgentApplication&) = delete;
    AgentApplication& operator=(const AgentApplication&) = delete;

    void network_event(const NetworkEvent& event) noexcept override;
    bool dispatch(const protocol::Message& message) noexcept override;
    void check_time() noexcept override;
    void service() noexcept override;
    std::optional<TimePoint> next_deadline() const noexcept override;
    std::optional<protocol::Message> take_required() noexcept override;
    bool healthy() const noexcept override { return !failed_; }

    const VehicleSafety& safety() const noexcept { return safety_; }
    std::optional<backend::FaultCode> last_fault() const noexcept { return last_fault_; }
    std::size_t queued_events() const noexcept { return count_; }

private:
    void request_safe(backend::SafeCause cause, TimePoint now) noexcept;
    void fault(backend::FaultCode code, TimePoint now) noexcept;
    void tick(TimePoint now) noexcept;
    void turn() noexcept;
    void event(const backend::Event& event, TimePoint now) noexcept;
    bool confirmed_neutral() const noexcept;
    bool enqueue(protocol::Message message) noexcept;
    void status(bool activation = false) noexcept;

    std::unique_ptr<backend::VehicleHardwareInterface> backend_;
    VehicleSafety safety_{false};
    std::optional<VehicleSafety::BackendCommand> candidate_;
    std::optional<VehicleSafety::BackendCommand> active_;
    std::optional<TimePoint> freshness_deadline_;
    std::optional<protocol::VehicleStatus> last_status_;
    std::optional<backend::FaultCode> last_fault_;
    std::array<protocol::Message, 16> events_{};
    std::size_t head_ = 0, count_ = 0;
    std::uint64_t connection_ = 0;
    std::uint64_t fence_ = 0, confirmed_fence_ = 0, retired_epoch_ = 0;
    bool authenticated_ = false, ready_ = false, faulted_ = false, failed_ = false;
};
} // namespace vctl::vehicle
