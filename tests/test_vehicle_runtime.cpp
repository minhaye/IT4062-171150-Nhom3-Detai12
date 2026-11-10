// Actual production composition/scheduler, reusing I-03A's linker-only I/O/clock
// fixture and I-03B's single deterministic backend. No scheduler model here.
#define main i03a_network_regression_entry
#include "test_vehicle_network.cpp"
#undef main
#include "vehicle/agent_runtime.hpp"
#include "fake_vehicle_backend.hpp"

namespace {
struct RuntimeFixture : Fixture {
    test::FakeVehicleBackend* backend = nullptr;
    std::unique_ptr<AgentRuntime> runtime;
    explicit RuntimeFixture(int reconnect = 1000, test::FakeVehicleBackend::Lifetime* lifetime = nullptr) {
        network.reset();
        auto owned = std::make_unique<test::FakeVehicleBackend>();
        backend = owned.get(); backend->lifetime = lifetime;
        RuntimeConfig c; c.network = config; c.reconnect = std::chrono::milliseconds(reconnect);
        runtime = std::make_unique<AgentRuntime>(c, observer, std::move(owned));
    }
    ~RuntimeFixture() { runtime.reset(); }
    const AgentApplication& app() const { return runtime->application(); }
    const AgentNetwork& net() const { return runtime->network(); }
    void accept_connection() {
        pollfd pfd{listener.get(), POLLIN, 0};
        check(__real_poll(&pfd, 1, 1000) == 1, "runtime connection ready");
        peer.reset(::accept4(listener.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
        check(bool(peer), "runtime accept");
        ready = POLLOUT; runtime->step(0); ready.reset();
        check(net().phase() == NetworkPhase::WaitChallenge, "runtime establishes socket");
    }
    void start() { check(runtime->start(), "runtime startup"); accept_connection(); }
    void input(const Bytes& bytes) {
        injected_rx.insert(injected_rx.end(), bytes.begin(), bytes.end());
        recv_script = {static_cast<int>(bytes.size()), -EAGAIN};
        ready = POLLIN; runtime->step(0); ready.reset(); recv_script.clear();
    }
    void input(const protocol::Message& message) { input(encode(message)); }
    void flush() { ready = POLLOUT; runtime->step(0); ready.reset(); }
    void idle(int cap = 0) { ready = 0; runtime->step(cap); ready.reset(); }
    void handshake() {
        input(challenge()); flush(); check(drain().size() == 72, "runtime AUTH_RESPONSE");
        input(protocol::AuthResult{0});
        check(net().authenticated() && drain().empty(), "runtime authenticated waiting has no application TX");
    }
    void expect(const std::vector<protocol::Message>& messages) {
        for (unsigned i = 0; i < 8; ++i) flush();
        const auto actual = drain(), expected = join(messages);
        if (actual != expected) {
            std::string detail = "exact runtime full stream; expected:";
            for (const auto byte : expected) detail += " " + std::to_string(byte);
            detail += "; actual:";
            for (const auto byte : actual) detail += " " + std::to_string(byte);
            throw std::runtime_error(detail);
        }
    }
    void online() {
        start(); handshake(); input(protocol::PeerStatus{1, 1}); expect({protocol::VehicleStatus{0, 2}});
        check(!app().safety().armed() && backend->submissions == 0, "ONLINE is not arm");
    }
    void controlled() {
        online(); input(protocol::Unstop{1}); expect({protocol::UnstopResult{1, 0}});
        check(backend->submissions == 0, "UNSTOP OK has no backend control");
        input(protocol::ControlState{2, -40, 15});
        expect({protocol::ControlReceived{2}, protocol::VehicleStatus{1, 3}});
    }
    void advance(std::chrono::milliseconds elapsed) { now += elapsed; idle(); }
};

void cadence_truth_and_freshness() {
    RuntimeFixture f; f.controlled();
    f.advance(99ms); f.expect({});
    f.idle(2000); check(last_timeout == 1, "nearest 100ms publication boundary");
    f.advance(1ms); f.expect({protocol::Telemetry{1, 2, -40, 15}});
    f.advance(100ms); f.expect({protocol::Telemetry{2, 2, -40, 15}});
    f.advance(49ms); check(f.app().safety().armed(), "249ms telemetry does not end control early");
    f.idle(2000); check(last_timeout == 1, "250ms watchdog outranks next telemetry tick");
    f.advance(1ms); f.expect({protocol::VehicleStatus{0, 5}});
    check(f.net().authenticated() && !f.app().safety().armed(), "250ms SAFE retains healthy TCP");
    f.advance(50ms); f.expect({protocol::Telemetry{3, 2, 0, 0}});
    f.input(protocol::ControlState{3, 90, 90}); f.expect({protocol::ControlReceived{3}});
    check(f.backend->submissions == 1, "telemetry cannot arm, refresh watchdog or replay control");
    // Independent fixed reference: 12-byte payload/u32,u32,i16,i16, not struct bytes.
    check(encode(protocol::Telemetry{1, 2, -40, 15}) == Bytes({0x56,0x43,0x54,0x4c,3,8,0,12,
          0,0,0,1,0,0,0,2,0xff,0xd8,0,15}), "exact telemetry golden wire bytes");
}

void queue_is_not_acceptance() {
    RuntimeFixture f; f.online(); f.input(protocol::Unstop{1}); f.expect({protocol::UnstopResult{1, 0}});
    f.backend->accept_controls = false;
    f.input(protocol::ControlState{2, 80, -25}); f.expect({protocol::ControlReceived{2}});
    f.advance(100ms); f.expect({protocol::Telemetry{1, 0, 0, 0}}); // genuinely confirmed prior neutral
    check(f.app().safety().last_applied_control_seq() == 0, "queued/requested is not accepted");
    f.backend->accept(f.backend->commands[0]); f.idle(); f.expect({protocol::VehicleStatus{1, 3}});
    f.advance(100ms); f.expect({protocol::Telemetry{2, 2, 80, -25}});
}

void stop_fault_unknown_recovery() {
    RuntimeFixture f; f.controlled(); f.advance(100ms); // unsent active sample
    f.input(protocol::Stop{3, 1});
    f.expect({protocol::VehicleStatus{0, 4}}); // old zero-byte active sample discarded
    f.advance(100ms); f.expect({protocol::Telemetry{1, 2, 0, 0}});
    f.backend->device_fault(); f.idle(); f.expect({protocol::VehicleStatus{0, 6}});
    f.advance(100ms); f.expect({protocol::Telemetry{2, 2, 0, 0}}); // confirmed neutral despite fault
    f.backend->recover_requested = true; f.idle();
    check(!f.app().safety().armed(), "recovery cannot arm");
    f.advance(100ms); f.expect({protocol::Telemetry{3, 2, 0, 0}});
    for (const bool restorable : {true, false}) {
        RuntimeFixture unknown; unknown.controlled();
        unknown.backend->safe_restores_known = restorable;
        unknown.backend->lose_known_state();
        const auto services = unknown.backend->services;
        unknown.advance(100ms);
        check(unknown.backend->services - services <= 3, "unknown truth bounded service, no wait until success");
        check(!unknown.app().safety().armed() && unknown.app().safety().last_applied_control_seq() == 2,
              "unknown snapshot locks without fake acceptance");
        if (restorable) unknown.expect({protocol::VehicleStatus{0, 6}, protocol::Telemetry{1, 2, 0, 0}});
        else {
            check(unknown.net().phase() == NetworkPhase::Disconnected && unknown.drain().empty() &&
                  !unknown.app().telemetry(), "persistent unknown retires without fabricated telemetry");
        }
    }
    RuntimeFixture pending; pending.controlled(); pending.backend->confirm_safe = false;
    pending.input(protocol::Stop{3, 1}); pending.expect({protocol::VehicleStatus{0, 4}});
    pending.advance(100ms);
    check(pending.net().phase() == NetworkPhase::Disconnected && pending.drain().empty(),
          "zero axes/known flag without latest SafeApplied cannot fabricate confirmation");
    RuntimeFixture initial; initial.backend->safe_restores_known = false; initial.backend->lose_known_state();
    initial.start(); initial.handshake(); initial.input(protocol::PeerStatus{1, 1});
    initial.expect({protocol::VehicleStatus{0, 6}}); initial.advance(100ms);
    check(initial.net().phase() == NetworkPhase::Disconnected && initial.drain().empty(), "startup unknown also has no zero telemetry");
}

void coalescing_and_required_priority() {
    RuntimeFixture f; f.online();
    f.advance(100ms); send_script = {-EAGAIN}; f.flush(); check(f.drain().empty(), "selected zero-byte telemetry");
    f.advance(100ms); f.advance(100ms); // first wire seq1 reserved, latest payload wins
    f.input(protocol::Unstop{1});
    f.expect({protocol::UnstopResult{1, 0}, protocol::Telemetry{1, 0, 0, 0}});
    f.advance(100ms); f.advance(100ms); f.advance(100ms);
    f.expect({protocol::Telemetry{4, 0, 0, 0}}); // now ordinary gaps are legal
    f.advance(450ms); f.expect({protocol::Telemetry{5, 0, 0, 0}}); // one tick, not a catch-up burst
    f.idle(1000); check(last_timeout == 50, "cadence advances past missed ticks");
    {
        RuntimeFixture latest; latest.online(); latest.advance(100ms); // unsent neutral1
        latest.input(protocol::Unstop{1}); latest.input(protocol::ControlState{2, 55, -22});
        latest.advance(100ms);
        latest.expect({protocol::UnstopResult{1, 0}, protocol::ControlReceived{2},
                       protocol::VehicleStatus{1, 3}, protocol::Telemetry{1, 2, 55, -22}});
    }
    // Required FIFO bound is unchanged with selected ordinary telemetry.
    RuntimeFixture q; q.online(); q.advance(100ms); send_script = {-EAGAIN}; q.flush();
    q.input(protocol::Unstop{1});
    std::vector<protocol::Message> batch;
    for (std::uint32_t seq = 2; seq <= 17; ++seq) batch.emplace_back(protocol::Unstop{seq});
    q.input(join(batch));
    check(q.app().queued_events() == 16 && q.net().authenticated(), "current +16 required +one telemetry");
    q.input(protocol::ControlState{18, 40, 0});
    check(q.net().phase() == NetworkPhase::Disconnected && q.backend->submissions == 0,
          "17th receipt fails closed before backend submission");
}

void all_partial_offsets() {
    for (unsigned offset = 1; offset < 20; ++offset) {
        RuntimeFixture f; f.online(); f.advance(100ms);
        send_script = {static_cast<int>(offset), -EINTR, -EAGAIN}; sends = 0; f.flush();
        auto prefix = f.drain(); check(prefix.size() == offset && sends == 3, "partial telemetry bounded transient TX");
        f.advance(100ms); f.advance(100ms);
        f.input(protocol::Unstop{1});
        send_script.clear();
        for (unsigned i = 0; i < 8; ++i) f.flush();
        const auto rest = f.drain(); prefix.insert(prefix.end(), rest.begin(), rest.end());
        check(prefix == join({protocol::Telemetry{1, 0, 0, 0}, protocol::UnstopResult{1, 0},
              protocol::Telemetry{3, 0, 0, 0}}), "started frame never replaced/spliced, required precedes latest");
    }
}

void offline_and_reconnect() {
    for (const unsigned offset : {0U, 1U, 19U}) {
        RuntimeFixture f; f.controlled(); f.advance(100ms);
        if (offset) { send_script = {static_cast<int>(offset), -EAGAIN}; f.flush(); }
        auto prefix = f.drain();
        f.input(protocol::PeerStatus{0, 2});
        f.advance(300ms);
        send_script.clear(); for (unsigned i = 0; i < 8; ++i) f.flush();
        const auto rest = f.drain(); prefix.insert(prefix.end(), rest.begin(), rest.end());
        check(prefix == (offset ? encode(protocol::Telemetry{1, 2, -40, 15}) : Bytes{}),
              "OFFLINE discards unsent telemetry, only already-started sample finishes");
        f.input(protocol::PeerStatus{1, 1}); f.expect({protocol::VehicleStatus{0, 2}});
        f.advance(100ms); f.expect({protocol::Telemetry{offset ? 2U : 1U, 0, 0, 0}});
        check(!f.app().safety().armed(), "Controller replacement keeps Vehicle seq but resets correlation/arm");
    }
    RuntimeFixture f; f.controlled(); f.advance(100ms);
    send_script = {1, -EAGAIN}; f.flush(); check(f.drain().size() == 1, "old partial prefix");
    recv_script = {0}; ready = POLLIN; f.runtime->step(0); ready.reset();
    check(f.net().failure() == NetworkFailure::Eof && !f.app().safety().armed(), "EOF immediate SAFE");
    const auto incarnation = f.net().incarnation(); f.peer.reset(); send_script.clear();
    f.idle(5000); check(last_timeout == 1000, "bounded monotonic reconnect wait");
    f.advance(999ms); check(f.net().incarnation() == incarnation, "no early retry");
    f.advance(1ms); f.accept_connection(); f.handshake();
    check(f.net().incarnation() == incarnation + 1, "fresh authenticated incarnation");
    f.input(protocol::PeerStatus{1, 1}); f.expect({protocol::VehicleStatus{0, 2}});
    f.input(protocol::ControlState{53, 50, 0}); f.expect({protocol::ControlReceived{53}});
    f.advance(100ms); f.expect({protocol::Telemetry{1, 0, 0, 0}});
    check(f.backend->submissions == 1, "reconnect never replays/rearms, continued Controller seq allowed");
}

void stalls_errors_and_sequence_limit() {
    for (const bool progress : {false, true}) {
        RuntimeFixture f; f.online(); f.advance(100ms);
        send_script = {-EAGAIN}; f.flush(); const auto start = now;
        now = start + 999ms; send_script = {-EAGAIN}; f.flush();
        check(f.net().authenticated(), "replacement does not prematurely expire zero-byte telemetry");
        if (progress) { send_script = {1, -EAGAIN}; f.flush(); }
        now = start + 1000ms; send_script = {-EAGAIN}; f.flush();
        if (progress) {
            check(f.net().authenticated(), "positive telemetry progress resets timer");
            now = start + 1999ms; f.idle();
        }
        check(f.net().failure() == NetworkFailure::TxStall, "new snapshots never reset 1000ms no-progress origin");
    }
    for (const int error : {EPIPE, ECONNRESET}) {
        RuntimeFixture f; f.controlled(); f.advance(100ms); send_script = {-error}; f.flush();
        check(f.net().failure() == NetworkFailure::Socket && !f.app().safety().armed() &&
              !f.app().telemetry(), "telemetry socket error fences and retires outbox");
    }
    TelemetrySequence initial;
    check(initial.next() == 1 && initial.next() == 2, "production sequence starts1 increases");
    TelemetrySequence limit(UINT32_MAX - 1);
    check(limit.next() == UINT32_MAX && !limit.next() && !limit.next(), "production allocation never wraps to0");
}

void lifetime_config_shutdown() {
    const auto baseline = fd_count();
    test::FakeVehicleBackend::Lifetime lifetime;
    for (unsigned i = 0; i < 20; ++i) {
        RuntimeFixture f(1000, &lifetime); f.controlled();
        f.runtime->request_shutdown(); f.runtime->request_shutdown(); f.runtime->step(0);
        check(f.runtime->finished() && f.runtime->exit_code() == 0 && f.backend->stopped &&
              f.backend->snapshot().throttle == 0, "idempotent controlled shutdown confirms neutral and closes");
    }
    check(lifetime.initialized == 20 && lifetime.shutdown == 20 && lifetime.destroyed == 20 &&
          lifetime.shutdown_neutral && fd_count() == baseline, "construction/destruction and fd lifetime exactly once");
    {
        test::FakeVehicleBackend::Lifetime abnormal;
        {
            RuntimeFixture f(1000, &abnormal); f.controlled();
            f.backend->accept_controls = false;
            f.input(protocol::ControlState{3, 70, 10}); // pending command/current receipt at destructor
        }
        check(abnormal.shutdown == 1 && abnormal.destroyed == 1 && abnormal.shutdown_neutral &&
              fd_count() == baseline, "abnormal destructor fences pending work, closes fd and backend once");
    }
    {
        reset_seams(); environment();
        char executable[] = "agent", id[] = "--id", value[] = "vehicle_01";
        char flag[] = "--backend", backend[] = "simulated";
        char* argv[] = {executable, id, value, flag, backend};
        RuntimeConfig config;
        check(parse_runtime_config(5, argv, config) && config.network.host == "127.0.0.1" &&
              config.network.port == 9000 && config.network.connect_timeout == 5000ms &&
              config.network.auth_timeout == 7000ms && config.reconnect == 1000ms && agent_fd == -1,
              "actual runtime parser agrees with all contracted defaults without sockets");
        Recorder observer;
        bool refused = false;
        try { AgentRuntime runtime(config, observer, nullptr); }
        catch (const std::invalid_argument&) { refused = true; }
        check(refused, "missing injected backend cannot construct production runtime");
    }
    RuntimeFixture timeout; timeout.online(); timeout.backend->confirm_safe = false;
    timeout.runtime->request_shutdown(); timeout.runtime->step(2000);
    check(!timeout.runtime->finished() && last_timeout == 1000, "shutdown has bounded1000ms deadline");
    now += 1000ms; timeout.runtime->step(0);
    check(timeout.runtime->finished() && timeout.runtime->exit_code() == 1 && timeout.backend->stopped,
          "unconfirmed SAFE shutdown cleans up and cannot report clean success");
    {
        RuntimeFixture rejected; rejected.start(); rejected.input(challenge()); rejected.flush(); rejected.drain();
        rejected.input(protocol::AuthResult{2}); rejected.runtime->step(0);
        check(rejected.runtime->finished() && rejected.runtime->exit_code() == 2, "auth rejection terminal, no credential retry");
    }
    {
        RuntimeFixture disabled(0); disabled.start();
        recv_script = {0}; ready = POLLIN; disabled.runtime->step(0); ready.reset(); disabled.runtime->step(0);
        check(disabled.runtime->finished() && disabled.runtime->exit_code() == 1, "reconnect0 disables retry");
    }
    {
        RuntimeFixture invalid; ::unsetenv("VCTL_PSK_HEX");
        check(!invalid.runtime->start() && agent_fd == -1, "invalid startup cannot create socket");
        invalid.runtime->step(0); check(invalid.runtime->exit_code() == 2, "startup config exit2");
    }
    std::cout << "RESOURCE I-03C owned runtime cycles=20 fd baseline=" << baseline << " (deterministic lifecycle)\n";
}
}

int main() {
    try {
        for (const auto& test : std::vector<std::pair<const char*, std::function<void()>>>{
            {"100ms boundary/golden bytes and independent249/250ms freshness", cadence_truth_and_freshness},
            {"network receipt vs genuine backend acceptance and confirmed prior neutral", queue_is_not_acceptance},
            {"STOP/SAFE, fault/recovery, unknown snapshots and bounded retirement", stop_fault_unknown_recovery},
            {"latest zero-byte coalescing, missed ticks, required priority/16+1 bound", coalescing_and_required_priority},
            {"all telemetry partial offsets1..19, EINTR/EAGAIN, no splice/starvation", all_partial_offsets},
            {"OFFLINE and EOF/reconnect discard, auth session seq reset, no rearm/replay", offline_and_reconnect},
            {"no-progress stall, socket errors, sequence exhaustion without wrap", stalls_errors_and_sequence_limit},
            {"runtime startup, auth rejection, retry0, bounded shutdown and owned resource lifetime", lifetime_config_shutdown}}) {
            test.second(); std::cout << "PASS I-03C deterministic: " << test.first << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL I-03C deterministic: " << error.what() << '\n'; return 1;
    }
}
