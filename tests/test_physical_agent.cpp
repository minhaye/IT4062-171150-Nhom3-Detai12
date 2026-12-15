// OBSERVATIONAL probe (not part of `make test`): production AgentApplication + PhysicalBackend + scripted
// fake bridge over real loopback TCP, with a delayed (BLE-like) device ACK. It measures what the unchanged
// HW01 Agent core does with telemetry sampling while a physical SAFE confirmation is still outstanding.
// Clock is the real steady clock; results depend on scheduling, so this prints measurements and only
// asserts prerequisites.
#include "backends/physical_backend.hpp"
#include "fake_physical_bridge.hpp"
#include "vehicle/agent_application.hpp"

#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

using namespace vctl;
using namespace vctl::vehicle;
using fakebridge::FakeBridge;
using namespace std::chrono_literals;

namespace {
int prerequisite_failures = 0;
void need(bool ok, const char* what) {
    if (!ok) { ++prerequisite_failures; std::cerr << "PREREQUISITE FAILED: " << what << "\n"; }
}

struct AgentFx {
    FakeBridge bridge;
    backend::PhysicalBackend* physical = nullptr;
    std::unique_ptr<AgentApplication> app;
    std::uint32_t seq = 1;
    int telemetry_samples = 0;
    std::int16_t last_telemetry_throttle = -1;
    bool online_survived = true;

    explicit AgentFx(std::chrono::milliseconds delay) {
        bridge.delay = delay;
        bridge.open();
        backend::PhysicalConfig cfg;
        cfg.port = bridge.port;
        cfg.reconnect_delay = 50ms;
        auto b = std::make_unique<backend::PhysicalBackend>(cfg);
        physical = b.get();
#ifdef VCTL_SAFE_GRACE_MS   // only with the proposed opt-in grace (docs/PROPOSAL_SAFE_CONFIRMATION_GRACE.md)
        app = std::make_unique<AgentApplication>(std::move(b), std::chrono::milliseconds(VCTL_SAFE_GRACE_MS));
#else
        app = std::make_unique<AgentApplication>(std::move(b));
#endif
    }
    // The Agent reaches the Server and the Controller goes ONLINE only after the backend is ready (as in practice).
    void online() {
        app->network_event({NetworkEventKind::Connected, 1, 0, NetworkPhase::WaitChallenge});
        app->network_event({NetworkEventKind::Authenticated, 1, 0, NetworkPhase::AuthenticatedWaiting});
        NetworkEvent online{NetworkEventKind::PeerStatus, 1, 1, NetworkPhase::PeerOnline};
        online.code = 1;
        app->network_event(online);
    }
    void pump(std::chrono::milliseconds span) {
        const auto end = backend::Clock::now() + span;
        while (backend::Clock::now() < end) {
            bridge.service(backend::Clock::now());
            app->service();
            while (app->take_required()) {}
            if (const auto t = app->telemetry()) {          // emulate the network taking the sample
                ++telemetry_samples;
                last_telemetry_throttle = t->applied_throttle;
                app->telemetry_started(t->telemetry_seq);
            }
            std::this_thread::sleep_for(500us);
        }
    }
    bool ready() { return physical->snapshot().ready && app->healthy(); }
    bool arm() {
        for (int i = 0; i < 400 && !ready(); ++i) pump(5ms);
        if (!ready()) return false;
        online();
        for (int i = 0; i < 400 && app->healthy() && !app->shutdown_safe(); ++i) pump(5ms);
        online_survived = app->healthy();
        if (!online_survived) return false;
        app->dispatch(protocol::Unstop{1});
        return app->safety().armed();
    }
    // Operator-like 20 Hz CONTROL_STATE stream for `span`.
    void drive(std::chrono::milliseconds span, std::int16_t throttle) {
        const auto end = backend::Clock::now() + span;
        while (backend::Clock::now() < end && app->healthy()) {
            app->dispatch(protocol::ControlState{++seq, throttle, 0});
            pump(50ms);
        }
    }
};

struct Outcome { bool healthy; bool faulted; bool safe; int samples_after; };

Outcome stop_at_phase(std::chrono::milliseconds delay, int phase_ms) {
    AgentFx f(delay);
    if (!f.arm()) return {f.app->healthy(), f.app->last_fault().has_value(), false, -1};
    f.drive(1200ms, 60);
    need(f.app->healthy() && !f.app->last_fault() && f.app->safety().last_applied_control_seq() > 1,
         "steady driving accepted before STOP");
    f.pump(std::chrono::milliseconds(phase_ms));          // shift STOP against the 100 ms telemetry phase
    f.app->dispatch(protocol::Stop{++f.seq, 1});
    f.telemetry_samples = 0;
    f.pump(900ms);
    return {f.app->healthy(), f.app->last_fault().has_value(), f.app->shutdown_safe(), f.telemetry_samples};
}
} // namespace

int main() {
    for (const auto delay : {20ms, 90ms}) {
        AgentFx f(delay);
        const bool armed = f.arm();
        std::cout << "ONLINE delay=" << delay.count() << "ms session_survived_peer_online_SAFE=" << f.online_survived << " armed=" << armed << "\n";
        if (!armed) continue;
        f.drive(2000ms, 60);
        const auto applied = f.app->safety().last_applied_control_seq();
        std::cout << "STEADY delay=" << delay.count() << "ms healthy=" << f.app->healthy()
                  << " fault=" << (f.app->last_fault() ? 1 : 0) << " last_applied_seq=" << applied
                  << " telemetry_samples=" << f.telemetry_samples << " last_applied_throttle=" << f.last_telemetry_throttle
                  << " (controls sent=" << f.seq - 1 << ")\n";
    }
    for (const auto delay : {0ms, 20ms, 40ms, 90ms, 160ms}) {
        int retired = 0, faulted = 0, total = 0;
        for (int phase = 0; phase < 100; phase += 10) {
            const auto o = stop_at_phase(delay, phase);
            ++total; retired += !o.healthy; faulted += o.faulted;
            std::cout << "  STOP delay=" << delay.count() << "ms phase=" << phase << "ms -> healthy=" << o.healthy
                      << " fault=" << o.faulted << " shutdown_safe=" << o.safe << " telemetry_after=" << o.samples_after << "\n";
        }
        std::cout << "STOP-SUMMARY delay=" << delay.count() << "ms session_retired=" << retired << "/" << total
                  << " fault_raised=" << faulted << "/" << total << "\n";
    }
    if (prerequisite_failures) { std::cerr << "probe prerequisites failed\n"; return 1; }
    return 0;
}
