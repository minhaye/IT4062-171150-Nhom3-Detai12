// TEST ONLY. Actual AgentNetwork/Application/VehicleSafety with controlled fake
// backend; NEVER built/installed under the production vehicle executable name.
#include "vehicle/agent_application.hpp"
#include "fake_vehicle_backend.hpp"

#include <charconv>
#include <csignal>
#include <iostream>
#include <string_view>

namespace {
using namespace vctl;
using namespace vctl::vehicle;
volatile std::sig_atomic_t stopped = 0;
void stop(int) { stopped = 1; }

struct Output : NetworkObserver {
    void observe(const NetworkEvent& e) noexcept override {
        std::cout << "NETWORK kind=" << static_cast<int>(e.kind) << " code=" << unsigned(e.code)
                  << " connection=" << e.connection << " failure=" << network_failure_name(e.failure) << std::endl;
    }
};

// Diagnostic decorator, not an alternate dispatcher or test state machine.
struct Trace : NetworkApplication {
    AgentApplication& app;
    explicit Trace(AgentApplication& value) : app(value) {}
    void network_event(const NetworkEvent& e) noexcept override { app.network_event(e); }
    bool dispatch(const protocol::Message& m) noexcept override {
        const bool result = app.dispatch(m);
        std::uint32_t seq = 0;
        if (const auto* c = std::get_if<protocol::ControlState>(&m)) seq = c->control_seq;
        if (const auto* s = std::get_if<protocol::Stop>(&m)) seq = s->command_seq;
        if (const auto* u = std::get_if<protocol::Unstop>(&m)) seq = u->command_seq;
        std::cout << "DISPATCH type=" << unsigned(protocol::message_type(m)) << " seq=" << seq
                  << " valid=" << result << std::endl;
        return result;
    }
    void check_time() noexcept override { app.check_time(); }
    void service() noexcept override { app.service(); }
    std::optional<TimePoint> next_deadline() const noexcept override { return app.next_deadline(); }
    std::optional<protocol::Message> take_required() noexcept override { return app.take_required(); }
    bool healthy() const noexcept override { return app.healthy(); }
};

int run(int argc, char** argv) {
    NetworkConfig config;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc) return 2;
        const std::string_view flag = argv[i], value = argv[i + 1];
        if (flag == "--id") config.client_id = value;
        else if (flag == "--host") config.host = value;
        else if (flag == "--port") {
            unsigned port = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), port);
            if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || port == 0 || port > 65535)
                return 2;
            config.port = static_cast<std::uint16_t>(port);
        } else return 2;
    }
    std::cout << "TEST ONLY: integrated Agent with deterministic FAKE backend; NO production simulator/hardware/E2E" << std::endl;
    auto owned = std::make_unique<test::FakeVehicleBackend>();
    auto* backend = owned.get();
    AgentApplication app(std::move(owned));
    Trace trace(app);
    Output output;
    AgentNetwork network(std::move(config), output, &trace);
    if (!network.prepare()) return 2;
    struct sigaction action{}; action.sa_handler = stop; sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) != 0 || ::sigaction(SIGTERM, &action, nullptr) != 0) return 1;
    if (!network.connect()) return 1;
    const auto end = AgentNetwork::Clock::now() + std::chrono::seconds(20);
    std::string previous;
    while (!stopped && network.phase() != NetworkPhase::Disconnected && AgentNetwork::Clock::now() < end) {
        network.poll_once(10);
        const auto status = app.safety().status();
        const auto text = "STATE applied=" + std::to_string(app.safety().last_applied_control_seq()) +
            " armed=" + std::to_string(app.safety().armed()) + " mode=" + std::to_string(status.control_mode) +
            " reason=" + std::to_string(status.reason) + " submissions=" + std::to_string(backend->submissions) +
            " neutral=" + std::to_string(backend->snapshot().throttle == 0 && backend->snapshot().steering == 0);
        if (text != previous) { std::cout << text << std::endl; previous = text; }
    }
    if (network.phase() == NetworkPhase::Disconnected) return 1;
    network.disconnect();
    return 0;
}
} // namespace
int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (...) { std::cerr << "test application harness failure\n"; return 1; }
}
