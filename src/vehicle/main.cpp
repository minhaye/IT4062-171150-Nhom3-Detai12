#include "vehicle/agent_runtime.hpp"

#include <csignal>
#include <iostream>

namespace {
volatile std::sig_atomic_t stopped = 0;
void stop(int) { stopped = 1; }
struct Output : vctl::vehicle::NetworkObserver {
    void observe(const vctl::vehicle::NetworkEvent& event) noexcept override {
        if (event.kind == vctl::vehicle::NetworkEventKind::Disconnected)
            std::cerr << "Vehicle connection: " << vctl::vehicle::network_failure_name(event.failure) << '\n';
    }
};

// Future production factory boundary. NEVER include/link tests/ or select a fake.
std::unique_ptr<vctl::backend::VehicleHardwareInterface> production_backend(const std::string&) {
    return nullptr; // Dev2's production simulation is a separate integration task.
}
int run(int argc, char** argv) {
    vctl::vehicle::RuntimeConfig config;
    if (!vctl::vehicle::parse_runtime_config(argc, argv, config)) {
        std::cerr << "Invalid Vehicle configuration: require canonical --id, --backend simulated and valid VCTL_PSK_HEX; "
                     "optional --host, --port, --connect-timeout-ms, --auth-timeout-ms, --reconnect-ms. "
                     "No production backend is currently available.\n";
        return 2;
    }
    auto backend = production_backend(config.backend);
    if (!backend) {
        std::cerr << "Vehicle startup refused: no supported production backend is available; simulated is not implemented.\n";
        return 1;
    }
    struct sigaction action{};
    action.sa_handler = stop; sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) || ::sigaction(SIGTERM, &action, nullptr)) return 1;
    Output output;
    vctl::vehicle::AgentRuntime runtime(std::move(config), output, std::move(backend));
    runtime.start();
    while (!runtime.finished()) {
        if (stopped) runtime.request_shutdown();
        runtime.step();
    }
    return runtime.exit_code();
}
}
int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (...) { std::cerr << "Vehicle runtime startup/resource failure\n"; return 1; }
}
