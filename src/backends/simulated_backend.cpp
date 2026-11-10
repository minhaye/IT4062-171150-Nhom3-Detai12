#include "backends/simulated_backend.hpp"

namespace vctl::backend {
namespace {
bool normalized(std::int16_t value) noexcept { return value >= -100 && value <= 100; }
}

SimulatedBackend::~SimulatedBackend() { shutdown(TimePoint{}); }

void SimulatedBackend::initialize(TimePoint now) noexcept {
    if (initialized_ || stopped_) return;
    initialized_ = true;
    wake_ = now;
    // Zero numeric defaults are not confirmation. Wait for the Agent startup fence.
}

SubmitResult SimulatedBackend::submit_control(const Command& command, TimePoint now) noexcept {
    if (stopped_ || !initialized_) return SubmitResult::NotReady;
    if (state_.faulted) return SubmitResult::Faulted;
    if (!state_.ready || state_.safe_pending) return SubmitResult::NotReady;
    if (command.sequence == 0 || command.epoch == 0 || !normalized(command.throttle) ||
        !normalized(command.steering)) return SubmitResult::InvalidCommand;
    // The first admitted command has its own turn; only unsent latest pending is
    // replaceable. No token/axes rewriting or Controller sequence policy here.
    if (!in_flight_) in_flight_ = command;
    else pending_ = command;
    wake_ = now;
    return SubmitResult::Queued;
}

void SimulatedBackend::neutralize() noexcept {
    in_flight_.reset(); pending_.reset();
    state_.active_control.reset();
    state_.throttle = state_.steering = 0;
    state_.applied_known = true; // actual logical assignment, not a device ACK
}

void SimulatedBackend::fault(FaultCode code) noexcept {
    neutralize();
    state_.ready = false; state_.safe_pending = true;
    if (!state_.faulted || code == FaultCode::EventOverflow) {
        state_.faulted = true;
        fault_reported_ = false;
        if (code == FaultCode::EventOverflow || count_ == events_.size()) {
            head_ = count_ = 0;
            fault_event_ = Fault{FaultCode::EventOverflow};
        } else {
            emit(Fault{code}); // retain earlier notifications' causal FIFO order
        }
    }
}

void SimulatedBackend::request_safe(SafeRequest request, TimePoint now) noexcept {
    if (!initialized_ || stopped_) return;
    // Agent IDs never wrap. An obsolete/duplicate request cannot replace the
    // latest identity or cancel work belonging to a newer fence.
    if (request.request_id == 0 || (latest_safe_ && request.request_id <= latest_safe_->request_id)) return;
    latest_safe_ = request;
    wake_ = now;
    neutralize(); // immediate SAFE effect; event confirmation is still pending
    state_.safe_pending = true;
    if (request.cause == SafeCause::BackendFault) fault(FaultCode::DeviceFault);
}

bool SimulatedBackend::capacity(std::size_t needed) noexcept {
    if (needed <= events_.size() - count_) return true;
    // Explicit overflow fault fence: invalidate undelivered notifications rather
    // than silently losing a required event and continuing normal acceptance.
    head_ = count_ = 0;
    fault(FaultCode::EventOverflow);
    return false;
}

void SimulatedBackend::emit(Event event) noexcept {
    events_[(head_ + count_) % events_.size()] = event;
    ++count_;
}

void SimulatedBackend::service(TimePoint now) noexcept {
    if (!initialized_ || stopped_) return;
    wake_ = now;
    if (state_.faulted && !fault_reported_) return; // observe fault before SAFE/recovery
    if (state_.safe_pending) {
        if (!latest_safe_) return;
        const bool ready = !announced_ && !state_.faulted;
        if (!capacity(ready ? 2 : 1)) return;
        neutralize();
        state_.safe_pending = false;
        state_.last_safe_request_id = latest_safe_->request_id;
        emit(SafeApplied{latest_safe_->request_id});
        if (ready) {
            state_.ready = true; announced_ = true;
            emit(Ready{}); // always after the startup SafeApplied
        }
        return;
    }
    if (state_.faulted) {
        // A separate turn after fault/SAFE delivery verifies the entire logical
        // recovery condition. There is no external device/link to reopen.
        if (!fault_reported_ || count_ != 0 || !latest_safe_ || !state_.applied_known ||
            state_.active_control || state_.throttle != 0 || state_.steering != 0 ||
            state_.last_safe_request_id != latest_safe_->request_id) return;
        if (!capacity(1)) return;
        state_.faulted = false; state_.ready = true; announced_ = true;
        emit(Recovered{});
        return; // never release normal work on recovery
    }
    if (!in_flight_) return;
    if (!capacity(1)) return; // reserve required acceptance BEFORE changing truth
    const auto command = *in_flight_;
    in_flight_ = pending_; pending_.reset(); // at most one acceptance this turn
    state_.active_control = Token{command.sequence, command.epoch};
    state_.throttle = command.throttle; state_.steering = command.steering;
    state_.applied_known = true;
    emit(Accepted{{command.sequence, command.epoch}, command.throttle, command.steering});
}

std::optional<Event> SimulatedBackend::take_event() noexcept {
    if (stopped_) return std::nullopt;
    if (fault_event_) {
        const auto event = *fault_event_;
        fault_event_.reset(); fault_reported_ = true;
        return event;
    }
    if (count_ == 0) return std::nullopt;
    const auto event = events_[head_];
    head_ = (head_ + 1) % events_.size(); --count_;
    if (std::holds_alternative<Fault>(event)) fault_reported_ = true;
    return event;
}

std::optional<TimePoint> SimulatedBackend::next_deadline() const noexcept {
    if (stopped_ || !initialized_) return std::nullopt;
    if (fault_event_ || count_ != 0 || in_flight_ ||
        (latest_safe_ && (state_.safe_pending || state_.faulted))) return wake_;
    return std::nullopt;
}

void SimulatedBackend::shutdown(TimePoint) noexcept {
    if (stopped_) return;
    stopped_ = true;
    neutralize();
    state_.ready = false;
    state_.safe_pending = true; // shutdown itself does not deliver a new confirmation
    // Preserve the last genuinely confirmed fence; shutdown is not SafeApplied.
    head_ = count_ = 0;
    fault_event_.reset();
}
} // namespace vctl::backend
