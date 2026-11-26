// Reuse the maintained production-runtime fixture and linker-only clock/I/O
// seams, following the existing B02 include-and-rename test pattern.
// Original I-03D assertions still execute through their separate test target.
#define VCTL_BACKEND_FIXTURE_ONLY
#include "test_simulated_backend.cpp"
#undef VCTL_BACKEND_FIXTURE_ONLY

namespace {
void arm_compatibility(ProductionRuntime& f) {
    f.activate();
    f.input(protocol::Unstop{1}); f.expect({protocol::UnstopResult{1, 0}});
    check(f.app().safety().armed(), "deliberate arm");
}

void delayed_acceptance_boundaries() {
    for (const int delay : {40, 50}) {
        ProductionRuntime f; arm_compatibility(f);
        f.backend->acceptance_delay = std::chrono::milliseconds(delay);
        f.input(protocol::ControlState{2, 50, -10});
        f.expect({protocol::ControlReceived{2}});
        check(f.app().safety().last_applied_control_seq() == 0 &&
              !f.backend->snapshot().active_control, "receipt/queue is not activation");
        ready = 0; f.runtime->step(1000); ready.reset();
        check(last_timeout == delay, "backend deadline caps actual runtime poll");
        now += std::chrono::milliseconds(delay - 1); f.idle();
        check(f.app().safety().last_applied_control_seq() == 0, "no early acceptance");
        now += 1ms;
        // Pre-dispatch service resolves the prior command at its due boundary.
        // Overlap itself is covered by the separate continuous-support gate.
        f.input(protocol::ControlState{3, 60, -20});
        f.expect({protocol::VehicleStatus{1, 3}, protocol::ControlReceived{3}});
        check(f.app().safety().last_applied_control_seq() == 2 && !f.app().last_fault(),
              "exact boundary resolves prior identity before next candidate");
        now += std::chrono::milliseconds(delay); f.idle();
        check(f.app().safety().last_applied_control_seq() == 3 && !f.app().last_fault(),
              "second single candidate genuinely accepted");
    }
}

void delayed_burst_coalesces_latest() {
    ProductionRuntime f; arm_compatibility(f); f.backend->acceptance_delay = 50ms;
    f.input(join({protocol::ControlState{2, 40, 0}, protocol::ControlState{3, 60, 0}}));
    f.expect({protocol::ControlReceived{2}, protocol::ControlReceived{3}});
    check(!f.app().last_fault() &&
          f.app().safety().armed() && f.backend->submissions == 1 &&
          f.app().safety().last_applied_control_seq() == 0,
          "overlapping receipts retain actual issued command without second submission");
    now += 50ms; f.idle();
    check(f.app().safety().last_applied_control_seq() == 2 &&
          f.backend->submissions == 2 && !f.app().last_fault(),
          "issued2 accepted truthfully before retained3 is submitted");
    f.expect({protocol::VehicleStatus{1, 3}});
    now += 50ms; f.idle();
    check(f.app().safety().last_applied_control_seq() == 3 && !f.app().last_fault(),
          "retained3 accepted on its own exact delayed transaction");
}

void pending_work_fences() {
    for (const bool disconnect : {false, true}) {
        ProductionRuntime f; arm_compatibility(f); f.backend->acceptance_delay = 80ms;
        f.input(protocol::ControlState{2, 90, 0}); f.expect({protocol::ControlReceived{2}});
        if (disconnect) {
            recv_script = {0}; ready = POLLIN; f.runtime->step(0); ready.reset();
            check(f.runtime->network().failure() == NetworkFailure::Eof, "definitive EOF");
        } else {
            f.input(protocol::Stop{3, 1}); f.expect({protocol::VehicleStatus{0, 4}});
        }
        check(!f.app().safety().armed() && !f.backend->accept_at &&
              !f.backend->snapshot().active_control && f.backend->snapshot().throttle == 0,
              "STOP/EOF immediately cancels pending activation");
        now += 80ms; f.idle();
        check(f.app().safety().last_applied_control_seq() == 0 &&
              !f.backend->snapshot().active_control && !f.app().safety().armed(),
              "later service while online/backoff cannot replay canceled work");
    }
}

void delayed_safe_requires_new_unstop() {
    ProductionRuntime f; f.controlled(); f.backend->safe_delay = 50ms;
    f.input(join({protocol::Stop{22, 1}, protocol::Unstop{23}}));
    f.expect({protocol::VehicleStatus{0, 4}, protocol::UnstopResult{23, 2}});
    check(!f.app().safety().armed() && !f.app().last_fault(),
          "delayed SAFE cannot fabricate successful arm");
    now += 50ms; f.idle(); f.idle(); f.idle();
    neutral(f.backend->snapshot(), f.backend->snapshot().last_safe_request_id);
    check(f.backend->snapshot().ready && !f.backend->snapshot().faulted &&
          !f.app().safety().armed() && f.backend->submissions == 2,
          "genuine SAFE/recovery neither replays controls nor rejected UNSTOP");
    f.input(protocol::Unstop{23}); f.expect({protocol::UnstopResult{23, 4}});
    f.input(protocol::Unstop{24}); f.expect({protocol::UnstopResult{24, 0}});
    check(f.app().safety().armed() && !f.backend->snapshot().active_control,
          "only fresh deliberate UNSTOP arms without movement");
}

void held_acceptance_cannot_authorize_telemetry() {
    ProductionRuntime f; arm_compatibility(f); f.backend->hold_accepted = true;
    f.input(protocol::ControlState{2, 80, -30}); f.expect({protocol::ControlReceived{2}});
    check(f.backend->withheld && f.backend->snapshot().active_control &&
          f.backend->snapshot().active_control->sequence == 2 &&
          f.app().safety().last_applied_control_seq() == 0,
          "genuine active target differs from unconsumed acceptance");
    now += 100ms; f.idle();
    check(f.app().last_fault().has_value() && !f.app().safety().armed() &&
          !f.backend->snapshot().active_control && f.backend->snapshot().throttle == 0 &&
          f.app().safety().last_applied_control_seq() == 0,
          "sampling faults rather than claiming unconsumed active correlation");
    check(!f.app().healthy() && f.runtime->network().phase() == NetworkPhase::Disconnected &&
          !f.app().telemetry() && f.drain().empty(),
          "unresolved consumed-event truth retires without fabricated telemetry");
}

void service_overrun_is_not_preempted() {
    ProductionRuntime f; f.controlled();
    const auto before = f.backend->services;
    f.backend->service_cost = 260ms; f.idle(); f.backend->service_cost = 0ms;
    check(f.backend->services - before <= 4 && !f.app().safety().armed() &&
          f.backend->snapshot().throttle == 0 && !f.backend->snapshot().active_control,
          "bounded turns fail closed after overlong callback returns");
    check(!f.app().healthy() && f.runtime->network().phase() == NetworkPhase::Disconnected,
          "overrun retires unhealthy session; no responsiveness guarantee");
}

void shutdown_pending_boundaries() {
    for (const bool timeout : {false, true}) {
        ProductionRuntime f; arm_compatibility(f); f.backend->acceptance_delay = 80ms;
        f.input(protocol::ControlState{2, 90, 0}); f.expect({protocol::ControlReceived{2}});
        f.backend->safe_delay = timeout ? 2000ms : 40ms;
        f.runtime->request_shutdown(); f.runtime->request_shutdown(); f.idle();
        check(!f.runtime->finished() && !f.backend->snapshot().active_control &&
              !f.backend->accept_at, "shutdown cancels pending normal work, awaits SAFE");
        now += timeout ? 999ms : 39ms; f.idle();
        check(!f.runtime->finished() && f.backend->shutdowns == 0, "no early shutdown completion");
        now += 1ms; f.idle();
        check(f.runtime->finished() && f.runtime->exit_code() == (timeout ? 1 : 0) &&
              f.backend->shutdowns == 1 && !f.backend->snapshot().active_control,
              "40ms confirmed success or exact1000ms unconfirmed failure");
        f.idle();
        check(f.backend->shutdowns == 1, "finished runtime shuts backend down once");
    }
}

void acceptance_due_at_watchdog_loses() {
    ProductionRuntime f; arm_compatibility(f); f.backend->acceptance_delay = 250ms;
    f.input(protocol::ControlState{2, 50, 0}); f.expect({protocol::ControlReceived{2}});
    now += 249ms; f.idle();
    check(f.app().safety().armed() && f.app().safety().last_applied_control_seq() == 0 &&
          !f.backend->snapshot().active_control, "249ms pending work is not accepted");
    now += 1ms; f.idle();
    check(!f.app().safety().armed() && f.app().safety().status().reason == 5 &&
          f.app().safety().last_applied_control_seq() == 0 && !f.backend->snapshot().active_control &&
          !f.backend->accept_at && f.runtime->network().authenticated(),
          "watchdog wins simultaneous250ms backend deadline, no late rescue");
}
} // namespace

#ifdef VCTL_B04_FIXTURE_ONLY
int b04_regression_entry() {
#else
int main() {
#endif
    const auto baseline = fd_count();
    try {
        for (const auto& test : std::vector<std::pair<const char*, std::function<void()>>>{
            {"single delayed acceptance/deadline/aligned successor", delayed_acceptance_boundaries},
            {"delayed burst accepts issued before retained latest", delayed_burst_coalesces_latest},
            {"STOP/EOF cancel pending backend work", pending_work_fences},
            {"delayed SAFE/recovery requires fresh UNSTOP", delayed_safe_requires_new_unstop},
            {"held genuine acceptance cannot authorize telemetry", held_acceptance_cannot_authorize_telemetry},
            {"EXPECTED FAILURE: callback overrun is not preempted", service_overrun_is_not_preempted},
            {"pending shutdown confirmed40ms/unconfirmed1000ms boundaries", shutdown_pending_boundaries},
            {"250ms watchdog wins simultaneous acceptance deadline", acceptance_due_at_watchdog_loses}}) {
            test.second(); std::cout << "PASS B04 backend contract: " << test.first << '\n';
        }
        check(fd_count() == baseline, "B04 runtime/fixture FD lifetime");
        std::cout << "RESOURCE B04 fd_before=" << baseline << " fd_after=" << fd_count() << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL B04 backend contract: " << e.what() << '\n'; return 1;
    }
}
