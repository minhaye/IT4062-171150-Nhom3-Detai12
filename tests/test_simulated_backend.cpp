// Actual production backend/application/runtime. Reuse only I-03A's linker-only
// clock/I/O fixture, not FakeVehicleBackend or a duplicate backend/safety model.
#define main i03a_network_regression_entry
#include "test_vehicle_network.cpp"
#undef main
#include "backends/simulated_backend.hpp"
#include "vehicle/agent_runtime.hpp"
#include <type_traits>

namespace {
using backend::SimulatedBackend;
static_assert(!std::is_copy_constructible_v<SimulatedBackend>);
static_assert(std::is_nothrow_default_constructible_v<SimulatedBackend>);

template<class T> T event(SimulatedBackend& backend) {
    const auto value = backend.take_event();
    check(value && std::holds_alternative<T>(*value), "exact backend event type/order");
    return std::get<T>(*value);
}
void neutral(const backend::Snapshot& s, std::uint64_t fence) {
    check(s.applied_known && !s.safe_pending && !s.active_control &&
          s.throttle == 0 && s.steering == 0 && s.last_safe_request_id == fence,
          "coherent confirmed neutral/latest fence");
}
void startup(SimulatedBackend& b) {
    b.initialize(now); b.request_safe({1, backend::SafeCause::Startup}, now); b.service(now);
    check(event<backend::SafeApplied>(b).request_id == 1, "startup SafeApplied identity");
    event<backend::Ready>(b);
    check(!b.take_event() && !b.next_deadline(), "startup drains to quiescent");
    neutral(b.snapshot(), 1);
    check(b.snapshot().ready && !b.snapshot().faulted, "healthy startup readiness");
}
void accepted(SimulatedBackend& b, const backend::Command& c) {
    const auto a = event<backend::Accepted>(b);
    const auto s = b.snapshot();
    check(a.token.sequence == c.sequence && a.token.epoch == c.epoch &&
          a.throttle == c.throttle && a.steering == c.steering && s.ready && !s.faulted &&
          s.applied_known && !s.safe_pending && s.active_control &&
          s.active_control->sequence == c.sequence && s.active_control->epoch == c.epoch &&
          s.throttle == c.throttle && s.steering == c.steering,
          "acceptance exact token/axes and authoritative applied snapshot");
}
void initialization_and_validation() {
    SimulatedBackend b;
    auto s = b.snapshot();
    check(!s.ready && !s.faulted && !s.applied_known && s.safe_pending && !s.active_control &&
          s.last_safe_request_id == 0 && !b.take_event() && !b.next_deadline(), "initial unknown is not neutral proof");
    check(b.submit_control({1, 1, 1, 1}, now) == backend::SubmitResult::NotReady, "pre-init refused");
    b.initialize(now); b.initialize(now); b.service(now);
    check(!b.snapshot().ready && !b.snapshot().applied_known && !b.take_event() && !b.next_deadline(),
          "initialize/service alone never fabricates Ready/acceptance");
    b.request_safe({1, backend::SafeCause::Startup}, now);
    s = b.snapshot();
    check(!s.ready && s.applied_known && s.safe_pending && s.last_safe_request_id == 0 &&
          !b.take_event() && b.next_deadline() == now, "SAFE immediate logical effect not event confirmation");
    check(b.submit_control({1, 1, 1, 1}, now) == backend::SubmitResult::NotReady, "pending startup SAFE refuses control");
    b.service(now);
    event<backend::SafeApplied>(b); event<backend::Ready>(b);
    for (const auto& c : std::vector<backend::Command>{{0, 0, 0, 1}, {1, 0, 0, 0},
             {1, 101, 0, 1}, {1, -101, 0, 1}, {1, 0, 101, 1}, {1, 0, -101, 1}})
        check(b.submit_control(c, now) == backend::SubmitResult::InvalidCommand, "invalid token/axes rejected without clamp");
    check(!b.take_event() && !b.next_deadline(), "invalid commands admit no work");
}
void queued_and_bounded_latest() {
    SimulatedBackend b; startup(b);
    const backend::Command first{20, -100, 100, 73}, second{21, 40, -30, 73};
    check(b.submit_control(first, now) == backend::SubmitResult::Queued, "admitted first Queued");
    neutral(b.snapshot(), 1);
    check(!b.take_event() && b.next_deadline() == now, "Queued does not accept/change truth");
    check(b.submit_control(second, now) == backend::SubmitResult::Queued, "admitted second Queued");
    b.service(now); accepted(b, first);
    check(!b.take_event() && b.next_deadline() == now, "only one acceptance per bounded turn");
    b.service(now); accepted(b, second);
    check(!b.take_event() && !b.next_deadline(), "second consecutive turn resolves second control");
    const backend::Command head{22, 7, 8, 73};
    check(b.submit_control(head, now) == backend::SubmitResult::Queued, "head admitted");
    for (std::uint32_t i = 23; i <= 10000; ++i)
        check(b.submit_control({i, -5, 6, 73}, now) == backend::SubmitResult::Queued, "latest bounded admission");
    b.service(now); accepted(b, head);
    check(!b.take_event(), "no superseded pending acceptances");
    b.service(now); accepted(b, {10000, -5, 6, 73});
    for (unsigned i = 0; i < 10000; ++i) b.service(now);
    check(!b.take_event() && !b.next_deadline(), "no unbounded backlog or idle scheduled spin");
}
void safe_fences_and_retired_events() {
    SimulatedBackend b; startup(b);
    b.submit_control({20, 90, -50, 73}, now); b.service(now); // intentionally undrained Accepted
    b.submit_control({21, 80, -40, 73}, now); b.submit_control({22, 70, -30, 73}, now);
    b.request_safe({2, backend::SafeCause::Stop}, now);
    auto s = b.snapshot();
    check(s.throttle == 0 && s.steering == 0 && !s.active_control && s.safe_pending &&
          s.last_safe_request_id == 1, "SAFE immediately cancels active/inflight/latest, confirmation separate");
    check(b.submit_control({23, 10, 10, 74}, now) == backend::SubmitResult::NotReady, "no normal release across pending SAFE");
    b.request_safe({3, backend::SafeCause::Stop}, now);
    b.request_safe({2, backend::SafeCause::Stop}, now); // obsolete cannot replace latest
    b.request_safe({0, backend::SafeCause::Stop}, now);
    const auto retired = event<backend::Accepted>(b);
    check(retired.token.sequence == 20 && !b.snapshot().active_control, "retired event cannot change neutral truth");
    b.service(now); check(event<backend::SafeApplied>(b).request_id == 3, "unresolved SAFE combines into latest fence only");
    neutral(b.snapshot(), 3);
    b.request_safe({4, backend::SafeCause::Stop}, now); b.service(now);
    b.request_safe({5, backend::SafeCause::Stop}, now);
    check(event<backend::SafeApplied>(b).request_id == 4 && b.snapshot().safe_pending &&
          b.snapshot().last_safe_request_id == 4, "old queued SAFE event is not latest confirmation");
    b.service(now); check(event<backend::SafeApplied>(b).request_id == 5, "latest SAFE confirmed separately");
    neutral(b.snapshot(), 5);
    for (unsigned i = 0; i < 10; ++i) b.service(now);
    check(!b.take_event() && !b.next_deadline(), "pre-SAFE controls never return later");
    // New session sequence reuse is legal; backend does not replace core policy.
    b.submit_control({1, 0, 0, 75}, now); b.service(now); accepted(b, {1, 0, 0, 75});
    check(bool(b.snapshot().active_control), "accepted zero control retains token, distinct from SAFE");
}
void fault_recovery_and_overflow() {
    for (bool overflow : {false, true}) {
        SimulatedBackend b; startup(b);
        if (overflow) {
            for (std::uint32_t i = 1; i <= 16; ++i) {
                b.submit_control({i, 50, -1, 73}, now); b.service(now);
            }
            check(!b.snapshot().faulted && b.snapshot().active_control->sequence == 16, "exactly16 events allowed");
            b.submit_control({17, 100, 100, 73}, now); b.service(now);
        } else {
            b.submit_control({20, 50, -1, 73}, now); b.service(now);
            event<backend::Accepted>(b);
            b.submit_control({21, 60, -1, 73}, now);
            b.request_safe({2, backend::SafeCause::BackendFault}, now);
        }
        auto s = b.snapshot();
        check(s.faulted && !s.ready && s.applied_known && !s.active_control && s.throttle == 0 &&
              s.steering == 0 && s.safe_pending, "fault inhibits/neutralizes consistently");
        check(b.submit_control({30, 70, 10, 73}, now) == backend::SubmitResult::Faulted, "fault-period command not queued");
        b.service(now); // fault delivery is mandatory before recovery
        const auto f = event<backend::Fault>(b);
        check(f.code == (overflow ? backend::FaultCode::EventOverflow : backend::FaultCode::DeviceFault), "explicit reserved fault diagnostic");
        check(!b.take_event(), "overflow quarantines pre-fault events, no acceptance after overflow fault");
        b.request_safe({3, backend::SafeCause::BackendFault}, now); b.service(now);
        check(event<backend::SafeApplied>(b).request_id == 3, "latest post-fault SAFE confirmed");
        neutral(b.snapshot(), 3);
        check(b.snapshot().faulted && !b.snapshot().ready && !b.take_event(), "SafeApplied alone does not recover");
        b.service(now); event<backend::Recovered>(b);
        neutral(b.snapshot(), 3);
        check(b.snapshot().ready && !b.snapshot().faulted && !b.take_event() && !b.next_deadline(), "separate neutral/readiness recovery with no replay");
        b.service(now); check(!b.take_event(), "no recovered normal replay");
        b.submit_control({31, -100, -100, 74}, now); b.service(now); accepted(b, {31, -100, -100, 74});
    }
    // Overflow on startup/SafeApplied also fails safely, not just on Accepted.
    SimulatedBackend b; startup(b);
    for (std::uint64_t id = 2; id <= 18; ++id) {
        b.request_safe({id, backend::SafeCause::Stop}, now); b.service(now);
    }
    check(event<backend::Fault>(b).code == backend::FaultCode::EventOverflow, "SAFE event saturation reserves fault");
    check(b.snapshot().faulted && b.snapshot().last_safe_request_id == 17 && b.snapshot().safe_pending,
          "overflow never claims undeliverable fence confirmation");
    SimulatedBackend retired; startup(retired);
    retired.submit_control({20, 80, -80, 73}, now); retired.service(now);
    retired.request_safe({2, backend::SafeCause::BackendFault}, now);
    check(event<backend::Accepted>(retired).token.sequence == 20 &&
          !retired.snapshot().active_control && retired.snapshot().faulted,
          "ordinary fault preserves preceding event identity/causal FIFO without restoring motion");
    event<backend::Fault>(retired); // ordinary fault follows earlier retired notifications
    retired.service(now); event<backend::SafeApplied>(retired);
    neutral(retired.snapshot(), 2);
    retired.service(now); event<backend::Recovered>(retired);
}

// Test-only delivery impairment, forwarding ALL logical work to the production
// implementation. Optional B04 scheduling injections default to no impairment.
class ImpairedDelivery final : public backend::VehicleHardwareInterface {
public:
    SimulatedBackend real;
    bool suppress_safe = false, stale_safe = false;
    bool hold_accepted = false, release_on_safe = false;
    std::optional<backend::Event> withheld;
    // TEST ONLY: no physics or asynchronous adapter implementation.
    std::chrono::milliseconds acceptance_delay{0}, safe_delay{0}, service_cost{0};
    std::optional<backend::TimePoint> accept_at, safe_at;
    unsigned submissions = 0, services = 0, shutdowns = 0;
    void initialize(backend::TimePoint t) noexcept override { real.initialize(t); }
    backend::SubmitResult submit_control(const backend::Command& c, backend::TimePoint t) noexcept override {
        const auto result = real.submit_control(c, t);
        if (result == backend::SubmitResult::Queued) {
            ++submissions;
            if (!accept_at) accept_at = t + acceptance_delay;
        }
        return result;
    }
    void request_safe(backend::SafeRequest r, backend::TimePoint t) noexcept override {
        real.request_safe(r, t);
        accept_at.reset();
        safe_at = t + safe_delay;
        // Release only AFTER dispatch has requested SAFE. Releasing before step()
        // would correctly deliver in its pre-I/O service turn, before STOP exists.
        if (release_on_safe) { hold_accepted = false; release_on_safe = false; }
    }
    void service(backend::TimePoint t) noexcept override {
        ++services;
        now += service_cost; // deterministic callback cost, not CPU measurement
        if ((safe_at && t < *safe_at) || (accept_at && t < *accept_at)) return;
        real.service(t);
        safe_at.reset(); accept_at.reset();
    }
    std::optional<backend::Event> take_event() noexcept override {
        if (withheld && !hold_accepted) {
            const auto e = withheld; withheld.reset(); return e;
        }
        const auto e = real.take_event();
        if (e && hold_accepted && std::holds_alternative<backend::Accepted>(*e)) {
            withheld = e; return std::nullopt;
        }
        if (e && std::holds_alternative<backend::SafeApplied>(*e)) {
            if (suppress_safe) return std::nullopt;
            if (stale_safe) return backend::SafeApplied{1};
        }
        return e;
    }
    backend::Snapshot snapshot() const noexcept override { return real.snapshot(); }
    std::optional<backend::TimePoint> next_deadline() const noexcept override {
        auto deadline = real.next_deadline();
        if (deadline && safe_at && *deadline < *safe_at) deadline = safe_at;
        if (deadline && accept_at && *deadline < *accept_at) deadline = accept_at;
        return deadline;
    }
    void shutdown(backend::TimePoint t) noexcept override {
        ++shutdowns;
        real.shutdown(t);
        withheld.reset(); accept_at.reset(); safe_at.reset();
    }
};

struct ProductionRuntime : Fixture {
    ImpairedDelivery* backend;
    std::unique_ptr<AgentRuntime> runtime;
    ProductionRuntime() {
        network.reset();
        auto owned = std::make_unique<ImpairedDelivery>(); backend = owned.get();
        RuntimeConfig c; c.network = config; c.backend = "simulated";
        runtime = std::make_unique<AgentRuntime>(c, observer, std::move(owned));
    }
    ~ProductionRuntime() { runtime.reset(); }
    const AgentApplication& app() const { return runtime->application(); }
    void input(const Bytes& bytes) {
        injected_rx.insert(injected_rx.end(), bytes.begin(), bytes.end());
        recv_script = {static_cast<int>(bytes.size()), -EAGAIN};
        ready = POLLIN; runtime->step(0); ready.reset(); recv_script.clear();
    }
    void input(const protocol::Message& m) { input(encode(m)); }
    void idle() { ready = 0; runtime->step(0); ready.reset(); }
    void expect(const std::vector<protocol::Message>& messages) {
        for (unsigned i = 0; i < 8; ++i) { ready = POLLOUT; runtime->step(0); ready.reset(); }
        const auto actual = drain(), expected = join(messages);
        if (actual != expected) {
            std::string detail = "production runtime exact required/telemetry stream; expected:";
            for (const auto byte : expected) detail += " " + std::to_string(byte);
            detail += "; actual:";
            for (const auto byte : actual) detail += " " + std::to_string(byte);
            throw std::runtime_error(detail);
        }
    }
    void activate() {
        check(runtime->start(), "production injected runtime starts");
        pollfd pfd{listener.get(), POLLIN, 0};
        check(__real_poll(&pfd, 1, 1000) == 1, "runtime connection ready");
        peer.reset(::accept4(listener.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
        check(bool(peer), "accept runtime connection");
        ready = POLLOUT; runtime->step(0); ready.reset();
        input(challenge());
        for (unsigned i = 0; i < 4; ++i) { ready = POLLOUT; runtime->step(0); ready.reset(); }
        check(drain().size() == 72, "actual runtime auth response");
        input(protocol::AuthResult{0}); expect({});
        input(protocol::PeerStatus{1, 1}); expect({protocol::VehicleStatus{0, 2}});
    }
    void controlled() {
        activate(); input(protocol::Unstop{1}); expect({protocol::UnstopResult{1, 0}});
        neutral(backend->snapshot(), backend->snapshot().last_safe_request_id);
        check(app().safety().armed() && !backend->snapshot().active_control, "UNSTOP alone never applies command");
        input(join({protocol::ControlState{20, 10, -10}, protocol::ControlState{21, 20, -20}}));
        expect({protocol::ControlReceived{20}, protocol::VehicleStatus{1, 3}, protocol::ControlReceived{21}});
        check(app().safety().last_applied_control_seq() == 21 && !app().last_fault() &&
              backend->snapshot().active_control->sequence == 21 && backend->snapshot().throttle == 20,
              "production per-frame acceptance resolves two controls in one parser feed");
    }
};
void application_safe_gate() {
    ProductionRuntime f; f.controlled();
    f.input(join({protocol::Stop{22, 1}, protocol::Unstop{23}}));
    f.expect({protocol::VehicleStatus{0, 4}, protocol::UnstopResult{23, 0}});
    neutral(f.backend->snapshot(), f.backend->snapshot().last_safe_request_id);
    check(f.app().safety().armed() && f.app().safety().last_applied_control_seq() == 21 &&
          !f.app().last_fault(), "real application STOP immediately followed by UNSTOP confirms latest fence");
    now += 100ms; f.idle(); f.expect({protocol::Telemetry{1, 21, 0, 0}});
    {
        ProductionRuntime late; late.controlled();
        late.backend->hold_accepted = true;
        late.input(protocol::ControlState{22, 80, -80}); late.expect({protocol::ControlReceived{22}});
        check(late.backend->withheld.has_value() && late.app().safety().last_applied_control_seq() == 21 &&
              late.backend->snapshot().active_control->sequence == 22,
              "test holds a genuine production acceptance, not a fabricated token");
        late.backend->release_on_safe = true;
        late.input(join({protocol::Stop{23, 1}, protocol::Unstop{24}}));
        late.expect({protocol::VehicleStatus{0, 4}, protocol::UnstopResult{24, 0}});
        std::cout << "TRACE delayed production event: applied=" << late.app().safety().last_applied_control_seq()
                  << " fault=" << late.app().last_fault().has_value()
                  << " active=" << late.backend->snapshot().active_control.has_value()
                  << " withheld=" << late.backend->withheld.has_value() << '\n';
        check(!late.backend->withheld && !late.app().last_fault() &&
              late.app().safety().last_applied_control_seq() == 21 && !late.backend->snapshot().active_control,
              "late genuine pre-SAFE acceptance cannot resurrect motion/correlation across real Agent gate");
    }
    for (bool stale : {false, true}) {
        ProductionRuntime negative; negative.controlled();
        negative.backend->suppress_safe = !stale; negative.backend->stale_safe = stale;
        negative.input(join({protocol::Stop{22, 1}, protocol::Unstop{23}}));
        negative.expect({protocol::VehicleStatus{0, 4}, protocol::UnstopResult{23, 2}});
        check(!negative.app().safety().armed() && negative.app().safety().last_applied_control_seq() == 21,
              "missing/outdated SafeApplied cannot arm even with production neutral snapshot");
        now += 100ms; negative.idle();
        check(!negative.app().healthy() && !negative.app().telemetry(),
              "missing/outdated SAFE confirmation still retires at required sample");
        negative.backend->suppress_safe = negative.backend->stale_safe = false;
    }
}
void application_timeout_loss_recovery_shutdown() {
    const auto baseline = fd_count();
    for (unsigned cycle = 0; cycle < 20; ++cycle) {
        ProductionRuntime f; f.controlled();
        now += 249ms; f.idle();
        check(f.app().safety().armed(), "production backend remains controlled at249ms");
        now += 1ms; f.idle();
        check(!f.app().safety().armed() && f.app().safety().status().reason == 5 &&
              f.runtime->network().authenticated(), "production SAFE exactly250ms with TCP retained");
        neutral(f.backend->snapshot(), f.backend->snapshot().last_safe_request_id);
        f.expect({protocol::VehicleStatus{0, 5}}); // old unsent active sample invalidated
        f.input(protocol::ControlState{22, 90, 90}); f.expect({protocol::ControlReceived{22}});
        check(!f.backend->snapshot().active_control, "locked control receipt never actuates");
        f.input(protocol::Unstop{23}); f.expect({protocol::UnstopResult{23, 0}});
        f.input(protocol::ControlState{24, 50, 10}); f.expect({protocol::ControlReceived{24}, protocol::VehicleStatus{1, 3}});
        // Existing interface cause exercises the real backend fault/recovery path.
        const auto fence = f.backend->snapshot().last_safe_request_id;
        f.backend->request_safe({fence + 1, backend::SafeCause::BackendFault}, now);
        f.idle(); f.expect({protocol::VehicleStatus{0, 6}});
        f.idle(); f.idle();
        check(!f.app().safety().armed() && !f.backend->snapshot().active_control &&
              f.backend->snapshot().ready && !f.backend->snapshot().faulted, "real backend recovers through Agent without arm/replay");
        f.input(protocol::Unstop{25}); f.expect({protocol::UnstopResult{25, 0}});
        f.input(protocol::ControlState{26, 60, -10}); f.expect({protocol::ControlReceived{26}, protocol::VehicleStatus{1, 3}});
        recv_script = {0}; ready = POLLIN; f.runtime->step(0); ready.reset();
        check(!f.app().safety().armed() && f.backend->snapshot().throttle == 0 &&
              f.backend->snapshot().steering == 0, "definitive EOF immediately neutralizes without250ms/STOP");
        f.runtime->request_shutdown(); f.runtime->request_shutdown(); f.runtime->step(0);
        check(f.runtime->finished() && f.runtime->exit_code() == 0 && !f.backend->snapshot().ready,
              "runtime exclusive ownership and confirmed SAFE bounded idempotent shutdown");
    }
    check(fd_count() == baseline, "production runtime cycles have no FD growth");
    SimulatedBackend b; startup(b); b.submit_control({1, 100, -100, 73}, now); b.service(now);
    b.shutdown(now); b.shutdown(now); b.initialize(now); b.service(now);
    check(!b.snapshot().ready && b.snapshot().applied_known && !b.snapshot().active_control &&
          b.snapshot().throttle == 0 && b.snapshot().steering == 0 && !b.take_event() && !b.next_deadline() &&
          b.submit_control({2, 50, 50, 74}, now) == backend::SubmitResult::NotReady,
          "shutdown direct while active is neutral/idempotent, invalidates delivery and reinitialize");
    std::cout << "RESOURCE I-03D production runtime cycles=20 fd baseline=" << baseline << " after=" << fd_count() << '\n';
}
}

#ifdef VCTL_BACKEND_FIXTURE_ONLY
int i03d_backend_regression_entry() {
#else
int main() {
#endif
    try {
        for (const auto& test : std::vector<std::pair<const char*, std::function<void()>>>{
             {"initial unknown, startup SAFE-before-Ready, defensive eligibility", initialization_and_validation},
             {"Queued != Accepted, exact token/axes, two turns,10000 latest submissions/bounded idle", queued_and_bounded_latest},
             {"immediate SAFE, pending cancellation, retired Accepted, latest/old fences, zero control token", safe_fences_and_retired_events},
             {"fault latch,16/17 overflow, reserved Fault, separate neutral recovery/no replay", fault_recovery_and_overflow},
             {"real application coalesced controls, STOP/UNSTOP, missing/stale confirmation negatives", application_safe_gate},
             {"real runtime249/250ms, EOF, fault/recovery, ownership,20 lifetimes/idempotent shutdown", application_timeout_loss_recovery_shutdown}}) {
            test.second(); std::cout << "PASS I-03D production backend: " << test.first << '\n';
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL I-03D production backend: " << e.what() << '\n'; return 1;
    }
}
