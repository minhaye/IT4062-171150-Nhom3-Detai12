#include "vehicle/agent_runtime.hpp"
#include "backends/physical_backend.hpp"
#include "backends/simulated_backend.hpp"
#include "backends/simulation_bridge.hpp"
#include "backends/spatial_backend.hpp"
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
                  const vctl::backend::VehicleHardwareInterface& backend,
                  const vctl::backend::SpatialBackend* spatial) noexcept {
    const auto& safety = runtime.application().safety();
    const auto status = safety.status();
    const auto snapshot = backend.snapshot();
    output.line("Vehicle state: applied=%u armed=%d mode=%u reason=%u ready=%d faulted=%d known=%d "
                "safe_pending=%d throttle=%d steering=%d fence=%llu\n",
                unsigned(safety.last_applied_control_seq()), int(safety.armed()), unsigned(status.control_mode),
                unsigned(status.reason), int(snapshot.ready), int(snapshot.faulted), int(snapshot.applied_known),
                int(snapshot.safe_pending), int(snapshot.throttle), int(snapshot.steering),
                static_cast<unsigned long long>(snapshot.last_safe_request_id));
    if (spatial) {
        const auto pose = spatial->pose();
        if (pose.valid) {
            const auto source_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                pose.updated.time_since_epoch()).count();
            output.line("Spatial pose: seq=%llu source_ms=%lld fence=%llu mode=%u reason=%u "
                        "x=%.6f y=%.6f heading=%.6f v=%.6f\n",
                        static_cast<unsigned long long>(pose.sequence), static_cast<long long>(source_ms),
                        static_cast<unsigned long long>(snapshot.last_safe_request_id),
                        unsigned(status.control_mode), unsigned(status.reason), pose.state.x, pose.state.y,
                        pose.state.theta, pose.state.velocity);
        }
    }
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
    bool fleet_world = false;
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
    if (const char* fleet = std::getenv("VCTL_FLEET_WORLD")) {
        if (std::string_view(fleet) != "1" || !out.enabled || out.width != 120 || out.height != 90)
            return false;
        out.fleet_world = true;
    }
    return true;
}

// Production-only construction; AgentRuntime takes exclusive ownership.
//   simulated: backend logic thuần (HW01), không vật lý, không viewer.
//   spatial  : SimulatedBackend + Physics2DModel trong MỘT backend do Agent sở hữu (F01). `spatial_view` là con
//              trỏ mượn (chỉ hợp lệ khi runtime còn sở hữu đúng đối tượng đó) để đọc pose cho viewer tùy chọn.
//   physical : PhysicalBackend over the private TCP link to bridge/vctl_ble_bridge.py (BLE V1 car). The Agent
//              stays the only VCTL peer; the bridge is not a network peer and may be a MOCK (see its replies).
std::unique_ptr<vctl::backend::VehicleHardwareInterface> production_backend(
        const std::string& selector, const OpenArenaEnv& arena,
        const vctl::vehicle::RuntimeConfig& runtime_config,
        const vctl::backend::SpatialBackend*& spatial_view) {
    spatial_view = nullptr;
    if (selector == "simulated") return std::make_unique<vctl::backend::SimulatedBackend>();
    if (selector == "physical") {
        vctl::backend::PhysicalConfig physical;
        physical.host = runtime_config.bridge_host;
        physical.port = runtime_config.bridge_port;
        return std::make_unique<vctl::backend::PhysicalBackend>(std::move(physical));
    }
    if (selector == "spatial") {
        const vctl::backends::SimulationConfig config = arena.enabled
            ? vctl::backends::SimulationConfig::open_arena_defaults(arena.width, arena.height)
            : vctl::backends::SimulationConfig{};
        auto scenario = arena.enabled
            ? vctl::backends::SimulationScenario::open_arena(arena.spawn_index, arena.width, arena.height)
            : vctl::backends::SimulationScenario::default_arena();
        if (arena.fleet_world) {
            scenario.obstacles.push_back({94, 32, 97, 36});
            scenario.obstacles.push_back({35, 55, 42, 60});
        }
        auto backend = std::make_unique<vctl::backend::SpatialBackend>(std::move(scenario), config);
        spatial_view = backend.get();
        return backend;
    }
    return nullptr;
}

int run(int argc, char** argv) {
    vctl::vehicle::RuntimeConfig config;
    if (!vctl::vehicle::parse_runtime_config(argc, argv, config)) {
        std::cerr << "Invalid Vehicle configuration: require canonical --id, --backend simulated|spatial|physical and valid "
                     "VCTL_PSK_HEX; optional --host, --port, --connect-timeout-ms, --auth-timeout-ms, --reconnect-ms; "
                     "--bridge-host (IPv4) and --bridge-port only with --backend physical.\n";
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
    // Viewer và sân rộng chỉ có nghĩa với backend không gian: không bao giờ chạy một "shadow physics" riêng
    // cho backend logic (viewer không được là nguồn sự thật về vị trí).
    if (config.backend != "spatial" && (visualizer_port != 0 || arena.enabled)) {
        std::cerr << "VCTL_VISUALIZER_PORT / VCTL_OPEN_ARENA require --backend spatial "
                     "(the logical 'simulated' backend has no pose).\n";
        return 2;
    }
    if (config.backend == "physical") config.safe_grace = std::chrono::milliseconds(1500);
    const vctl::backend::SpatialBackend* spatial = nullptr;
    auto backend = production_backend(config.backend, arena, config, spatial);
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
    const std::string observer_id = config.network.client_id;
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
    report_state(output, runtime, *view, spatial);

    // Optional read-only Visualizer. It only OBSERVES the pose published by the spatial backend; a failure to
    // start it, a stalled/restarted/closed client never affects the Agent, VehicleSafety, motion or the TCP session.
    std::unique_ptr<vctl::backends::WebVisualizer> visualizer;
    if (visualizer_port != 0 && spatial) {
        auto candidate = std::make_unique<vctl::backends::WebVisualizer>(
            static_cast<std::uint16_t>(visualizer_port));
        candidate->set_arena(spatial->config());      // page đọc kích thước sân qua GET /arena (cùng thế giới với vật lý)
        candidate->set_obstacles(spatial->obstacles());
        candidate->set_observer_identity(observer_id, arena.enabled ? static_cast<int>(arena.spawn_index) : 0);
        if (candidate->start()) {
            std::cerr << "Visualizer (read-only): http://127.0.0.1:" << candidate->port() << "/\n";
            visualizer = std::move(candidate);
        } else {
            std::cerr << "Visualizer disabled: cannot listen on 127.0.0.1:" << visualizer_port << "\n";
        }
    }

    runtime.start();
    while (!runtime.finished()) {
        if (stopped) runtime.request_shutdown();
        runtime.step(spatial ? 50 : 100); // 50 ms = one physics step / 20 Hz visual feed; bounded wait
        const auto current = state();
        if (current != previous) { report_state(output, runtime, *view, spatial); previous = current; }
        if (visualizer) {
            const auto pose = spatial->pose();
            const auto& safety = runtime.application().safety();
            const std::uint8_t code = safety.status().control_mode == 1 ? 2 : (safety.armed() ? 1 : 0);
            visualizer->update_state(pose.state, code, pose.updated, pose.sequence, pose.valid);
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
