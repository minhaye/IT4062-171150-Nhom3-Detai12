// Production AgentApplication and PhysicalBackend over loopback with a scripted
// bridge. Exact ACK timing is observational. Assertions cover safety and liveness.
#include "backends/physical_backend.hpp"
#include "fake_physical_bridge.hpp"
#include "vehicle/agent_application.hpp"

#include <algorithm>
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

    explicit AgentFx(std::chrono::milliseconds delay, bool start_bridge = true) {
        bridge.delay = delay;
        if (start_bridge) bridge.open();
        backend::PhysicalConfig cfg;
        cfg.port = bridge.port;
        cfg.reconnect_delay = 50ms;
        cfg.exchange_timeout = 2500ms;
        cfg.safe_timeout = 2000ms; // isolate the Agent cap from the backend's independent cap
        auto b = std::make_unique<backend::PhysicalBackend>(cfg);
        physical = b.get();
        app = std::make_unique<AgentApplication>(std::move(b), 1500ms);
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
        if (!app->healthy()) return false;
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

void early_unstop() {
    AgentFx f(20ms, false);
    f.online();
    need(f.app->dispatch(protocol::Unstop{++f.seq}), "early UNSTOP parsed");
    const auto result = f.app->take_required(); // initial VEHICLE_STATUS is first
    const auto reply = f.app->take_required();
    const auto* ack = reply ? std::get_if<protocol::UnstopResult>(&*reply) : nullptr;
    need(result && ack && ack->command_seq == f.seq && ack->result_code == 2 &&
         !f.app->safety().armed() && !f.app->shutdown_safe(), "unready physical UNSTOP returns exact NOT_READY");
    std::cout << "Early UNSTOP result=" << (ack ? unsigned(ack->result_code) : 255) << "\n";
}

void stop_at_phase(std::chrono::milliseconds delay, int phase_ms) {
    AgentFx f(delay);
    if (!f.arm()) { need(false, "startup and peer SAFE before UNSTOP"); return; }
    f.drive(650ms, 60);
    need(f.app->healthy() && !f.app->last_fault() && f.app->safety().last_applied_control_seq() > 1,
         "steady driving accepted before STOP");
    f.pump(std::chrono::milliseconds(phase_ms));
    f.app->dispatch(protocol::Stop{++f.seq, 1});
    need(!f.app->telemetry() && !f.app->safety().armed(), "STOP immediately fences output and unsent telemetry");
    f.pump(480ms);
    need(f.app->healthy() && !f.app->last_fault() && f.app->shutdown_safe() && f.last_telemetry_throttle == 0,
         "confirmed STOP preserved the same Agent and published neutral");
    const auto before = f.bridge.log.size();
    f.app->dispatch(protocol::ControlState{++f.seq, 60, 0});
    f.pump(20ms);
    need(f.bridge.log.size() == before, "locked input did not replay motion");
    f.app->dispatch(protocol::Unstop{++f.seq});
    f.drive(650ms, 40);
    need(f.app->healthy() && f.last_telemetry_throttle == 40, "new permission and fresh direction accepted");
    std::cout << "STOP delay=" << delay.count() << "ms phase=" << phase_ms
              << "ms healthy=" << f.app->healthy() << " accepted_after_rearm=" << f.last_telemetry_throttle << "\n";
}

void failed_stop(bool lost, bool wrong) {
    AgentFx f(20ms);
    if (!f.arm()) { need(false, "setup for failed STOP"); return; }
    f.drive(500ms, 60);
    f.pump(40ms);
    f.bridge.silent_all = lost;
    f.bridge.wrong_id = wrong;
    if (!lost && !wrong) f.bridge.delay = 1750ms;
    f.app->dispatch(protocol::Stop{++f.seq, 1});
    if (!wrong) {
        f.pump(1400ms);
        need(f.app->healthy() && !f.app->shutdown_safe() && !f.app->telemetry(),
             "during grace no fabricated SAFE or telemetry");
    }
    f.pump(wrong ? 180ms : 200ms);
    need(!f.app->healthy() && f.app->last_fault() && !f.app->shutdown_safe() && !f.app->telemetry(),
         "late, lost or wrong STOP ACK retires without confirming SAFE");
    std::cout << "STOP fault=" << (lost ? "lost" : wrong ? "wrong" : "late") << " retired=" << !f.app->healthy() << "\n";
}

void soak() {
    AgentFx f(70ms);
    if (!f.arm()) { need(false, "soak setup"); return; }
    constexpr std::chrono::milliseconds delays[] = {70ms, 90ms, 140ms, 160ms};
    const auto end = backend::Clock::now() + 180s;
    unsigned sent = 0;
    while (backend::Clock::now() < end && f.app->healthy()) {
        f.bridge.delay = delays[sent % 4];
        const auto throttle = static_cast<std::int16_t>(30 + ((sent / 10) % 4) * 10);
        f.app->dispatch(protocol::ControlState{++f.seq, throttle, 0});
        ++sent;
        f.pump(50ms);
    }
    const auto& log = f.bridge.log;
    const auto drives = std::count_if(log.begin(), log.end(), [](const auto& req) { return req.op == 2; });
    need(f.app->healthy() && !f.app->last_fault() && f.bridge.sessions == 1 && sent > 3000 &&
         drives > 800 && drives < sent * 3 / 4 && f.seq - f.app->safety().last_applied_control_seq() < 10,
         "180 s varied-delay stream stays bounded and near latest input");
    need(std::adjacent_find(log.begin(), log.end(), [](const auto& a, const auto& b) {
        return a.session != b.session || a.id + 1 != b.id;
    }) == log.end(), "soak requests keep exact contiguous identity and one session");
    f.app->dispatch(protocol::Stop{++f.seq, 1});
    f.pump(500ms);
    need(f.app->healthy() && f.app->shutdown_safe(), "soak ends with confirmed STOP");
    std::cout << "SOAK seconds=180 input=" << sent << " DRIVE requests=" << drives
              << " telemetry=" << f.telemetry_samples << " sessions=" << f.bridge.sessions << "\n";
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--soak") {
        soak();
        return prerequisite_failures ? 1 : 0;
    }
    early_unstop();
    for (const auto delay : {90ms, 160ms}) {
        for (int phase = 0; phase < 100; phase += 10) stop_at_phase(delay, phase);
    }
    failed_stop(false, false);
    failed_stop(true, false);
    failed_stop(false, true);
    return prerequisite_failures ? 1 : 0;
}
