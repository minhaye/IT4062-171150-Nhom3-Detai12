#include "vehicle/agent_runtime.hpp"
#include "backends/simulated_backend.hpp"
#include "backends/simulation_bridge.hpp"
#include "backends/web_visualizer.hpp"

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <string_view>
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
// Optional read-only Visualizer port from VCTL_VISUALIZER_PORT (1..65535). Unset = disabled.
// Returns false only for a set-but-invalid value, so a typo never silently disables it.
bool visualizer_port_from_env(int& port) noexcept {
    port = 0;
    const char* text = std::getenv("VCTL_VISUALIZER_PORT");
    if (!text) return true;
    const std::string_view view(text);
    int value = 0;
    const auto result = std::from_chars(view.data(), view.data() + view.size(), value);
    if (result.ec != std::errc{} || result.ptr != view.data() + view.size() ||
        value < 1 || value > 65535) return false;
    port = value;
    return true;
}

// Optional wide multi-vehicle arena for the read-only simulation, from the environment:
//   VCTL_OPEN_ARENA=1   enables it (unset or 0 = default 20x15 arena, unchanged behavior)
//   VCTL_SPAWN_INDEX    0..15 (default 0)
//   VCTL_ARENA_WIDTH / VCTL_ARENA_HEIGHT   metres, 40..1000 (default 120 x 90)
// A set-but-invalid value, or a spawn/size variable without VCTL_OPEN_ARENA=1, is rejected
// (return false) so a typo never silently falls back to the default arena.
struct OpenArenaEnv {
    bool enabled = false;
    std::size_t spawn_index = 0;
    double width = 120.0;
    double height = 90.0;
};

bool parse_env_double(const char* name, double lo, double hi, double& out, bool& present) noexcept {
    const char* text = std::getenv(name);
    present = text != nullptr;
    if (!text) return true;
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0' || !(value >= lo && value <= hi)) return false; // also rejects NaN
    out = value;
    return true;
}

bool open_arena_from_env(OpenArenaEnv& out) noexcept {
    out = OpenArenaEnv{};
    const char* flag = std::getenv("VCTL_OPEN_ARENA");
    if (flag) {
        const std::string_view f(flag);
        if (f == "1") out.enabled = true;
        else if (f != "0") return false;
    }
    bool has_index = false, has_w = false, has_h = false;
    const char* index_text = std::getenv("VCTL_SPAWN_INDEX");
    has_index = index_text != nullptr;
    if (index_text) {
        const std::string_view view(index_text);
        int value = 0;
        const auto r = std::from_chars(view.data(), view.data() + view.size(), value);
        if (r.ec != std::errc{} || r.ptr != view.data() + view.size() || value < 0 ||
            value >= static_cast<int>(vctl::backends::SimulationScenario::OPEN_ARENA_SPAWN_SLOTS)) return false;
        out.spawn_index = static_cast<std::size_t>(value);
    }
    const double min_size = vctl::backends::SimulationScenario::OPEN_ARENA_MIN_SIZE;
    if (!parse_env_double("VCTL_ARENA_WIDTH", min_size, 1000.0, out.width, has_w)) return false;
    if (!parse_env_double("VCTL_ARENA_HEIGHT", min_size, 1000.0, out.height, has_h)) return false;
    if (!out.enabled && (has_index || has_w || has_h)) return false;
    return true;
}

int run(int argc, char** argv) {
    vctl::vehicle::RuntimeConfig config;
    if (!vctl::vehicle::parse_runtime_config(argc, argv, config)) {
        std::cerr << "Invalid Vehicle configuration: require canonical --id, --backend simulated and valid VCTL_PSK_HEX; "
                     "optional --host, --port, --connect-timeout-ms, --auth-timeout-ms, --reconnect-ms.\n";
        return 2;
    }
    int visualizer_port = 0;
    if (!visualizer_port_from_env(visualizer_port)) {
        std::cerr << "Invalid VCTL_VISUALIZER_PORT: expected an integer in 1..65535.\n";
        return 2;
    }
    OpenArenaEnv arena;
    if (!open_arena_from_env(arena)) {
        std::cerr << "Invalid open-arena environment: VCTL_OPEN_ARENA must be 0 or 1; VCTL_SPAWN_INDEX 0..15, "
                     "VCTL_ARENA_WIDTH/HEIGHT 40..1000 are accepted only with VCTL_OPEN_ARENA=1.\n";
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

    // Optional read-only Visualizer. It only OBSERVES the backend snapshot; a failure to
    // start it never affects the Agent, VehicleSafety or the TCP session.
    std::unique_ptr<vctl::backends::WebVisualizer> visualizer;
    std::unique_ptr<vctl::backends::SimulationBridge> bridge;
    if (visualizer_port != 0) {
        auto candidate = std::make_unique<vctl::backends::WebVisualizer>(
            static_cast<std::uint16_t>(visualizer_port));
        const vctl::backends::SimulationConfig sim_config = arena.enabled
            ? vctl::backends::SimulationConfig::open_arena_defaults(arena.width, arena.height)
            : vctl::backends::SimulationConfig{};
        auto scenario = arena.enabled
            ? std::make_unique<vctl::backends::SimulationBridge>(
                  vctl::backends::SimulationScenario::open_arena(arena.spawn_index, arena.width, arena.height),
                  sim_config)
            : std::make_unique<vctl::backends::SimulationBridge>();
        candidate->set_arena(sim_config); // page đọc kích thước sân qua GET /arena
        candidate->set_obstacles(scenario->obstacles());
        if (candidate->start()) {
            std::cerr << "Visualizer (read-only): http://127.0.0.1:" << candidate->port() << "/\n";
            visualizer = std::move(candidate);
            bridge = std::move(scenario);
        } else {
            std::cerr << "Visualizer disabled: cannot listen on 127.0.0.1:" << visualizer_port << "\n";
        }
    }
    auto last_tick = std::chrono::steady_clock::now();

    runtime.start();
    while (!runtime.finished()) {
        if (stopped) runtime.request_shutdown();
        runtime.step(bridge ? 50 : 100); // 50 ms keeps the 20 Hz visual feed smooth; bounded wait
        const auto current = state();
        if (current != previous) { report_state(output, runtime, *view); previous = current; }
        if (bridge) {
            const auto now = std::chrono::steady_clock::now();
            const auto& snap = bridge->advance(
                view->snapshot(), std::chrono::duration<double>(now - last_tick).count());
            last_tick = now;
            const auto& safety = runtime.application().safety();
            const std::uint8_t code = safety.status().control_mode == 1 ? 2 : (safety.armed() ? 1 : 0);
            visualizer->update_state(snap, code);
        }
    }
    output.line("Vehicle shutdown: exit=%d\n", runtime.exit_code());
    return runtime.exit_code();
}
}
int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (...) { std::cerr << "Vehicle runtime startup/resource failure\n"; return 1; }
}
