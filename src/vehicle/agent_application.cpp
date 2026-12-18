#include "vehicle/agent_application.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace vctl::vehicle {
namespace {
using Clock = VehicleSafety::Clock;
bool same(backend::Token token, const backend::Command& command) noexcept {
    return token.sequence == command.sequence && token.epoch == command.epoch;
}
} // namespace

AgentApplication::AgentApplication(std::unique_ptr<backend::VehicleHardwareInterface> backend,
                                   std::chrono::milliseconds safe_confirmation_grace,
                                   std::chrono::milliseconds startup_timeout, bool trace_drive,
                                   const DiagnosticOutput* diagnostics)
    : backend_(std::move(backend)), safe_grace_(safe_confirmation_grace),
      trace_drive_(trace_drive), diagnostics_(diagnostics) {
    if (!backend_) throw std::invalid_argument("Agent requires an owned backend");
    const auto now = Clock::now();
    if (startup_timeout.count() > 0) startup_deadline_ = now + startup_timeout;
    backend_->initialize(now);
    request_safe(backend::SafeCause::Startup, now);
    turn();
}

AgentApplication::~AgentApplication() {
    if (!shutdown_) {
        begin_shutdown();
        turn(); // bounded fallback; runtime normally drives the shutdown deadline
        finish_shutdown();
    }
}

void AgentApplication::begin_shutdown() noexcept {
    if (shutting_down_ || shutdown_) return;
    shutting_down_ = true;
    authenticated_ = false; head_ = count_ = 0;
    telemetry_deadline_.reset();
    safety_.transport_lost();
    request_safe(backend::SafeCause::Shutdown, Clock::now());
}

void AgentApplication::finish_shutdown() noexcept {
    if (shutdown_) return;
    backend_->shutdown(Clock::now());
    shutdown_ = true;
}

void AgentApplication::request_safe(backend::SafeCause cause, TimePoint now) noexcept {
    if (candidate_) retired_epoch_ = std::max(retired_epoch_, candidate_->epoch);
    if (active_) retired_epoch_ = std::max(retired_epoch_, active_->epoch);
    candidate_.reset(); active_.reset();
    safety_.set_backend_ready(false); // arming gate, not backend health
    telemetry_.reset();
    confirmed_fence_ = 0;
    if (!safe_unresolved_since_) safe_unresolved_since_ = now;   // the oldest unresolved SAFE keeps its deadline
    if (fence_ == std::numeric_limits<std::uint64_t>::max()) {
        // Never wrap a fence; inhibit further network/application work.
        failed_ = true;
        safety_.backend_fault();
        finish_shutdown();
        return;
    }
    backend_->request_safe({++fence_, cause}, now);
}

void AgentApplication::fault(backend::FaultCode code, TimePoint now) noexcept {
    startup_deadline_.reset();
    last_fault_ = code;
    faulted_ = true; ready_ = false;
    safety_.backend_fault();
    safety_.set_backend_ready(false); // fault first preserves BACKEND_FAULT reason
    // Keep the first unresolved fault attempt; repeated notifications must not
    // perpetually allocate a new fence or postpone backend SAFE progress.
    if (confirmed_fence_ == fence_ || !fault_safe_pending_) {
        fault_safe_pending_ = true;
        request_safe(backend::SafeCause::BackendFault, now);
    }
    status();
}

bool AgentApplication::enqueue(protocol::Message message) noexcept {
    if (failed_) return false;
    if (count_ == events_.size()) {
        failed_ = true;
        safety_.transport_lost();
        request_safe(backend::SafeCause::TransportLost, Clock::now());
        return false;
    }
    events_[(head_ + count_) % events_.size()] = std::move(message);
    ++count_;
    return true;
}

std::optional<protocol::Message> AgentApplication::take_required() noexcept {
    if (!authenticated_ || failed_ || count_ == 0) return std::nullopt;
    auto message = events_[head_];
    head_ = (head_ + 1) % events_.size(); --count_;
    return message;
}

void AgentApplication::status(bool activation) noexcept {
    if (!authenticated_ || !safety_.peer_active() || failed_) return;
    const auto current = safety_.status();
    if (activation || !last_status_ || last_status_->control_mode != current.control_mode ||
        last_status_->reason != current.reason) {
        if (enqueue(current)) last_status_ = current;
    }
}

void AgentApplication::tick(TimePoint now) noexcept {
    if (safety_.tick(now)) {
        if (trace_drive_) DiagnosticOutput::report(diagnostics_, "[agent] VCTL freshness expired (250 ms); requesting STOP\n");
        request_safe(backend::SafeCause::ControlTimeout, now);
        status();
    }
}

void AgentApplication::check_time() noexcept { tick(Clock::now()); }

std::optional<AgentApplication::TimePoint> AgentApplication::next_deadline() const noexcept {
    auto next = backend_->next_deadline();
    const auto freshness = safety_.control_deadline();
    if (freshness && (!next || *freshness < *next)) next = freshness;
    if (telemetry_deadline_ && !failed_) {
        const auto deadline = telemetry_deferred_for_safe_ && safe_unresolved_since_
            ? *safe_unresolved_since_ + safe_grace_ : *telemetry_deadline_;
        if (!next || deadline < *next) next = deadline;
    }
    return next;
}

bool AgentApplication::confirmed_neutral() const noexcept {
    const auto s = backend_->snapshot();
    return shutdown_safe() && s.ready && !s.faulted;
}

bool AgentApplication::shutdown_safe() const noexcept {
    const auto s = backend_->snapshot();
    return fence_ != 0 && confirmed_fence_ == fence_ &&
           s.last_safe_request_id == fence_ && !s.safe_pending && s.applied_known &&
           !s.active_control && s.throttle == 0 && s.steering == 0;
}

bool AgentApplication::coherent_snapshot() const noexcept {
    const auto s = backend_->snapshot();
    if (!s.applied_known || s.safe_pending || confirmed_fence_ != fence_ ||
        s.last_safe_request_id != fence_) return false;
    if (!active_) return shutdown_safe();
    return s.ready && !s.faulted && s.active_control && same(*s.active_control, *active_) &&
        s.throttle == active_->throttle && s.steering == active_->steering &&
        safety_.last_applied_control_seq() == active_->sequence && safety_.status().control_mode == 1;
}

// Opt-in only (grace > 0). An honest, backend-owned SAFE confirmation that is still in flight is not an
// inconsistency: the sample is dropped (never encoded from unknown values) and retried on the next service
// turn, until the oldest unresolved SAFE exceeds the grace. A fault, a backend that claims readiness
// without a pending SAFE, or an expired grace take the unchanged HW01 path (fault, one bounded SAFE turn,
// then session retirement).
bool AgentApplication::tolerate_pending_safe(TimePoint now) const noexcept {
    if (safe_grace_.count() <= 0 || faulted_ || !safe_unresolved_since_ || confirmed_fence_ == fence_) return false;
    if (now - *safe_unresolved_since_ >= safe_grace_) return false;
    const auto s = backend_->snapshot();
    return ready_ && s.ready && !s.faulted && s.safe_pending && s.last_safe_request_id < fence_ &&
           s.throttle >= -100 && s.throttle <= 100 && s.steering >= -100 && s.steering <= 100 &&
           (!s.applied_known || s.active_control || (s.throttle == 0 && s.steering == 0));
}

void AgentApplication::telemetry_started(std::uint32_t sequence) noexcept {
    if (telemetry_ && telemetry_->telemetry_seq == sequence) {
        telemetry_started_session_ = true;
        telemetry_.reset();
    }
}

void AgentApplication::sample_telemetry() noexcept {
    if (!authenticated_ || !safety_.peer_active() || failed_ || !telemetry_deadline_ ||
        Clock::now() < *telemetry_deadline_) return;
    // service() already performed the one pre-sample bounded event turn.
    if (!coherent_snapshot()) {
        if (tolerate_pending_safe(Clock::now())) {
            telemetry_.reset();
            telemetry_deferred_for_safe_ = true;
            return;
        }
        if (!faulted_) fault(backend::FaultCode::InconsistentAcceptance, Clock::now());
        turn(); // only one additional bounded SAFE confirmation attempt
        if (!coherent_snapshot()) {
            telemetry_.reset(); failed_ = true;
            return; // network retires/fences, never encodes unknown defaults
        }
    }
    telemetry_deferred_for_safe_ = false;
    // Server requires the first RECEIVED sample to be 1. Until its first byte,
    // replace payload truth but reserve 1, even across Controller OFFLINE/SAFE.
    const auto sequence = telemetry_started_session_ ? telemetry_sequence_.next() :
        std::optional<std::uint32_t>{1};
    if (!sequence) { telemetry_.reset(); failed_ = true; return; }
    const auto s = backend_->snapshot();
    telemetry_ = protocol::Telemetry{*sequence, safety_.last_applied_control_seq(), s.throttle, s.steering};
    // Skip missed ticks arithmetically, never burst or loop over elapsed periods.
    constexpr auto period = std::chrono::milliseconds(100);
    const auto now = Clock::now();
    *telemetry_deadline_ += period * ((now - *telemetry_deadline_) / period + 1);
}

void AgentApplication::event(const backend::Event& value, TimePoint now) noexcept {
    tick(now); // expiry beats an acceptance, including exactly at 250 ms
    if (const auto* f = std::get_if<backend::Fault>(&value)) {
        fault(f->code, now);
    } else if (const auto* safe = std::get_if<backend::SafeApplied>(&value)) {
        if (safe->request_id != fence_) return;
        if (!faulted_ && (startup_deadline_ ? now >= *startup_deadline_ :
            safe_grace_.count() > 0 && safe_unresolved_since_ && now - *safe_unresolved_since_ >= safe_grace_)) {
            fault(backend::FaultCode::SafeTimeout, now);
            return;
        }
        startup_deadline_.reset();
        confirmed_fence_ = fence_;
        safe_unresolved_since_.reset();
    } else if (std::holds_alternative<backend::Ready>(value)) {
        if (!faulted_ && confirmed_neutral()) {
            ready_ = true; safety_.set_backend_ready(true);
        }
    } else if (std::holds_alternative<backend::Recovered>(value)) {
        if (confirmed_neutral()) {
            faulted_ = false; ready_ = true;
            fault_safe_pending_ = false;
            safety_.backend_recovered(); safety_.set_backend_ready(true);
        }
    } else if (const auto* accepted = std::get_if<backend::Accepted>(&value)) {
        // No replaceable backend object or externally delivered callbacks exist.
        // Events from retired episodes cannot update this process-lifetime core.
        const auto snapshot = backend_->snapshot();
        if (accepted->token.epoch <= retired_epoch_) {
            // A queued retired notification is harmless only if it no longer
            // describes the active setpoint. Newly active stale work is a fault,
            // not something epoch filtering can physically undo.
            if (snapshot.active_control && snapshot.active_control->sequence == accepted->token.sequence &&
                snapshot.active_control->epoch == accepted->token.epoch)
                fault(backend::FaultCode::InconsistentAcceptance, now);
            return;
        }
        if (!candidate_ || !same(accepted->token, *candidate_) ||
            accepted->throttle != candidate_->throttle || accepted->steering != candidate_->steering ||
            !snapshot.ready || snapshot.faulted || !snapshot.applied_known || snapshot.safe_pending ||
            confirmed_fence_ != fence_ || snapshot.last_safe_request_id != fence_ ||
            !snapshot.active_control || !same(*snapshot.active_control, *candidate_) ||
            snapshot.throttle != candidate_->throttle || snapshot.steering != candidate_->steering ||
            !safety_.backend_accepted(accepted->token.sequence, accepted->token.epoch, now)) {
            fault(backend::FaultCode::InconsistentAcceptance, now);
            return;
        }
        active_ = candidate_; candidate_.reset();
        status();
    }
}

void AgentApplication::turn() noexcept {
    tick(Clock::now());
    backend_->service(Clock::now());
    // At most 16 regular events plus the contract's reserved latched Fault slot.
    unsigned regular = 0;
    for (unsigned i = 0; i < 17; ++i) {
        const auto value = backend_->take_event();
        if (!value) break;
        if (!std::holds_alternative<backend::Fault>(*value) && ++regular > 16) {
            fault(backend::FaultCode::EventOverflow, Clock::now());
            break;
        }
        event(*value, Clock::now());
    }
    tick(Clock::now());
    const auto snapshot = backend_->snapshot();
    const bool owned_pending = candidate_.has_value() || confirmed_fence_ != fence_;
    if (!coherent_snapshot()) telemetry_.reset();
    if (ready_ && !faulted_ && (!snapshot.ready || snapshot.faulted ||
        (!snapshot.applied_known && !owned_pending)))
        fault(backend::FaultCode::DeviceFault, Clock::now());
    if (ready_ && !faulted_ && confirmed_neutral()) safety_.set_backend_ready(true);
    // Never release ordinary work while knowledge is unresolved. Processing and
    // submission remain bounded: one promotion, no service/ACK-wait loop here.
    if (!candidate_ && !failed_ && !shutting_down_ && ready_ && !faulted_ &&
        coherent_snapshot()) {
        const auto promotion_time = Clock::now();
        tick(promotion_time); // propagate newly crossed expiry before core release
        if (const auto command = safety_.release_latest(promotion_time))
            submit(*command, promotion_time);
    }
    tick(Clock::now()); // callbacks cannot be preempted; enforce expiry on return
    status();
}

void AgentApplication::submit(const VehicleSafety::BackendCommand& command, TimePoint now) noexcept {
    candidate_ = command;
    if (backend_->submit_control(command, now) != backend::SubmitResult::Queued)
        fault(backend::FaultCode::InconsistentAcceptance, now);
}

void AgentApplication::service() noexcept {
    if (shutdown_) return;
    turn();
    if (!shutting_down_) sample_telemetry();
    tick(Clock::now()); // sampling/snapshot callbacks can also cross freshness
}

void AgentApplication::network_event(const NetworkEvent& value) noexcept {
    const auto now = Clock::now();
    if (value.kind == NetworkEventKind::Connected) {
        connection_ = value.connection;
        head_ = count_ = 0; failed_ = false; authenticated_ = false;
        last_status_.reset();
    } else if (value.kind == NetworkEventKind::Authenticated && value.connection == connection_) {
        authenticated_ = true; // never arm or emit an initial status
        telemetry_sequence_ = TelemetrySequence{1};
        telemetry_started_session_ = false;
        telemetry_deferred_for_safe_ = false;
        telemetry_.reset(); telemetry_deadline_.reset();
    } else if (value.kind == NetworkEventKind::Disconnected) {
        authenticated_ = false; head_ = count_ = 0; last_status_.reset();
        telemetry_.reset(); telemetry_deadline_.reset();
        safety_.transport_lost();
        request_safe(backend::SafeCause::TransportLost, now);
    } else if (value.kind == NetworkEventKind::PeerStatus && value.connection == connection_) {
        if (value.code == 0) {
            safety_.peer_offline();
            request_safe(backend::SafeCause::PeerOffline, now);
            last_status_.reset();
            telemetry_deadline_.reset();
        } else if (!safety_.peer_active()) {
            safety_.peer_online();
            request_safe(backend::SafeCause::SessionChange, now);
            telemetry_deferred_for_safe_ = false;
            telemetry_deadline_ = now + std::chrono::milliseconds(100);
            status(true);
        }
    }
}

bool AgentApplication::dispatch(const protocol::Message& message) noexcept {
    if (!authenticated_ || failed_) return false;
    // STOP wins over servicing pending normal acceptances from the old episode.
    if (const auto* stop = std::get_if<protocol::Stop>(&message)) {
        if (!(stop->command_seq == 0 && stop->reason == 2) && !safety_.peer_active()) return false;
        if (!safety_.stop(*stop)) return false;
        request_safe(backend::SafeCause::Stop, Clock::now());
        status();
        return !failed_;
    }
    turn();
    const auto now = Clock::now();
    tick(now);
    if (!safety_.peer_active() || failed_) return false;
    if (const auto* control = std::get_if<protocol::ControlState>(&message)) {
        const auto decision = safety_.control(*control, now);
        if (trace_drive_) DiagnosticOutput::report(diagnostics_, "[agent] VCTL seq=%u axes=%d,%d receipt=%d submit=%d armed=%d\n",
                                      control->control_seq, control->throttle, control->steering,
                                      int(decision.receipt), int(decision.command.has_value()), int(safety_.armed()));
        if (!decision.receipt) return false;
        // Required receipt admission precedes any submit/service/acceptance.
        if (!enqueue(protocol::ControlReceived{control->control_seq})) return false;
        if (decision.command) {
            submit(*decision.command, now);
        }
        turn(); // mandatory bounded per-frame progress, even within one feed()
        return !failed_;
    }
    if (const auto* unstop = std::get_if<protocol::Unstop>(&message)) {
        if (unstop->command_seq == 0) return false;
        // Gate only a possible new arm transition; core owns all sequence/result
        // decisions. Initial unready and already-armed negatives stay unchanged.
        if (!safety_.armed())
            safety_.set_backend_ready(ready_ && !faulted_ && confirmed_neutral());
        const auto result = safety_.unstop(*unstop, now); // exactly once
        if (!enqueue(protocol::UnstopResult{unstop->command_seq, static_cast<std::uint8_t>(result)}))
            return false;
        status();
        return !failed_;
    }
    return false;
}
} // namespace vctl::vehicle
