#pragma once
// HW01 test-only instrument, adapted from the verified HW01-A prototype.
// Models setpoint/event knowledge, not physics, electronics or a real adapter.
#include "backends/vehicle_hardware_interface.hpp"
#include <array>

namespace hw01 {
using namespace vctl;
using namespace std::chrono_literals;

class AsynchronousBackend final : public backend::VehicleHardwareInterface {
public:
    backend::Snapshot state;
    std::optional<backend::Snapshot> stale_snapshot;
    std::optional<backend::Command> pending, last_submitted;
    std::optional<backend::TimePoint> last_submission_clock;
    void (*on_snapshot)() noexcept = nullptr;
    std::optional<backend::SafeRequest> safe;
    std::optional<backend::TimePoint> accept_at, safe_at, acceptance_expiry, safe_expiry, knowledge_expiry;
    std::chrono::milliseconds acceptance_delay{0}, safe_delay{0};
    std::optional<std::chrono::milliseconds> acceptance_budget, safe_budget;
    bool link = true, reject = false, lose_acceptance = false, lose_safe = false;
    bool unknown_on_submit = false, stopped = false, safe_timeout_reported = false;
    unsigned submissions = 0, services = 0, shutdowns = 0, stale_drops = 0, duplicate_drops = 0;
    std::uint64_t session = 1;
    std::optional<backend::Fault> reserved_fault;

    void initialize(backend::TimePoint) noexcept override {}
    backend::SubmitResult submit_control(const backend::Command& c, backend::TimePoint t) noexcept override {
        if (stopped || !link || !state.ready || state.safe_pending) return backend::SubmitResult::NotReady;
        if (state.faulted || reject) return backend::SubmitResult::Faulted;
        if (c.sequence == 0 || c.epoch == 0 || c.throttle < -100 || c.throttle > 100 ||
            c.steering < -100 || c.steering > 100) return backend::SubmitResult::InvalidCommand;
        if (pending) return backend::SubmitResult::NotReady;
        pending = c; last_submitted = c; ++submissions;
        last_submission_clock = backend::Clock::now();
        if (unknown_on_submit) state.applied_known = false;
        accept_at = t + acceptance_delay;
        if (acceptance_budget) acceptance_expiry = t + *acceptance_budget;
        return backend::SubmitResult::Queued;
    }
    void request_safe(backend::SafeRequest r, backend::TimePoint t) noexcept override {
        if (stopped || (safe && r.request_id <= safe->request_id)) return;
        const bool unresolved = state.safe_pending && safe.has_value();
        safe = r; pending.reset(); accept_at.reset(); acceptance_expiry.reset();
        state.safe_pending = true;
        // Replacing the fence does not restart the first unresolved operation.
        if (!unresolved) {
            safe_at = t + safe_delay;
            safe_expiry = safe_budget ? std::optional<backend::TimePoint>{t + *safe_budget} : std::nullopt;
            safe_timeout_reported = false;
        }
        if (r.cause == backend::SafeCause::BackendFault) {
            state.faulted = true; state.ready = false;
        }
    }
    void emit(backend::Event e) noexcept {
        if (reserved_fault) return; // quarantine until the explicit overflow is consumed
        if (count == events.size()) {
            count = head = 0; state.ready = false; state.faulted = true;
            state.applied_known = false; pending.reset(); accept_at.reset(); acceptance_expiry.reset();
            reserved_fault = backend::Fault{backend::FaultCode::EventOverflow};
            return;
        }
        events[(head + count++) % events.size()] = e;
    }
    void acceptance(const backend::Command& c, bool activate, bool notify = true) noexcept {
        if (activate) {
            state.active_control = backend::Token{c.sequence, c.epoch};
            state.throttle = c.throttle; state.steering = c.steering; state.applied_known = true;
        }
        if (notify) emit(backend::Accepted{{c.sequence, c.epoch}, c.throttle, c.steering});
    }
    void device_event(std::uint64_t generation, backend::Event e) noexcept {
        if (generation != session) { ++stale_drops; return; }
        if (const auto* a = std::get_if<backend::Accepted>(&e)) {
            // Test adapter normalization: only the current issued request can
            // commit. Duplicates/reordering never mutate current target truth.
            if (!pending || pending->sequence != a->token.sequence || pending->epoch != a->token.epoch) {
                ++duplicate_drops; return;
            }
        }
        emit(e);
    }
    void outage() noexcept {
        link = false; state.ready = false; state.faulted = true; state.applied_known = false;
        pending.reset(); accept_at.reset(); acceptance_expiry.reset();
        emit(backend::Fault{backend::FaultCode::LinkLost});
    }
    void restart() noexcept { ++session; outage(); }
    void recover() noexcept {
        if (!link || state.safe_pending || !state.applied_known || state.active_control) return;
        state.ready = true; state.faulted = false; emit(backend::Recovered{});
    }
    void service(backend::TimePoint t) noexcept override {
        if (stopped) return;
        ++services;
        if (knowledge_expiry && t >= *knowledge_expiry) {
            knowledge_expiry.reset(); outage(); return;
        }
        if (pending && acceptance_expiry && t >= *acceptance_expiry) {
            pending.reset(); accept_at.reset(); acceptance_expiry.reset();
            state.ready = false; state.faulted = true; state.applied_known = false;
            emit(backend::Fault{backend::FaultCode::AcceptanceTimeout}); return;
        }
        if (state.safe_pending && safe_expiry && t >= *safe_expiry && !safe_timeout_reported) {
            safe_timeout_reported = true; state.ready = false; state.faulted = true;
            state.applied_known = false; safe_at.reset();
            emit(backend::Fault{backend::FaultCode::SafeTimeout}); return;
        }
        if (!link || safe_timeout_reported) return;
        if (state.safe_pending && safe && safe_at && t >= *safe_at) {
            state.applied_known = true; state.active_control.reset();
            state.throttle = state.steering = 0;
            state.safe_pending = false; state.last_safe_request_id = safe->request_id;
            safe_at.reset(); safe_expiry.reset();
            if (!lose_safe) emit(backend::SafeApplied{safe->request_id});
            if (!announced && !state.faulted) { announced = true; state.ready = true; emit(backend::Ready{}); }
            return;
        }
        if (pending && accept_at && t >= *accept_at) {
            const auto c = *pending; pending.reset(); accept_at.reset(); acceptance_expiry.reset();
            acceptance(c, true, !lose_acceptance);
        }
    }
    std::optional<backend::Event> take_event() noexcept override {
        if (reserved_fault) { const auto e = reserved_fault; reserved_fault.reset(); return e; }
        if (!count || stopped) return std::nullopt;
        const auto e = events[head]; head = (head + 1) % events.size(); --count; return e;
    }
    backend::Snapshot snapshot() const noexcept override {
        if (on_snapshot) on_snapshot();
        if (stale_snapshot) return *stale_snapshot; // explicit dishonest-contract probe
        auto value = state;
        if (knowledge_expiry && backend::Clock::now() >= *knowledge_expiry) {
            value.applied_known = false; value.ready = false;
        }
        return value;
    }
    std::optional<backend::TimePoint> next_deadline() const noexcept override {
        if (stopped) return std::nullopt;
        if (count || reserved_fault) return backend::Clock::now();
        std::optional<backend::TimePoint> result;
        const auto add = [&](std::optional<backend::TimePoint> t) {
            if (t && (!result || *t < *result)) result = t;
        };
        if (link && !safe_timeout_reported) { add(accept_at); add(safe_at); }
        add(acceptance_expiry); add(knowledge_expiry);
        if (!safe_timeout_reported) add(safe_expiry);
        return result;
    }
    void shutdown(backend::TimePoint) noexcept override {
        if (stopped) return;
        stopped = true; ++shutdowns; state.ready = false; pending.reset();
        accept_at.reset(); safe_at.reset(); acceptance_expiry.reset(); safe_expiry.reset(); knowledge_expiry.reset();
        count = head = 0; reserved_fault.reset();
    }
private:
    std::array<backend::Event, 16> events{};
    std::size_t head = 0, count = 0;
    bool announced = false;
};
} // namespace hw01
