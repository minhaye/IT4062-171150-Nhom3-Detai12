#pragma once

#include "backends/vehicle_hardware_interface.hpp"

#include <array>

namespace vctl::backend {
// In-process logical setpoints only. Called exclusively by the Agent owner thread;
// no network, physics, callbacks, allocation, device I/O or independent arm latch.
class SimulatedBackend final : public VehicleHardwareInterface {
public:
    SimulatedBackend() noexcept = default;
    ~SimulatedBackend() override;
    SimulatedBackend(const SimulatedBackend&) = delete;
    SimulatedBackend& operator=(const SimulatedBackend&) = delete;

    void initialize(TimePoint now) noexcept override;
    SubmitResult submit_control(const Command& command, TimePoint now) noexcept override;
    void request_safe(SafeRequest request, TimePoint now) noexcept override;
    void service(TimePoint now) noexcept override;
    std::optional<Event> take_event() noexcept override;
    Snapshot snapshot() const noexcept override { return state_; }
    std::optional<TimePoint> next_deadline() const noexcept override;
    void shutdown(TimePoint now) noexcept override;

    // Nguồn lỗi cho một mô hình thiết bị ghép bên ngoài (vd. va chạm của SpatialBackend). Đi đúng đường lỗi
    // của backend: neutralize, ready=false, safe_pending=true, phát Fault theo thứ tự FIFO. Không đổi hành vi nào
    // khác của HW01; chỉ có tác dụng sau initialize() và trước shutdown().
    void raise_fault(FaultCode code) noexcept { if (initialized_ && !stopped_) fault(code); }

private:
    void neutralize() noexcept;
    void fault(FaultCode code) noexcept;
    bool capacity(std::size_t needed) noexcept;
    void emit(Event event) noexcept; // caller reserves capacity before state change

    Snapshot state_{};
    std::optional<Command> in_flight_, pending_;
    std::array<Event, 16> events_{};
    std::size_t head_ = 0, count_ = 0;
    std::optional<Fault> fault_event_; // reserved overflow fence; ordinary faults use FIFO
    std::optional<SafeRequest> latest_safe_;
    TimePoint wake_{};
    bool initialized_ = false, stopped_ = false;
    bool announced_ = false, fault_reported_ = false;
};
} // namespace vctl::backend
