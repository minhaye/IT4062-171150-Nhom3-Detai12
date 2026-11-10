// TEST ONLY injection into the actual production composition root. Never a
// production backend/factory, simulator selector, or complete production Agent.
#include "vehicle/agent_runtime.hpp"
#include "fake_vehicle_backend.hpp"

#include <csignal>
#include <iostream>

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
int run(int argc, char** argv) {
    RuntimeConfig config;
    if (!parse_runtime_config(argc, argv, config)) return 2;
    std::cout << "TEST ONLY: production AgentRuntime/Network/Application/VehicleSafety + injected FAKE backend; NO production simulator/full E2E" << std::endl;
    auto owned = std::make_unique<test::FakeVehicleBackend>();
    auto* backend = owned.get();
    Output output;
    AgentRuntime runtime(std::move(config), output, std::move(owned));
    backend->submit_context = &runtime;
    backend->on_submit = [](void* context) noexcept {
        const auto& app = static_cast<AgentRuntime*>(context)->application();
        std::cout << "FAKE_SUBMIT receipt_queued=" << (app.queued_events() > 0)
                  << " prior_applied=" << app.safety().last_applied_control_seq() << std::endl;
    };
    struct sigaction action{}; action.sa_handler = stop; sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) || ::sigaction(SIGTERM, &action, nullptr)) return 1;
    runtime.start();
    const auto end = VehicleSafety::Clock::now() + std::chrono::seconds(20);
    std::string previous;
    while (!runtime.finished()) {
        if (stopped || VehicleSafety::Clock::now() >= end) runtime.request_shutdown();
        runtime.step(10);
        const auto& app = runtime.application();
        const auto status = app.safety().status();
        const auto text = "STATE applied=" + std::to_string(app.safety().last_applied_control_seq()) +
            " armed=" + std::to_string(app.safety().armed()) + " mode=" + std::to_string(status.control_mode) +
            " reason=" + std::to_string(status.reason) + " submissions=" + std::to_string(backend->submissions) +
            " neutral=" + std::to_string(backend->snapshot().throttle == 0 && backend->snapshot().steering == 0);
        if (text != previous) { std::cout << text << std::endl; previous = text; }
    }
    std::cout << "SHUTDOWN backend_stopped=" << backend->stopped << " exit=" << runtime.exit_code() << std::endl;
    return runtime.exit_code();
}
}
int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (...) { std::cerr << "test runtime harness failure\n"; return 1; }
}
