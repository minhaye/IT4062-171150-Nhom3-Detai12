#pragma once

// Deterministic TEST-ONLY backend. Not a production simulator, physics model or
// hardware adapter. No VCTL/auth/safety state machine lives here.
#include "backends/vehicle_hardware_interface.hpp"

#include <array>

namespace vctl::test {
class FakeVehicleBackend final : public backend::VehicleHardwareInterface {
public:
    bool confirm_safe = true, accept_controls = true, become_ready = true;
    bool safe_event_without_snapshot = false;
    bool safe_restores_known = true;
    struct Lifetime { unsigned initialized = 0, shutdown = 0, destroyed = 0; bool shutdown_neutral = false; };
    Lifetime* lifetime = nullptr; // optional externally owned test evidence
    bool recover_requested = false, initialized = false, stopped = false;
    unsigned services = 0, submissions = 0, safe_requests = 0;
    unsigned takes = 0;
    std::array<backend::Command, 256> commands{};
    std::array<backend::SafeRequest, 1024> safes{};
    std::optional<backend::SubmitResult> submit_result;
    void (*on_submit)(void*) noexcept = nullptr;
    void* submit_context = nullptr;

    ~FakeVehicleBackend() override { if (lifetime) ++lifetime->destroyed; }
    void initialize(backend::TimePoint) noexcept override {
        initialized = true; if (lifetime) ++lifetime->initialized;
    }
    backend::SubmitResult submit_control(const backend::Command& command,
                                         backend::TimePoint) noexcept override {
        if (on_submit) on_submit(submit_context);
        if (submit_result) return *submit_result;
        if (snapshot_.faulted) return backend::SubmitResult::Faulted;
        if (!snapshot_.ready || snapshot_.safe_pending) return backend::SubmitResult::NotReady;
        if (submissions == commands.size()) return backend::SubmitResult::InvalidCommand;
        commands[submissions++] = command;
        pending_ = command;
        return backend::SubmitResult::Queued;
    }
    void request_safe(backend::SafeRequest request, backend::TimePoint) noexcept override {
        if (safe_requests < safes.size()) safes[safe_requests] = request;
        ++safe_requests;
        pending_.reset(); latest_ = request.request_id;
        snapshot_.active_control.reset();
        snapshot_.throttle = snapshot_.steering = 0;
        snapshot_.applied_known = safe_restores_known; snapshot_.safe_pending = true;
        if (request.cause == backend::SafeCause::BackendFault) {
            snapshot_.faulted = true; snapshot_.ready = false;
        }
    }
    void service(backend::TimePoint) noexcept override {
        ++services;
        if (stopped) return;
        if (safe_event_without_snapshot && snapshot_.safe_pending)
            emit(backend::SafeApplied{latest_});
        if (confirm_safe && safe_restores_known && snapshot_.safe_pending) {
            snapshot_.safe_pending = false;
            snapshot_.last_safe_request_id = latest_;
            emit(backend::SafeApplied{latest_});
            if (!announced_ && become_ready && !snapshot_.faulted) {
                snapshot_.ready = true; announced_ = true; emit(backend::Ready{});
            }
        }
        if (recover_requested && !snapshot_.safe_pending) {
            recover_requested = false;
            snapshot_.faulted = false; snapshot_.ready = true;
            emit(backend::Recovered{});
        }
        if (accept_controls && pending_ && !snapshot_.safe_pending && !snapshot_.faulted) {
            const auto command = *pending_; pending_.reset(); accept(command);
        }
    }
    // Test injections are owned values; a genuine acceptance updates truth first.
    void accept(const backend::Command& command) noexcept {
        snapshot_.active_control = backend::Token{command.sequence, command.epoch};
        snapshot_.throttle = command.throttle; snapshot_.steering = command.steering;
        snapshot_.applied_known = true;
        emit(backend::Accepted{{command.sequence, command.epoch}, command.throttle, command.steering});
    }
    void emit(backend::Event event) noexcept {
        if (count_ == events_.size()) {
            overflow_ = true; snapshot_.faulted = true; snapshot_.ready = false;
            pending_.reset(); return;
        }
        events_[(head_ + count_) % events_.size()] = event; ++count_;
    }
    void device_fault(backend::FaultCode code = backend::FaultCode::LinkLost) noexcept {
        snapshot_.faulted = true; snapshot_.ready = false;
        emit(backend::Fault{code});
    }
    void lose_known_state() noexcept { snapshot_.applied_known = false; }
    void lose_readiness() noexcept { snapshot_.ready = false; }
    std::optional<backend::Event> take_event() noexcept override {
        ++takes;
        if (overflow_) { overflow_ = false; return backend::Fault{backend::FaultCode::EventOverflow}; }
        if (count_ == 0) return std::nullopt;
        const auto event = events_[head_]; head_ = (head_ + 1) % events_.size(); --count_;
        return event;
    }
    backend::Snapshot snapshot() const noexcept override { return snapshot_; }
    // Injection fixtures poll explicitly; live harness caps each turn at 10 ms.
    std::optional<backend::TimePoint> next_deadline() const noexcept override { return std::nullopt; }
    void shutdown(backend::TimePoint) noexcept override {
        if (stopped) return;
        if (lifetime) {
            ++lifetime->shutdown;
            lifetime->shutdown_neutral = snapshot_.applied_known && !snapshot_.safe_pending &&
                !snapshot_.active_control && snapshot_.throttle == 0 && snapshot_.steering == 0;
        }
        stopped = true; pending_.reset(); head_ = count_ = 0;
        snapshot_.ready = false;
    }
    std::uint64_t latest_fence() const noexcept { return latest_; }
private:
    backend::Snapshot snapshot_{};
    std::optional<backend::Command> pending_;
    std::array<backend::Event, 16> events_{};
    std::size_t head_ = 0, count_ = 0;
    std::uint64_t latest_ = 0;
    bool announced_ = false, overflow_ = false;
};
} // namespace vctl::test
