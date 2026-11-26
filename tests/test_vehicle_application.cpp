// Reuse I-03A's actual TCP fixture and linker-only clock/syscall seams, NOT a
// second networking or Agent state machine. Its original main remains callable
// but this binary runs the I-03B cases below. Existing I-03A binary is unchanged.
#define main i03a_network_regression_entry
#include "test_vehicle_network.cpp"
#undef main

#include "vehicle/agent_application.hpp"
#include "fake_vehicle_backend.hpp"

namespace {
using vctl::test::FakeVehicleBackend;

struct Integrated : Fixture {
    FakeVehicleBackend* backend = nullptr;
    std::unique_ptr<AgentApplication> app;
    explicit Integrated(bool initially_ready = true) {
        network.reset();
        auto owned = std::make_unique<FakeVehicleBackend>();
        backend = owned.get(); backend->become_ready = initially_ready;
        app = std::make_unique<AgentApplication>(std::move(owned));
        network = std::make_unique<AgentNetwork>(config, observer, app.get());
        check(network->prepare(), "integrated prepare");
    }
    ~Integrated() { network.reset(); app.reset(); }
    void online() {
        auth();
        check(drain().empty(), "authentication alone generates no application status");
        input(protocol::PeerStatus{1, 1});
        expect({protocol::VehicleStatus{0, 2}});
        check(!app->safety().armed() && backend->submissions == 0, "ONLINE is not arm");
    }
    void expect(const std::vector<protocol::Message>& messages) {
        for (unsigned i = 0; i < 8; ++i) flush();
        const auto stream = drain(), expected = join(messages);
        Bytes actual;
        protocol::FrameParser parser;
        check(parser.feed(stream.data(), stream.size(), [&](protocol::RawFrame&& frame) {
            auto message = std::get<protocol::Message>(protocol::decode_payload(frame.message_type, frame.payload));
            // I-03C adds ordinary periodic traffic; retain these I-03B exact
            // required-FIFO assertions. I-03C tests assert the FULL telemetry stream.
            if (const auto* t = std::get_if<protocol::Telemetry>(&message)) {
                check(t->telemetry_seq > 0 && t->applied_throttle >= -100 && t->applied_throttle <= 100 &&
                      t->applied_steering >= -100 && t->applied_steering <= 100, "valid added periodic telemetry");
            } else {
                auto bytes = encode(message); actual.insert(actual.end(), bytes.begin(), bytes.end());
            }
        }).status == protocol::ParseStatus::Ok && parser.buffered_bytes() == 0, "complete I-03B outgoing frames");
        if (actual != expected) {
            std::string detail = "exact required application TX/ordering; expected:";
            for (const auto byte : expected) detail += " " + std::to_string(byte);
            detail += "; actual:";
            for (const auto byte : actual) detail += " " + std::to_string(byte);
            throw std::runtime_error(detail);
        }
    }
    void arm(std::uint32_t sequence = 1) {
        input(protocol::Unstop{sequence}); expect({protocol::UnstopResult{sequence, 0}});
        check(app->safety().armed() && app->safety().status().control_mode == 0 &&
              backend->snapshot().throttle == 0 && backend->submissions == 0,
              "UNSTOP OK only arms, does not move/submit");
    }
    void controlled() {
        online(); arm(); input(protocol::ControlState{2, 40, -10});
        expect({protocol::ControlReceived{2}, protocol::VehicleStatus{1, 3}});
        check(app->safety().last_applied_control_seq() == 2, "genuine acceptance advances correlation");
    }
    void idle() { ready = 0; network->poll_once(0); ready.reset(); }
};

void receipts_arm_acceptance() {
    Integrated f; f.online();
    f.input(protocol::ControlState{10, 25, -20}); f.expect({protocol::ControlReceived{10}});
    check(f.backend->submissions == 0, "locked receipt must not submit");
    f.arm(11);
    f.backend->accept_controls = false;
    struct ReceiptOrder { AgentApplication* app; bool admitted = false; } order{f.app.get()};
    f.backend->submit_context = &order;
    f.backend->on_submit = [](void* raw) noexcept {
        auto& value = *static_cast<ReceiptOrder*>(raw);
        value.admitted = value.app->queued_events() == 1 && value.app->safety().last_applied_control_seq() == 0;
    };
    f.input(protocol::ControlState{12, -100, 100}); f.expect({protocol::ControlReceived{12}});
    check(order.admitted && f.backend->submissions == 1 && f.app->safety().last_applied_control_seq() == 0 &&
          f.app->safety().status().control_mode == 0, "Queued/receipt not Accepted");
    const auto command = f.backend->commands[0];
    check(command.sequence == 12 && command.throttle == -100 && command.steering == 100 &&
          command.epoch != 0, "exact core command forwarded");
    f.backend->accept(command); f.idle(); f.expect({protocol::VehicleStatus{1, 3}});
    check(f.app->safety().last_applied_control_seq() == 12 &&
          f.app->safety().applied_throttle() == -100, "genuine backend event applied");
}

void coalesced_progress() {
    for (const bool locked : {false, true}) {
        Integrated f; f.online();
        if (!locked) f.arm();
        unsigned saw_prior_acceptance = 0;
        struct Context { Integrated* f; unsigned* count; } context{&f, &saw_prior_acceptance};
        f.backend->submit_context = &context;
        f.backend->on_submit = [](void* raw) noexcept {
            auto& c = *static_cast<Context*>(raw);
            // Receipt is already in the outbox at submit; second submission
            // observes first acceptance in the actual core before replacement.
            if (c.f->app->queued_events() != 0 && c.f->app->safety().last_applied_control_seq() == 20)
                ++*c.count;
        };
        f.input(join({protocol::ControlState{20, 10, 0}, protocol::ControlState{21, 20, 0}}));
        if (locked) {
            f.expect({protocol::ControlReceived{20}, protocol::ControlReceived{21}});
            check(f.backend->submissions == 0, "coalesced locked controls not submitted");
        } else {
            f.expect({protocol::ControlReceived{20}, protocol::VehicleStatus{1, 3}, protocol::ControlReceived{21}});
            check(saw_prior_acceptance == 1 && f.backend->submissions == 2 &&
                  f.app->safety().last_applied_control_seq() == 21 &&
                  f.app->safety().applied_throttle() == 20, "per-frame backend progress inside one recv");
        }
    }
}

void stop_unstop_fences() {
    Integrated f; f.controlled();
    const auto old = f.backend->commands[0];
    const auto requests = f.backend->safe_requests;
    f.input(join({protocol::Stop{22, 1}, protocol::Unstop{23}}));
    f.expect({protocol::VehicleStatus{0, 4}, protocol::UnstopResult{23, 0}});
    check(f.backend->safe_requests == requests + 1 &&
          f.backend->safes[requests].cause == backend::SafeCause::Stop &&
          f.backend->snapshot().last_safe_request_id == f.backend->latest_fence() &&
          f.app->safety().armed() && f.backend->submissions == 1 &&
          f.app->safety().last_applied_control_seq() == 2, "STOP SAFE confirmed before next UNSTOP, no actuation");
    f.input(protocol::Stop{1, 3}); f.expect({}); // same reason, but another SAFE fence
    check(!f.app->safety().armed() && f.backend->safe_requests == requests + 2, "stale STOP still fences");
    f.input(protocol::Unstop{22}); f.expect({protocol::UnstopResult{22, 4}});
    check(!f.app->safety().armed(), "stale STOP cannot rewind watermark23");
    f.backend->emit(backend::Accepted{{old.sequence, old.epoch}, old.throttle, old.steering});
    f.idle(); f.expect({});
    check(f.app->safety().last_applied_control_seq() == 2 && !f.app->safety().armed(), "late acceptance cannot revive SAFE");
    f.input(protocol::Stop{0, 2}); f.expect({});
    check(f.backend->safe_requests == requests + 3, "authorized Server shutdown exception");
    Integrated waiting; waiting.auth();
    waiting.input(protocol::Stop{0, 2}); waiting.expect({});
    check(!waiting.app->safety().armed() && waiting.app->safety().status().reason == 4,
          "authenticated Server shutdown STOP allowed without Controller active");
}

void missing_safe_confirmation() {
    for (unsigned variant = 0; variant < 5; ++variant) {
        Integrated f; f.controlled();
        f.backend->confirm_safe = false;
        f.backend->safe_event_without_snapshot = variant == 4;
        const auto old_fence = f.backend->latest_fence();
        if (variant == 1) f.backend->emit(backend::SafeApplied{old_fence});
        if (variant == 2) f.backend->emit(backend::Ready{});
        const auto before = f.backend->services;
        f.input(join({protocol::Stop{22, 1}, protocol::Unstop{variant == 3 ? 22U : 23U}}));
        f.expect({protocol::VehicleStatus{0, 4},
                  protocol::UnstopResult{variant == 3 ? 22U : 23U, static_cast<std::uint8_t>(variant == 3 ? 4 : 2)}});
        check(!f.app->safety().armed() && !f.app->last_fault() &&
              f.backend->services - before < 30, "pending/stale SAFE: bounded reason-preserving core negative");
        f.input(protocol::Unstop{24}); f.expect({protocol::UnstopResult{24, 2}});
        f.backend->safe_event_without_snapshot = false;
        f.backend->confirm_safe = true; f.idle();
        check(!f.app->safety().armed(), "confirmation never automatically replays rejected UNSTOP");
        f.input(protocol::Unstop{24}); f.expect({protocol::UnstopResult{24, 4}});
        f.input(protocol::Unstop{25}); f.expect({protocol::UnstopResult{25, 0}});
        check(f.backend->submissions == 1, "no rejected UNSTOP/control replay");
    }
}

void arm_result_mapping() {
    Integrated unready(false); unready.online();
    unready.input(protocol::Unstop{1}); unready.expect({protocol::UnstopResult{1, 2}});
    unready.backend->device_fault(backend::FaultCode::Initialization);
    unready.idle(); unready.expect({protocol::VehicleStatus{0, 6}});
    unready.input(protocol::Unstop{2}); unready.expect({protocol::UnstopResult{2, 1}});
    unready.input(protocol::Unstop{1}); unready.expect({protocol::UnstopResult{1, 4}});
    Integrated armed; armed.online(); armed.arm();
    armed.input(protocol::Unstop{2}); armed.expect({protocol::UnstopResult{2, 3}});
    armed.input(protocol::ControlState{3, 5, 6});
    armed.expect({protocol::ControlReceived{3}, protocol::VehicleStatus{1, 3}});
    armed.input(protocol::Unstop{4}); armed.expect({protocol::UnstopResult{4, 3}});
    check(!armed.app->last_fault(), "active known setpoint not a fabricated SAFE fault");
}

void freshness_boundaries() {
    for (const int elapsed : {249, 250, 251}) {
        Integrated f; f.controlled();
        const auto requests = f.backend->safe_requests;
        now += std::chrono::milliseconds(elapsed); f.idle();
        if (elapsed == 249) {
            check(f.app->safety().armed() && f.backend->safe_requests == requests, "249ms remains controlled");
            ready = 0; f.network->poll_once(2000); ready.reset();
            check(last_timeout == 1, "poll respects nearest 250ms deadline");
        } else {
            f.expect({protocol::VehicleStatus{0, 5}});
            check(!f.app->safety().armed() && f.backend->safe_requests == requests + 1 &&
                  f.network->authenticated(), "250ms timeout SAFE with TCP retained");
            f.input(protocol::ControlState{3, 50, 0}); f.expect({protocol::ControlReceived{3}});
            check(f.backend->submissions == 1, "late control cannot rescue expired episode");
        }
    }
    Integrated delayed; delayed.online(); delayed.arm(); delayed.backend->accept_controls = false;
    delayed.input(protocol::ControlState{2, 20, 0}); delayed.expect({protocol::ControlReceived{2}});
    const auto old = delayed.backend->commands[0]; now += 250ms;
    delayed.backend->accept(old); delayed.idle(); delayed.expect({protocol::VehicleStatus{0, 5}});
    check(delayed.app->safety().last_applied_control_seq() == 0, "acceptance at expiry cannot rescue");
    Integrated coalesced; coalesced.online(); coalesced.arm();
    coalesced.backend->on_submit = [](void*) noexcept { now += 250ms; };
    coalesced.input(join({protocol::ControlState{2, 30, 0}, protocol::ControlState{3, 40, 0}}));
    coalesced.expect({protocol::ControlReceived{2}, protocol::VehicleStatus{0, 5}, protocol::ControlReceived{3}});
    check(coalesced.network->authenticated() && coalesced.backend->submissions == 1 &&
          coalesced.app->safety().last_applied_control_seq() == 0, "deadline rechecked during backend work and between coalesced frames");
}

void offline_required_ordering() {
    Integrated f; f.online(); f.backend->accept_controls = false;
    f.input(join({protocol::Unstop{1}, protocol::ControlState{2, 30, 0}, protocol::PeerStatus{0, 2}}));
    check(!f.app->safety().armed() && f.backend->snapshot().throttle == 0,
          "OFFLINE fences same-chunk pending normal work");
    f.expect({protocol::UnstopResult{1, 0}, protocol::ControlReceived{2}});
    f.input(protocol::PeerStatus{1, 1}); f.expect({protocol::VehicleStatus{0, 2}});
    f.input(protocol::Unstop{1}); f.expect({protocol::UnstopResult{1, 0}});
    check(f.backend->submissions == 1 && f.app->safety().last_applied_control_seq() == 0,
          "new Controller episode resets observer only, not old backend work");
}

void offline_loss_reconnect() {
    for (unsigned kind = 0; kind < 7; ++kind) {
        Integrated f; f.controlled();
        const auto requests = f.backend->safe_requests;
        const auto old = f.backend->commands[0];
        if (kind == 0) f.input(protocol::PeerStatus{0, 2});
        if (kind == 1) { recv_script = {0}; ready = POLLIN; f.network->poll_once(0); ready.reset(); }
        if (kind == 2) { recv_script = {-ECONNRESET}; ready = POLLIN; f.network->poll_once(0); ready.reset(); }
        if (kind == 3) { ready = POLLERR | POLLIN; f.network->poll_once(0); ready.reset(); }
        if (kind == 4) { ready = POLLHUP | POLLIN; f.network->poll_once(0); ready.reset(); }
        if (kind == 5) { f.input(protocol::ControlState{3, 20, 0}); send_script = {-EPIPE}; f.flush(); }
        if (kind == 6) f.network->disconnect();
        check(!f.app->safety().armed() && f.backend->safe_requests > requests &&
              f.backend->snapshot().throttle == 0, "OFFLINE/EOF/TCP failure immediate SAFE before 250ms");
        const auto incarnation = f.network->incarnation();
        if (kind == 0) { f.input(protocol::PeerStatus{1, 1}); f.expect({protocol::VehicleStatus{0, 2}}); }
        else {
            f.peer.reset(); send_script.clear(); recv_script.clear(); captured_tx.clear();
            f.start(); f.response(); f.input(protocol::AuthResult{0});
            check(f.drain().empty(), "no old result/receipt/status replay after reconnect");
            f.input(protocol::PeerStatus{1, 1}); f.expect({protocol::VehicleStatus{0, 2}});
            check(f.network->incarnation() == incarnation + 1, "new TCP incarnation");
        }
        f.backend->emit(backend::Accepted{{old.sequence, old.epoch}, old.throttle, old.steering});
        f.idle(); f.expect({});
        check(!f.app->safety().armed() && f.app->safety().last_applied_control_seq() == 0, "retired backend event cannot cross connection");
        const auto submissions = f.backend->submissions;
        f.input(protocol::ControlState{53, 50, 0}); f.expect({protocol::ControlReceived{53}});
        check(f.backend->submissions == submissions, "continued Controller sequence accepted locked, no replay");
        f.input(protocol::Unstop{54}); f.expect({protocol::UnstopResult{54, 0}});
        f.input(protocol::ControlState{55, 5, 0});
        f.expect({protocol::ControlReceived{55}, protocol::VehicleStatus{1, 3}});
        check(f.app->safety().last_applied_control_seq() == 55 &&
              f.backend->commands[submissions].epoch > old.epoch, "one preserved core, exact new epoch");
    }
}

void backend_faults_and_inconsistency() {
    Integrated f; f.controlled();
    f.backend->device_fault(backend::FaultCode::AcceptanceTimeout); f.idle();
    f.expect({protocol::VehicleStatus{0, 6}});
    check(f.app->last_fault() == backend::FaultCode::AcceptanceTimeout, "meaningful fault diagnostic");
    f.input(protocol::ControlState{3, 60, 0}); f.expect({protocol::ControlReceived{3}});
    check(f.backend->submissions == 1, "fault controls receipt only");
    f.backend->recover_requested = true; f.idle();
    check(!f.app->safety().armed(), "no auto-arm on recovery");
    // v0.4 residual risk: delayed but fresh UNSTOP has no sender-age/rearm token.
    f.input(protocol::Unstop{4}); f.expect({protocol::UnstopResult{4, 0}});
    check(f.backend->submissions == 1, "delayed UNSTOP alone never actuates");
    f.backend->accept_controls = false;
    f.input(protocol::ControlState{5, 20, 10}); f.expect({protocol::ControlReceived{5}});
    auto wrong = f.backend->commands[1]; wrong.steering = 11;
    f.backend->accept(wrong); f.idle(); f.expect({}); // already SAFE/BACKEND_FAULT on wire
    check(f.app->last_fault() == backend::FaultCode::InconsistentAcceptance &&
          f.app->safety().last_applied_control_seq() == 2, "wrong live axes faults without correlation");
    Integrated superseded; superseded.online(); superseded.arm(); superseded.backend->accept_controls = false;
    superseded.input(join({protocol::ControlState{20, 10, 0}, protocol::ControlState{21, 20, 0}}));
    superseded.expect({protocol::ControlReceived{20}, protocol::ControlReceived{21}});
    check(superseded.app->safety().armed() && superseded.backend->submissions == 1,
          "unsubmitted latest does not replace the issued identity");
    superseded.backend->accept(superseded.backend->commands[0]); superseded.idle();
    superseded.expect({protocol::VehicleStatus{1, 3}});
    check(superseded.app->safety().last_applied_control_seq() == 20 &&
          superseded.backend->submissions == 2, "actual issued acceptance promotes retained latest once");
    auto unissued = superseded.backend->commands[1]; ++unissued.sequence;
    superseded.backend->accept(unissued); superseded.idle();
    superseded.expect({protocol::VehicleStatus{0, 6}});
    check(!superseded.app->safety().armed() &&
          superseded.app->safety().last_applied_control_seq() == 20,
          "unissued token remains a fault, not a relaxed acceptance");
}

void stale_active_and_readiness_failures() {
    for (unsigned kind = 0; kind < 7; ++kind) {
        Integrated f; f.controlled();
        auto old = f.backend->commands[0];
        if (kind == 0) {
            f.input(protocol::Stop{3, 1}); f.expect({protocol::VehicleStatus{0, 4}});
            f.backend->accept(old); // genuine stale activation, not just a queued old ACK
        } else if (kind == 1) {
            f.backend->lose_known_state();
        } else if (kind == 2) {
            f.backend->lose_readiness();
        } else {
            f.backend->accept_controls = false;
            f.input(protocol::ControlState{3, 35, 10}); f.expect({protocol::ControlReceived{3}});
            auto wrong = f.backend->commands[1];
            if (kind == 3) ++wrong.sequence;
            if (kind == 4) ++wrong.epoch;
            if (kind == 5) ++wrong.throttle;
            if (kind == 6) wrong = old; // superseded live acceptance of earlier command
            f.backend->accept(wrong);
        }
        f.idle(); f.expect({protocol::VehicleStatus{0, 6}});
        check(!f.app->safety().armed() && f.backend->snapshot().throttle == 0 &&
              f.app->safety().last_applied_control_seq() == 2, "stale ACTIVE/mismatched token/unknown/runtime-unready faults and SAFE");
    }
    for (const auto result : {backend::SubmitResult::NotReady, backend::SubmitResult::Faulted,
                             backend::SubmitResult::InvalidCommand}) {
        Integrated f; f.online(); f.arm(); f.backend->submit_result = result;
        f.input(protocol::ControlState{2, 20, 0});
        f.expect({protocol::ControlReceived{2}, protocol::VehicleStatus{0, 6}});
        check(!f.app->safety().armed() && f.app->safety().last_applied_control_seq() == 0,
              "failed submission keeps receipt but faults without acceptance");
    }
    // The application has no backend replacement or external event-delivery API.
    // Destroying its exclusive instance drains events; a fresh object cannot
    // inherit old events even when the core's numeric tokens repeat.
    {
        Integrated old; old.online(); old.arm(); old.backend->accept_controls = false;
        old.input(protocol::ControlState{2, 20, 0}); old.expect({protocol::ControlReceived{2}});
        old.backend->accept(old.backend->commands[0]); // leave event queued at teardown
    }
    Integrated fresh; fresh.online(); fresh.arm(); fresh.backend->accept_controls = false;
    fresh.input(protocol::ControlState{2, 20, 0}); fresh.expect({protocol::ControlReceived{2}});
    check(fresh.app->safety().last_applied_control_seq() == 0, "new exclusively owned backend has no old-instance event");
}

void partial_tx_and_required_limit() {
    Integrated f; f.online(); f.arm();
    f.input(protocol::ControlState{2, 30, 0});
    send_script = {1, -EINTR, 2, -EAGAIN}; sends = 0; f.flush();
    check(sends == 4, "bounded partial application TX attempts");
    const auto prefix = f.drain(); check(prefix.size() == 3, "partial receipt prefix");
    f.input(join({protocol::Stop{3, 1}, protocol::Unstop{4}, protocol::ControlState{5, 40, 0}}));
    send_script.clear();
    for (unsigned i = 0; i < 8; ++i) f.flush();
    auto bytes = prefix; const auto rest = f.drain(); bytes.insert(bytes.end(), rest.begin(), rest.end());
    check(bytes == join({protocol::ControlReceived{2}, protocol::VehicleStatus{1, 3},
          protocol::VehicleStatus{0, 4}, protocol::UnstopResult{4, 0},
          protocol::ControlReceived{5}, protocol::VehicleStatus{1, 3}}), "STOP never splices partial receipt or drops prior required events");
    for (unsigned overflow = 0; overflow < 3; ++overflow) {
        Integrated q; q.online();
        q.input(protocol::Unstop{1}); // current frame, deliberately not flushed
        std::vector<protocol::Message> batch;
        for (std::uint32_t i = 2; i <= 17; ++i) batch.emplace_back(protocol::Unstop{i});
        q.input(join(batch));
        check(q.network->authenticated() && q.app->queued_events() == 16, "current + exactly16 required events allowed");
        if (overflow) {
            if (overflow == 1) q.input(protocol::Unstop{18});
            else q.input(protocol::ControlState{18, 40, 0});
            check(q.network->phase() == NetworkPhase::Disconnected && !q.app->safety().armed(), "17th queued event fails and locks");
            check(q.backend->submissions == 0, "failed receipt admission must not release normal backend work");
        } else {
            std::vector<protocol::Message> expected{protocol::UnstopResult{1, 0}};
            for (std::uint32_t i = 2; i <= 17; ++i) expected.emplace_back(protocol::UnstopResult{i, 3});
            q.expect(expected);
        }
    }
    for (const bool progress : {false, true}) {
        Integrated stalled; stalled.online(); stalled.input(protocol::Unstop{1});
        send_script = {1, -EAGAIN}; stalled.flush();
        const auto start = now;
        now = start + 999ms; send_script = {-EAGAIN}; stalled.flush();
        check(stalled.network->authenticated(), "999ms application TX not stalled");
        if (progress) { send_script = {1, -EAGAIN}; stalled.flush(); }
        now = start + 1000ms; send_script = {-EAGAIN}; stalled.flush();
        if (progress) {
            check(stalled.network->authenticated(), "positive progress resets application stall timer");
            now = start + 1999ms; stalled.idle();
        }
        check(stalled.network->failure() == NetworkFailure::TxStall && !stalled.app->safety().armed(), "1000ms no-progress SAFE and close");
    }
    Integrated expired; expired.online(); expired.input(protocol::Unstop{1});
    now += 999ms; expired.backend->accept_controls = false;
    expired.input(protocol::ControlState{2, 30, 0}); // current UNSTOP_RESULT stalled, candidate still fresh
    now += 1ms; expired.backend->accept_controls = true;
    expired.idle();
    check(expired.network->failure() == NetworkFailure::TxStall &&
          expired.app->safety().last_applied_control_seq() == 0 && expired.backend->snapshot().throttle == 0,
          "network TX expiry fences before service can accept a fresh pending command");
}

void invalid_application_inputs() {
    const std::vector<protocol::Message> bad = {protocol::ControlState{0, 0, 0},
        protocol::ControlState{1, 101, 0}, protocol::ControlState{1, 0, -101},
        protocol::Stop{0, 1}, protocol::Stop{0, 3}, protocol::Stop{1, 2},
        protocol::Stop{1, 0}, protocol::Stop{1, 4}, protocol::Unstop{0},
        protocol::ControlReceived{1}, protocol::Telemetry{}, protocol::UnstopResult{1, 0},
        protocol::PeerStatus{2, 0}, protocol::PeerStatus{1, 5}, protocol::ErrorMessage{0, 0}};
    for (const auto& message : bad) {
        Integrated f; f.online(); f.input(join({message, protocol::ControlState{100, 50, 0}}));
        check(f.network->phase() == NetworkPhase::Disconnected && !f.app->safety().armed() &&
              f.backend->submissions == 0 && f.drain().empty(), "invalid enum/range/direction/sequence fails without unauthorized receipt/later dispatch");
    }
    { Integrated f; f.online(); f.input(protocol::ControlState{20, 0, 0}); f.expect({protocol::ControlReceived{20}});
      f.input(protocol::PeerStatus{1, 1}); f.expect({});
      f.input(protocol::ControlState{20, 0, 0}); check(f.network->phase() == NetworkPhase::Disconnected && f.drain().empty(), "duplicate control has no receipt"); }
    for (const bool preauth : {false, true}) {
        for (const auto& message : std::vector<protocol::Message>{protocol::ControlState{1, 0, 0}, protocol::Unstop{1}, protocol::Stop{1, 1}}) {
            Integrated f;
            if (preauth) f.start(); else f.auth();
            f.input(message);
            check(f.network->phase() == NetworkPhase::Disconnected && f.backend->submissions == 0,
                  "no command before authentication or application activation");
        }
    }
    for (unsigned variant = 0; variant < 5; ++variant) {
        Integrated f; f.online(); auto bytes = encode(protocol::ControlState{1, 20, 0});
        if (variant == 0) bytes[0] = 'X';
        if (variant == 1) bytes[4] = 2;
        if (variant == 2) { bytes[6] = 1; bytes[7] = 1; }
        if (variant == 3) bytes[5] = 255;
        if (variant == 4) { bytes[7] = 7; bytes.pop_back(); }
        f.input(bytes);
        check(f.network->phase() == NetworkPhase::Disconnected && f.drain().empty(), "invalid framing/exact length, no receipt");
    }
    // Every CONTROL frame split must complete exactly once; truncated EOF locks.
    for (std::size_t split = 1; split < 16; ++split) {
        Integrated f; f.online(); auto bytes = encode(protocol::ControlState{1, 20, 0});
        f.input(Bytes(bytes.begin(), bytes.begin() + split)); f.expect({});
        f.input(Bytes(bytes.begin() + split, bytes.end())); f.expect({protocol::ControlReceived{1}});
    }
    Integrated eof; eof.controlled(); eof.input(Bytes{'V', 'C', 'T'});
    recv_script = {0}; ready = POLLIN; eof.network->poll_once(0); ready.reset();
    check(eof.network->failure() == NetworkFailure::TruncatedEof && !eof.app->safety().armed(), "truncated EOF immediate SAFE");
}

void event_bounds_and_lifetimes() {
    const auto baseline = fd_count();
    for (unsigned cycle = 0; cycle < 32; ++cycle) {
        Integrated f; f.online(); f.arm(); f.backend->accept_controls = false;
        f.input(protocol::ControlState{2, 20, 0}); // old receipt still in current TX
        f.network->disconnect(); f.peer.reset();
        f.start(); f.response(); f.input(protocol::AuthResult{0});
        f.input(protocol::PeerStatus{1, 1}); f.expect({protocol::VehicleStatus{0, 2}});
        check(!f.app->safety().armed() && f.backend->submissions == 1, "no old pending command or queued receipt across incarnation");
    }
    check(fd_count() == baseline, "integrated socket/core/backend lifetime no fd growth");
    Integrated flood; flood.controlled();
    for (unsigned i = 0; i < 17; ++i) flood.backend->emit(backend::Ready{});
    const auto takes = flood.backend->takes; flood.idle();
    const auto turn_takes = flood.backend->takes - takes;
    flood.expect({protocol::VehicleStatus{0, 6}});
    check(flood.app->last_fault() == backend::FaultCode::EventOverflow &&
          turn_takes <= 20, "bounded backend overflow fail-safe");
    std::cout << "RESOURCE I-03B fd baseline=" << baseline << " cycles=32 reconnect pairs\n";
}
} // namespace

int main() {
    try {
        for (const auto& test : std::vector<std::pair<const char*, std::function<void()>>>{
            {"receipt vs queue/acceptance, locked controls, arm without motion", receipts_arm_acceptance},
            {"two coalesced controls: per-frame real backend progress", coalesced_progress},
            {"STOP/UNSTOP latest SAFE fence, stale STOP, late ACK, Server shutdown", stop_unstop_fences},
            {"missing/stale SAFE confirmation, negative result and deliberate recovery", missing_safe_confirmation},
            {"all five actual ArmResult mappings", arm_result_mapping},
            {"249/250/251ms freshness, nearest deadline, acceptance at expiry", freshness_boundaries},
            {"OFFLINE/EOF/error/send failure, reconnect incarnation/continued sequence", offline_loss_reconnect},
            {"OFFLINE retains ordered results/receipts, fences pending work, new peer sequence", offline_required_ordering},
            {"backend faults/recovery, wrong axes, unresolved acceptance, residual UNSTOP risk", backend_faults_and_inconsistency},
            {"stale active setpoints, tokens, unknown/readiness/submission failures, backend incarnation", stale_active_and_readiness_failures},
            {"partial TX/EAGAIN/EINTR, causal required FIFO, 16/17 limit and 1000ms stall", partial_tx_and_required_limit},
            {"auth/readiness/direction/range/enum/sequence/framing/splits/truncation", invalid_application_inputs},
            {"backend event bounds, owned incarnations, FD lifecycle", event_bounds_and_lifetimes}}) {
            test.second(); std::cout << "PASS I-03B deterministic: " << test.first << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL I-03B deterministic: " << error.what() << '\n'; return 1;
    }
}
