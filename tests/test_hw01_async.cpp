// Actual production Safety/Application/Runtime, maintained B04 clock/I/O seams.
// No second Agent implementation and no device/hardware qualification.
#define VCTL_B04_FIXTURE_ONLY
#include "test_backend_compatibility.cpp"
#undef VCTL_B04_FIXTURE_ONLY
#include "asynchronous_vehicle_backend.hpp"
#include "vehicle_safety_test_access.hpp"
#include <cstring>

namespace {
using Access = vctl::vehicle::VehicleSafetyTestAccess;
unsigned snapshot_calls = 0, crossing_call = 0;
struct AsyncDirect {
    hw01::AsynchronousBackend* backend;
    std::unique_ptr<AgentApplication> app;
    explicit AsyncDirect(std::chrono::milliseconds safe_grace = 0ms) {
        reset_seams();
        auto b = std::make_unique<hw01::AsynchronousBackend>(); backend = b.get();
        app = std::make_unique<AgentApplication>(std::move(b), safe_grace);
        connect(1);
    }
    void connect(std::uint64_t id) {
        app->network_event({NetworkEventKind::Connected, id, 0, NetworkPhase::WaitChallenge});
        app->network_event({NetworkEventKind::Authenticated, id, 0, NetworkPhase::AuthenticatedWaiting});
        NetworkEvent online{NetworkEventKind::PeerStatus, id, 1, NetworkPhase::PeerOnline}; online.code = 1;
        app->network_event(online); app->service(); drain();
    }
    void drain() { while (app->take_required()) {} }
    void input(protocol::Message m) { check(app->dispatch(m), "valid asynchronous dispatch"); }
    void arm() { input(protocol::Unstop{1}); check(app->safety().armed(), "deliberate arm"); drain(); }
    void control() { arm(); input(protocol::ControlState{2, 70, -10}); drain(); }
    void advance(int ms) { now += std::chrono::milliseconds(ms); app->service(); }
    void locked() { check(!app->safety().armed() && app->safety().status().control_mode == 0, "locked/no resurrection"); }
    void result(std::uint32_t seq, std::uint8_t code) {
        const auto m = app->take_required();
        check(m && std::holds_alternative<protocol::UnstopResult>(*m), "actual core UNSTOP result");
        const auto r = std::get<protocol::UnstopResult>(*m);
        check(r.command_seq == seq && r.result_code == code, "exact UNSTOP sequence/result");
    }
};

void continuous_overlap() {
    AsyncDirect f; f.arm(); f.backend->acceptance_delay = 40ms;
    f.input(protocol::ControlState{2, 40, 0}); f.drain();
    std::uint32_t seq = 2;
    for (unsigned cycle = 0; cycle < 100; ++cycle) {
        for (unsigned i = 0; i < 3; ++i) {
            f.input(protocol::ControlState{++seq, 60, -20}); f.drain();
            check(Access::records(f.app->safety()) == 2, "exact fixed issued/latest bound");
        }
        const auto issued = *f.backend->last_submitted;
        f.advance(39);
        check(f.app->safety().last_applied_control_seq() != issued.sequence, "no early delayed acceptance");
        f.advance(1);
        check(f.app->safety().last_applied_control_seq() == issued.sequence &&
              f.backend->last_submitted->sequence == seq && !f.app->last_fault(),
              "actual issued ACK accepted, only newest retained command promoted");
        f.drain();
    }
    f.advance(40); f.drain();
    check(f.app->safety().last_applied_control_seq() == seq && f.app->safety().armed() &&
          !f.app->last_fault() && f.backend->submissions == 101, "continuous delayed known-truth operation");
}

void campaign_bound() {
    AsyncDirect f; f.arm(); f.backend->acceptance_delay = 40ms;
    f.input(protocol::ControlState{2, 10, 0}); f.drain();
    for (std::uint32_t seq = 3; seq <= 10002; ++seq) {
        f.input(protocol::ControlState{seq, 20, -30});
        const auto receipt = f.app->take_required();
        check(receipt && std::get<protocol::ControlReceived>(*receipt).control_seq == seq,
              "each of10000 latest controls has its exact receipt");
        check(Access::records(f.app->safety()) == 2 && f.backend->submissions == 1,
              "10000-command fixed two-record campaign, no motion FIFO");
    }
    f.advance(40);
    check(f.app->safety().last_applied_control_seq() == 2 && f.backend->last_submitted->sequence == 10002 &&
          f.backend->submissions == 2, "issued2 is not relabeled newest10002");
    f.advance(40);
    check(f.app->safety().last_applied_control_seq() == 10002 && Access::records(f.app->safety()) == 0,
          "only newest retained control resolves");
    std::cout << "MEASURE campaign=10000 max_eligible_records=2 submissions=2\n";
}

void token_violations() {
    for (unsigned kind = 0; kind < 4; ++kind) {
        AsyncDirect f; f.arm(); f.backend->acceptance_delay = 80ms;
        f.input(protocol::ControlState{2, 30, 0}); f.input(protocol::ControlState{3, 40, 0});
        auto wrong = *f.backend->last_submitted;
        if (kind == 0) wrong.sequence = 3; // retained but never submitted
        if (kind == 1) ++wrong.epoch;
        if (kind == 2) ++wrong.throttle;
        if (kind == 3) ++wrong.steering;
        f.backend->acceptance(wrong, true); f.app->service(); f.locked();
        check(f.app->last_fault() && f.app->safety().last_applied_control_seq() == 0 &&
              Access::records(f.app->safety()) == 0, "unissued/token/axes violation faults and retires both");
    }
}

void duplicate_reorder() {
    AsyncDirect f; f.control(); const auto old = *f.backend->last_submitted;
    const backend::Accepted a{{old.sequence, old.epoch}, old.throttle, old.steering};
    f.backend->device_event(f.backend->session, a);
    f.input(protocol::ControlState{3, 80, 0}); f.drain();
    f.backend->device_event(f.backend->session, a); f.app->service();
    check(f.backend->duplicate_drops == 2 && !f.app->last_fault() &&
          f.app->safety().last_applied_control_seq() == 3, "fixture device duplicate/reorder filtered before C++ events");
    f.backend->emit(a); f.app->service(); f.locked();
    check(f.app->last_fault() && f.app->safety().last_applied_control_seq() == 3,
          "duplicate/reordered public Accepted remains contract violation, no rewind");
}

void stop_both() {
    for (const bool activate : {false, true}) {
        AsyncDirect f; f.arm(); f.backend->acceptance_delay = 80ms;
        f.input(protocol::ControlState{2, 80, 0}); f.input(protocol::ControlState{3, 90, 0}); f.drain();
        const auto old = *f.backend->last_submitted;
        f.input(protocol::Stop{4, 1}); f.locked();
        check(Access::records(f.app->safety()) == 0 && f.backend->submissions == 1, "STOP retires both before ordinary service");
        f.app->service(); f.backend->acceptance(old, activate); f.app->service(); f.locked();
        check(f.app->safety().last_applied_control_seq() == 0 && f.app->last_fault().has_value() == activate,
              "late inactive event ignored, newly active obsolete target faults");
        f.advance(80);
        check(f.backend->submissions == 1, "no latest replay after STOP");
    }
}

void pending_safe_gate() {
    AsyncDirect f; f.control(); f.backend->safe_delay = 50ms;
    f.input(protocol::Stop{3, 1}); f.drain();
    check(!f.app->shutdown_safe() && f.backend->state.throttle == 70, "SAFE intent not actual neutral");
    f.input(protocol::Unstop{4}); f.result(4, 2); f.locked();
    check(!f.app->last_fault() && f.app->safety().status().reason == 4, "pending SAFE preserves explicit STOP reason");
    f.input(protocol::Unstop{4}); f.result(4, 4);
    f.advance(49); check(!f.app->shutdown_safe(), "no early SAFE proof");
    f.advance(1); f.locked(); check(f.app->shutdown_safe(), "latest confirmed neutral only restores readiness");
    f.input(protocol::Unstop{4}); f.result(4, 4);
    f.input(protocol::Unstop{5}); f.result(5, 0);
    check(f.app->safety().armed() && f.backend->submissions == 1 && !f.backend->state.active_control,
          "new UNSTOP required, arm alone never moves");
}

void actual_fault_recovery() {
    AsyncDirect f; f.arm(); f.backend->acceptance_delay = 80ms;
    const protocol::Unstop delayed_sender_request{6}; // sent earlier, held outside Agent until after recovery
    f.input(protocol::ControlState{2, 40, 0}); f.input(protocol::ControlState{3, 50, 0}); f.drain();
    f.backend->outage(); f.app->service(); f.locked(); f.drain();
    check(Access::records(f.app->safety()) == 0, "link loss retires issued and retained");
    f.input(protocol::Unstop{4}); f.result(4, 1);
    f.backend->link = true; f.app->service();
    check(f.app->shutdown_safe(), "SafeApplied may establish neutral while fault remains");
    f.input(protocol::Unstop{5}); f.result(5, 1);
    f.backend->recover(); f.app->service(); f.locked();
    f.input(delayed_sender_request); f.result(6, 0);
    check(f.backend->submissions == 1 && !f.backend->state.active_control, "recovery no automatic rearm/replay");
}

void uncertainty() {
    for (const int delay : {40, 100, 101}) {
        AsyncDirect f; f.arm(); f.backend->acceptance_delay = std::chrono::milliseconds(delay);
        f.backend->unknown_on_submit = true;
        f.input(protocol::ControlState{2, 80, 0}); f.drain();
        check(!f.app->last_fault() && !f.app->telemetry(), "owned healthy uncertainty is not immediate fault");
        f.advance(delay == 40 ? 40 : 100);
        if (delay <= 100) {
            check(!f.app->last_fault() && f.app->safety().last_applied_control_seq() == 2,
                  "bounded uncertainty resolves before/at due sample");
            if (delay == 100) check(f.app->telemetry()->applied_throttle == 80, "exact100 sample uses consumed acceptance");
        } else {
            f.locked();
            check(f.app->last_fault() && f.app->telemetry() && f.app->telemetry()->applied_throttle == 0 &&
                  f.app->telemetry()->last_applied_control_seq == 0 && f.app->shutdown_safe(),
                  "unresolved sample uses bounded genuine SAFE, never guessed/unaccepted target");
        }
    }
    AsyncDirect persistent; persistent.arm(); persistent.backend->acceptance_delay = 150ms;
    persistent.backend->unknown_on_submit = true; persistent.backend->safe_delay = 1000ms;
    persistent.input(protocol::ControlState{2, 90, 0}); persistent.advance(99);
    check(!persistent.app->last_fault(), "99ms no telemetry grace-period fault");
    persistent.advance(1); persistent.locked();
    check(!persistent.app->healthy() && !persistent.app->telemetry(), "unknown at100 retires, no timer extension");
}

void known_prior_and_drop() {
    AsyncDirect f; f.control(); f.backend->acceptance_delay = 150ms;
    f.input(protocol::ControlState{3, 90, 0}); f.advance(100);
    const auto sample = f.app->telemetry();
    check(sample && sample->last_applied_control_seq == 2 && sample->applied_throttle == 70 &&
          f.app->safety().status().control_mode == 1, "D05 confirmed prior target retained during pending update");
    f.backend->state.applied_known = false; f.app->service();
    check(!f.app->telemetry() && !f.app->last_fault(), "drop obsolete unsent telemetry on owned unknown");
    f.advance(50);
    check(f.app->safety().last_applied_control_seq() == 3 && !f.app->last_fault(), "new target only after acceptance");
    AsyncDirect neutral_pending; neutral_pending.arm(); neutral_pending.backend->acceptance_delay = 150ms;
    neutral_pending.input(protocol::ControlState{2, 80, 0}); neutral_pending.advance(100);
    check(neutral_pending.app->telemetry()->last_applied_control_seq == 0 &&
          neutral_pending.app->telemetry()->applied_throttle == 0, "known neutral, not desired80");
}

void rejection_lost_acceptance_and_safe() {
    AsyncDirect rejected; rejected.arm(); rejected.backend->reject = true;
    rejected.input(protocol::ControlState{2, 80, 0}); rejected.locked();
    check(rejected.app->last_fault() && rejected.backend->submissions == 0 &&
          rejected.app->safety().last_applied_control_seq() == 0, "submit rejection never retries or accepts");
    AsyncDirect lost; lost.arm(); lost.backend->lose_acceptance = true;
    lost.input(protocol::ControlState{2, 80, 0}); lost.advance(100); lost.locked();
    check(lost.app->last_fault() && lost.app->healthy() && lost.app->shutdown_safe() &&
          lost.app->telemetry()->last_applied_control_seq == 0 &&
          lost.app->telemetry()->applied_throttle == 0, "lost ACK permits only genuinely restored neutral");
    AsyncDirect safe; safe.control(); safe.backend->lose_safe = true; safe.backend->safe_delay = 50ms;
    safe.input(protocol::Stop{3, 1}); safe.drain(); safe.advance(50);
    check(!safe.app->shutdown_safe(), "known neutral without consumed SafeApplied is insufficient");
    safe.input(protocol::Unstop{4}); safe.result(4, 2); safe.advance(50);
    check(!safe.app->healthy() && !safe.app->telemetry(), "lost SAFE confirmation retires at100ms, never fake readiness");
}

void deadlines_and_storm() {
    for (const int offset : {59, 60, 61}) {
        AsyncDirect f; f.arm(); f.backend->acceptance_delay = 60ms; f.backend->acceptance_budget = 60ms;
        f.input(protocol::ControlState{2, 80, 0}); f.advance(offset);
        check((offset < 60) == f.app->safety().armed(), "acceptance deadline-1/equal/+1");
        check(f.app->safety().last_applied_control_seq() == 0, "timeout wins simultaneous acceptance");
    }
    AsyncDirect f; f.control(); f.backend->safe_delay = 1000ms; f.backend->safe_budget = 80ms;
    f.input(protocol::Stop{3, 1}); f.drain(); const auto expiry = f.backend->safe_expiry;
    for (std::uint32_t seq = 4; seq < 44; ++seq) {
        now += 1ms; f.input(protocol::Stop{seq, 1}); f.drain();
        f.backend->emit(backend::Fault{backend::FaultCode::DeviceFault}); f.app->service(); f.drain();
        check(f.backend->safe_expiry == expiry, "repeated STOP/fault preserves first unresolved deadline");
    }
    now += 39ms; f.app->service(); check(!f.backend->safe_timeout_reported, "79ms no early SAFE expiry");
    now += 1ms; f.app->service();
    check(f.backend->safe_timeout_reported && !f.app->shutdown_safe(), "80ms SAFE expiry, no fake confirmation");
    check(!f.backend->next_deadline(), "expired SAFE timer is disarmed, no past-deadline polling spin");
}

void freshness_latest() {
    AsyncDirect f; f.arm(); f.backend->acceptance_delay = 240ms;
    f.input(protocol::ControlState{2, 10, 0}); f.drain(); f.advance(200);
    f.input(protocol::ControlState{3, 20, 0}); f.drain();
    check(f.app->safety().control_deadline() == now + 250ms, "retained receipt refreshes global freshness");
    f.advance(40); f.drain();
    check(f.app->safety().last_applied_control_seq() == 2 &&
          f.app->safety().control_deadline() == now + 210ms, "acceptance/promotion never refresh receipt origin");
    f.advance(209); check(f.app->safety().armed(), "latest receipt249ms fresh");
    f.advance(1); f.locked(); check(f.app->safety().status().reason == 5, "latest receipt250ms expires");
    check(!f.app->safety().control_deadline(), "no stale watchdog poll deadline");
    VehicleSafety core(true); core.peer_online(); core.unstop({1}, now);
    const auto issued = core.control({2, 10, 0}, now).command;
    core.control({3, 20, 0}, now);
    check(!core.backend_accepted(2, issued->epoch, now + 250ms) && !core.release_latest(now + 250ms),
          "expired core deadline precedes acceptance and promotion");
}

void promotion_crossed_deadline() {
    for (unsigned crossing = 1; crossing <= 12; ++crossing) {
        AsyncDirect f; f.arm(); f.backend->acceptance_delay = 1000ms;
        f.input(protocol::ControlState{2, 10, 0}); f.input(protocol::ControlState{3, 20, 0}); f.drain();
        const auto deadline = *f.app->safety().control_deadline();
        now += 249ms;
        const auto issued = *f.backend->pending;
        f.backend->pending.reset(); f.backend->accept_at.reset();
        f.backend->acceptance(issued, true);
        snapshot_calls = 0; crossing_call = crossing;
        f.backend->on_snapshot = []() noexcept { if (++snapshot_calls == crossing_call) now += 1ms; };
        f.app->service(); f.backend->on_snapshot = nullptr;
        if (f.backend->submissions > 1)
            check(*f.backend->last_submission_clock < deadline, "promotion must not cross expiry during snapshot callback");
        if (now >= deadline) {
            if (f.app->safety().armed())
                std::cout << "TRACE crossed expiry: snapshot_index=" << crossing
                          << " snapshot_calls=" << snapshot_calls
                          << " submissions=" << f.backend->submissions << '\n';
            f.locked();
            check(!f.backend->pending && Access::records(f.app->safety()) == 0,
                  "crossed deadline reaches backend SAFE, not merely a silent core tick");
        }
    }
}

void session_knowledge_trust() {
    AsyncDirect f; f.control(); const auto old = *f.backend->last_submitted;
    const auto generation = f.backend->session;
    f.backend->safe_delay = 20ms; f.backend->restart(); f.app->service(); f.drain(); f.locked();
    for (const backend::Event e : {backend::Event{backend::Ready{}}, backend::Event{backend::SafeApplied{2}},
             backend::Event{backend::Accepted{{old.sequence, old.epoch}, old.throttle, old.steering}}})
        f.backend->device_event(generation, e);
    check(f.backend->stale_drops == 3, "fixture filters old-session Ready/SAFE/Accepted");
    f.backend->link = true; f.advance(20); f.backend->recover(); f.app->service(); f.locked();
    check(f.app->shutdown_safe() && f.backend->submissions == 1, "new session latest neutral, no replay");
    f.backend->knowledge_expiry = now + 10ms; f.advance(9);
    check(f.backend->snapshot().applied_known, "fixture snapshot proof before expiry");
    now += 1ms;
    check(!f.backend->snapshot().applied_known, "fixture invalidates knowledge at export even before service");
    f.app->service();
    // Deliberately dishonest coherent snapshot: public interface cannot expose its age.
    AsyncDirect dishonest; dishonest.control(); dishonest.backend->stale_snapshot = dishonest.backend->state;
    dishonest.backend->state.applied_known = false; dishonest.advance(100);
    check(dishonest.app->telemetry()->applied_throttle == 70 && !dishonest.app->last_fault(),
          "RESIDUAL: Agent cannot independently detect perfectly coherent dishonest snapshot");
    AsyncDirect unfiltered; unfiltered.arm(); unfiltered.backend->acceptance_delay = 80ms;
    unfiltered.input(protocol::ControlState{2, 80, 0}); const auto c = *unfiltered.backend->last_submitted;
    ++unfiltered.backend->session; // intentionally bypass the adapter's session envelope
    unfiltered.backend->pending.reset(); unfiltered.backend->accept_at.reset();
    unfiltered.backend->acceptance(c, true); unfiltered.app->service();
    check(unfiltered.app->safety().last_applied_control_seq() == 2 && !unfiltered.app->last_fault(),
          "RESIDUAL: perfectly matching unfenced obsolete C++ event is independently undetectable");
    std::cout << "BOUNDARY H31/H32 fixture enforcement only; real hardware adapter DEFERRED\n";
}

void disconnect_reconnect_async() {
    AsyncDirect f; f.arm(); f.backend->acceptance_delay = 80ms;
    f.input(protocol::ControlState{2, 70, 0}); f.input(protocol::ControlState{3, 80, 0}); f.drain();
    const auto old = *f.backend->last_submitted;
    f.app->network_event({NetworkEventKind::Disconnected, 1, 1, NetworkPhase::Disconnected});
    f.locked(); check(Access::records(f.app->safety()) == 0, "disconnect retires both");
    f.connect(2); f.backend->acceptance(old, false); f.app->service(); f.locked();
    f.advance(100);
    check(f.backend->submissions == 1 && f.app->telemetry()->telemetry_seq == 1 &&
          f.app->telemetry()->last_applied_control_seq == 0, "reconnect fresh telemetry/correlation, no old latest replay");
}

void overflow_and_exhaustion() {
    AsyncDirect f; f.arm(); f.backend->acceptance_delay = 80ms;
    for (std::uint32_t seq = 2; seq < 18; ++seq) f.input(protocol::ControlState{seq, 10, 0});
    check(f.app->queued_events() == 16 && f.backend->submissions == 1, "required queue exact16 bound");
    check(!f.app->dispatch(protocol::ControlState{18, 20, 0}) && !f.app->healthy(), "17th receipt fails session");
    f.locked(); check(f.backend->submissions == 1 && Access::records(f.app->safety()) == 0,
                      "no release after failed receipt admission");
    AsyncDirect overflow; overflow.arm();
    for (unsigned i = 0; i < 17; ++i) overflow.backend->emit(backend::Ready{});
    overflow.app->service(); overflow.locked();
    check(overflow.app->last_fault() == backend::FaultCode::EventOverflow, "backend fixed16 plus reserved overflow Fault");
    VehicleSafety core(true); core.peer_online(); core.unstop({1}, now);
    const auto c = core.control({2, 30, 0}, now).command;
    Access::exhaust_next(core); core.stop({3, 1}); core.backend_recovered(); core.set_backend_ready(true);
    check(Access::epoch(core) == UINT64_MAX && !core.backend_accepted(2, c->epoch, now) &&
          core.unstop({4}, now) == VehicleSafety::ArmResult::BackendFault, "epoch exhaustion terminal/no wrap/no stale acceptance");
    core.stop({5, 1}); core.transport_lost();
    check(Access::epoch(core) == UINT64_MAX && !core.armed(), "SAFE and teardown still legal at exhaustion");
    AsyncDirect exhausted; exhausted.control();
    Access::exhaust_next(const_cast<VehicleSafety&>(exhausted.app->safety()));
    exhausted.input(protocol::Stop{3, 1}); exhausted.app->service(); exhausted.locked(); exhausted.drain();
    exhausted.input(protocol::Unstop{4}); exhausted.result(4, 1);
    exhausted.app->begin_shutdown(); exhausted.app->service();
    check(exhausted.app->shutdown_safe(), "epoch exhausted Agent still requests genuine SAFE");
    exhausted.app->finish_shutdown(); exhausted.app->finish_shutdown();
    check(exhausted.backend->shutdowns == 1, "epoch exhausted Agent releases resources once");
    VehicleSafety sequences(true); sequences.peer_online();
    check(sequences.unstop({UINT32_MAX - 1}, now) == VehicleSafety::ArmResult::Ok &&
          sequences.control({UINT32_MAX, 10, 0}, now).command.has_value() &&
          !sequences.control({1, 10, 0}, now).receipt, "network command sequence never wraps in lifecycle");
    AsyncDirect fences; fences.control();
    vctl::vehicle::AgentApplicationTestAccess::exhaust_fence(*fences.app);
    check(!fences.app->dispatch(protocol::Stop{3, 1}) && !fences.app->healthy() &&
          vctl::vehicle::AgentApplicationTestAccess::fence(*fences.app) == UINT64_MAX &&
          fences.backend->shutdowns == 1, "SAFE fence exhaustion retires without wrapping");
    fences.app->begin_shutdown(); fences.app->finish_shutdown();
    check(fences.backend->shutdowns == 1, "exhausted fence release exactly once");
}

void unconfirmed_runtime() {
    Fixture network_fixture; network_fixture.network.reset();
    auto owned = std::make_unique<hw01::AsynchronousBackend>(); auto* b = owned.get();
    RuntimeConfig c; c.network = network_fixture.config; c.backend = "simulated";
    AgentRuntime runtime(c, network_fixture.observer, std::move(owned)); check(runtime.start(), "runtime starts");
    b->outage(); runtime.request_shutdown(); runtime.request_shutdown(); runtime.step(0);
    now += 999ms; runtime.step(0); check(!runtime.finished() && !b->shutdowns, "unconfirmed999ms pending");
    now += 1ms; runtime.step(0);
    check(runtime.finished() && runtime.exit_code() == 1 && b->shutdowns == 1 && !b->state.applied_known,
          "unreachable1000ms retires resources, no false safe success");
    runtime.step(0); check(b->shutdowns == 1, "shutdown exactly once");
}

// Opt-in SAFE confirmation grace (docs/PROPOSAL_SAFE_CONFIRMATION_GRACE.md). Grace 0 is the unchanged HW01 rule.
void safe_confirmation_grace() {
    {   // a STOP whose confirmation outlives one telemetry period no longer retires the session
        AsyncDirect f(1000ms); f.control(); f.backend->safe_delay = 150ms;
        f.input(protocol::Stop{3, 1}); f.drain();
        f.advance(100);   // the due sample meets an unresolved, honestly pending SAFE
        check(f.app->healthy() && !f.app->last_fault() && !f.app->telemetry(),
              "pending SAFE within grace: sample dropped, no fault, no retirement");
        check(!f.app->shutdown_safe(), "no early SAFE proof");
        const auto next = f.app->next_deadline();
        check(next && *next > now, "deferred sample does not leave an expired poll deadline");
        f.advance(50);
        check(f.app->healthy() && f.app->shutdown_safe(), "SAFE confirmed by the backend");
        const auto sample = f.app->telemetry();
        check(sample && sample->applied_throttle == 0 && sample->applied_steering == 0,
              "first sample after confirmation is genuine neutral, never unknown defaults");
        f.locked();
    }
    {   // grace exhausted: unchanged retirement, no timer extension
        AsyncDirect f(120ms); f.control(); f.backend->safe_delay = 1000ms;
        f.input(protocol::Stop{3, 1}); f.drain();
        f.advance(100);
        check(f.app->healthy() && !f.app->last_fault(), "inside grace");
        f.advance(20);
        check(!f.app->healthy() && !f.app->telemetry(), "grace exhausted: retired, never extended");
    }
    {   // a backend fault is never tolerated
        AsyncDirect f(1000ms); f.control(); f.backend->safe_delay = 1000ms;
        f.input(protocol::Stop{3, 1}); f.drain();
        f.backend->emit(backend::Fault{backend::FaultCode::DeviceFault}); f.app->service(); f.drain();
        f.advance(100);
        check(!f.app->healthy(), "fault with an unresolved SAFE retires exactly as before");
    }
    {   // default grace 0 is exactly the previous behaviour
        AsyncDirect f; f.control(); f.backend->safe_delay = 150ms;
        f.input(protocol::Stop{3, 1}); f.drain();
        f.advance(100);
        check(!f.app->healthy() && !f.app->telemetry(), "grace 0: unresolved SAFE at 100 ms retires");
    }
    {   // an otherwise valid SAFE ACK at the cap cannot rescue an unresolved fence
        AsyncDirect f(120ms); f.control(); f.backend->safe_delay = 120ms;
        f.input(protocol::Stop{3, 1}); f.drain();
        f.advance(100);
        f.advance(20);
        check(!f.app->healthy() && !f.app->telemetry() && !f.app->shutdown_safe() &&
              f.app->last_fault() == backend::FaultCode::SafeTimeout, "late confirmation cannot pass the hard cap");
    }
    {   // a malformed snapshot claiming this pending fence already applied cannot get grace
        AsyncDirect f(1000ms); f.control(); f.backend->safe_delay = 1000ms;
        f.input(protocol::Stop{3, 1}); f.drain();
        f.backend->state.last_safe_request_id = f.backend->safe->request_id;
        f.advance(100);
        check(!f.app->healthy() && !f.app->telemetry(), "contradictory SAFE snapshot retires");
    }
    {   // the oldest unresolved SAFE keeps its deadline; newer fences do not restart it
        AsyncDirect f(120ms); f.control(); f.backend->safe_delay = 1000ms;
        f.input(protocol::Stop{3, 1}); f.drain();
        for (std::uint32_t seq = 4; seq < 8; ++seq) { f.advance(25); f.input(protocol::Stop{seq, 1}); f.drain(); }
        check(f.app->healthy(), "within grace after repeated STOPs");
        f.advance(25);
        check(!f.app->healthy(), "repeated STOPs do not extend the grace");
    }
}
}

int main(int argc, char** argv) {
    const auto before = fd_count();
    try {
        if (argc == 2) {
            if (!std::strcmp(argv[1], "--require-async")) continuous_overlap();
            else if (!std::strcmp(argv[1], "--require-delayed-safe")) pending_safe_gate();
            else if (!std::strcmp(argv[1], "--require-pending-unknown")) uncertainty();
            else if (!std::strcmp(argv[1], "--application-only")) {
                for (const auto test : {continuous_overlap, campaign_bound, token_violations,
                     duplicate_reorder, stop_both, pending_safe_gate, actual_fault_recovery,
                     uncertainty, known_prior_and_drop, rejection_lost_acceptance_and_safe,
                     deadlines_and_storm, freshness_latest, session_knowledge_trust,
                     disconnect_reconnect_async, overflow_and_exhaustion, unconfirmed_runtime,
                     promotion_crossed_deadline}) test();
                std::cout << "PASS HW01-B application-only17 scenario groups (no wrapped TCP authentication)\n";
            }
            else return 2;
        } else {
            for (const auto& [name, test] : std::vector<std::pair<const char*, std::function<void()>>>{
                {"H01 immediate coalesced production runtime", [] { ProductionRuntime f; f.controlled(); }},
                {"H02 single delayed39/40 and poll caps", delayed_acceptance_boundaries},
                {"H03/H05 continuous async issued/latest", continuous_overlap},
                {"H04 deterministic10000 two-record bound", campaign_bound},
                {"H06 unissued/token/axes rejection", token_violations},
                {"H07/H08/H09/H10 device normalization vs public violation", duplicate_reorder},
                {"H11/H12/H18 rejection/lost ACK/lost SAFE", rejection_lost_acceptance_and_safe},
                {"H12 held-event session retirement", held_acceptance_cannot_authorize_telemetry},
                {"H13/H18/H19 acceptance/SAFE deadline storm", deadlines_and_storm},
                {"H14/H15/H16 STOP both slots/late activation", stop_both},
                {"H17/H20 pending SAFE exact results/reason", pending_safe_gate},
                {"H21/H22/H23 fault recovery both records", actual_fault_recovery},
                {"H24/H25/H31/H32 fixture session/knowledge enforcement", session_knowledge_trust},
                {"H26/H27 async disconnect/reconnect", disconnect_reconnect_async},
                {"H28/D05 known prior/neutral and unsent drop", known_prior_and_drop},
                {"H29/H30 uncertainty99/100/101", uncertainty},
                {"H33 watchdog simultaneous250 boundary", acceptance_due_at_watchdog_loses},
                {"H34 latest receipt freshness/no stale deadline", freshness_latest},
                {"H34 snapshot callback crosses promotion deadline", promotion_crossed_deadline},
                {"H35/H36/H41 bounded queues/epoch exhaustion", overflow_and_exhaustion},
                {"H37 confirmed40/unconfirmed1000 runtime shutdown", shutdown_pending_boundaries},
                {"H38 unknown runtime shutdown999/1000", unconfirmed_runtime},
                {"H40 synchronous260ms callback NOT preempted", service_overrun_is_not_preempted},
                {"H42 delayed sender age remains protocol limitation", actual_fault_recovery},
                {"H43 opt-in SAFE confirmation grace (proposal)", safe_confirmation_grace}}) {
                test(); std::cout << "PASS HW01-B " << name << '\n';
            }
        }
        check(fd_count() == before, "H39 all owned fixture descriptors released");
        std::cout << "RESOURCE HW01-B fd_before=" << before << " fd_after=" << fd_count() << '\n';
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL HW01-B: " << e.what() << '\n'; return 1; }
}
