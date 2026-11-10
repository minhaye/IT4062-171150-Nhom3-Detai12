#include "vehicle/agent_runtime.hpp"
#include "backends/simulated_backend.hpp"

#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <iostream>
#include <tuple>
#include <sys/stat.h>
#include <unistd.h>

namespace {
volatile std::sig_atomic_t stopped = 0;
void stop(int) { stopped = 1; }
struct Output : vctl::vehicle::NetworkObserver {
    // Independent nonblocking description: do not change inherited stderr flags
    // or let a slow diagnostic reader block the safety/network owner thread.
    vctl::net::UniqueFd sink{::open("/proc/self/fd/2", O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_APPEND)};
    Output() noexcept {
        struct stat info{};
        // O_NONBLOCK does not bound regular-file writes. Live diagnostics are
        // optional and only enabled for a pipe/terminal, never a disk/device log.
        if (sink && (::fstat(sink.get(), &info) != 0 ||
            (!S_ISFIFO(info.st_mode) && ::isatty(sink.get()) != 1))) sink.reset();
    }
    template<class... Args> void line(const char* format, Args... args) const noexcept {
        std::array<char, 512> buffer{};
        const int length = std::snprintf(buffer.data(), buffer.size(), format, args...);
        if (sink && length > 0 && static_cast<std::size_t>(length) < buffer.size()) {
            const auto written = ::write(sink.get(), buffer.data(), static_cast<std::size_t>(length));
            (void)written; // best effort: no wait/retry/diagnostic FIFO on saturation
        }
    }
    void observe(const vctl::vehicle::NetworkEvent& event) noexcept override {
        line("Vehicle network: kind=%d connection=%llu code=%u reason=%u failure=%s\n",
             static_cast<int>(event.kind), static_cast<unsigned long long>(event.connection),
             unsigned(event.code), unsigned(event.reason), vctl::vehicle::network_failure_name(event.failure));
    }
};

// Read-only, change-driven diagnostics at the composition root. No backend
// callback, telemetry publisher, wire counter or second event loop lives here.
void report_state(const Output& output, const vctl::vehicle::AgentRuntime& runtime,
                  const vctl::backend::VehicleHardwareInterface& backend) noexcept {
    const auto& safety = runtime.application().safety();
    const auto status = safety.status();
    const auto snapshot = backend.snapshot();
    output.line("Vehicle state: applied=%u armed=%d mode=%u reason=%u ready=%d faulted=%d known=%d "
                "safe_pending=%d throttle=%d steering=%d fence=%llu\n",
                unsigned(safety.last_applied_control_seq()), int(safety.armed()), unsigned(status.control_mode),
                unsigned(status.reason), int(snapshot.ready), int(snapshot.faulted), int(snapshot.applied_known),
                int(snapshot.safe_pending), int(snapshot.throttle), int(snapshot.steering),
                static_cast<unsigned long long>(snapshot.last_safe_request_id));
}

// Production-only construction; AgentRuntime takes exclusive ownership.
std::unique_ptr<vctl::backend::VehicleHardwareInterface> production_backend(const std::string& selector) {
    if (selector == "simulated") return std::make_unique<vctl::backend::SimulatedBackend>();
    return nullptr;
}
int run(int argc, char** argv) {
    vctl::vehicle::RuntimeConfig config;
    if (!vctl::vehicle::parse_runtime_config(argc, argv, config)) {
        std::cerr << "Invalid Vehicle configuration: require canonical --id, --backend simulated and valid VCTL_PSK_HEX; "
                     "optional --host, --port, --connect-timeout-ms, --auth-timeout-ms, --reconnect-ms.\n";
        return 2;
    }
    auto backend = production_backend(config.backend);
    if (!backend) {
        std::cerr << "Vehicle startup refused: unsupported production backend.\n";
        return 1;
    }
    struct sigaction action{};
    action.sa_handler = stop; sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) || ::sigaction(SIGTERM, &action, nullptr)) return 1;
    action.sa_handler = SIG_IGN; // a closed diagnostic pipe must not kill the safety owner
    if (::sigaction(SIGPIPE, &action, nullptr)) return 1;
    Output output;
    const auto* view = backend.get(); // borrowed only while runtime owns this exact instance
    vctl::vehicle::AgentRuntime runtime(std::move(config), output, std::move(backend));
    auto state = [&] {
        const auto& safety = runtime.application().safety();
        const auto status = safety.status();
        const auto s = view->snapshot();
        return std::make_tuple(safety.last_applied_control_seq(), safety.armed(), status.control_mode,
            status.reason, s.ready, s.faulted, s.applied_known, s.safe_pending,
            s.throttle, s.steering, s.last_safe_request_id);
    };
    auto previous = state();
    report_state(output, runtime, *view);
    runtime.start();
    while (!runtime.finished()) {
        if (stopped) runtime.request_shutdown();
        runtime.step();
        const auto current = state();
        if (current != previous) { report_state(output, runtime, *view); previous = current; }
    }
    output.line("Vehicle shutdown: exit=%d\n", runtime.exit_code());
    return runtime.exit_code();
}
}
int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (...) { std::cerr << "Vehicle runtime startup/resource failure\n"; return 1; }
}
