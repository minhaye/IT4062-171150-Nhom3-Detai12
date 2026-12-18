#pragma once

#include "vehicle/agent_application.hpp"

namespace vctl::vehicle {
struct RuntimeConfig {
    NetworkConfig network;
    std::chrono::milliseconds reconnect{1000};
    // Opt-in SAFE confirmation grace for slow device backends (0 = unchanged HW01 behaviour).
    std::chrono::milliseconds safe_grace{0};
    std::chrono::milliseconds startup_timeout{0};
    bool trace_drive = false;
    const DiagnosticOutput* diagnostics = nullptr;
    std::string backend;
    // Only for --backend physical: private TCP link to bridge/vctl_ble_bridge.py (literal IPv4 address).
    std::string bridge_host = "127.0.0.1";
    std::uint16_t bridge_port = 9500;
};

// CLI validation includes credentials but performs no DNS or backend operation.
bool parse_runtime_config(int argc, char** argv, RuntimeConfig& config) noexcept;

// Single-thread composition root. Observer outlives runtime; the backend transfers
// exclusively to application_. Destruction order is network then application.
class AgentRuntime {
public:
    AgentRuntime(RuntimeConfig config, NetworkObserver& observer,
                 std::unique_ptr<backend::VehicleHardwareInterface> backend);
    ~AgentRuntime();
    bool start();
    void step(int max_wait_ms = 100);
    void request_shutdown() noexcept;
    bool finished() const noexcept { return finished_; }
    int exit_code() const noexcept { return exit_code_; }
    const AgentApplication& application() const noexcept { return application_; }
    const AgentNetwork& network() const noexcept { return network_; }
private:
    void disconnected();
    void wait_until(int cap, VehicleSafety::TimePoint deadline);
    RuntimeConfig config_;
    AgentApplication application_;
    AgentNetwork network_;
    std::optional<VehicleSafety::TimePoint> startup_deadline_;
    std::optional<VehicleSafety::TimePoint> retry_;
    std::optional<VehicleSafety::TimePoint> shutdown_deadline_;
    bool started_ = false, finished_ = false;
    int exit_code_ = 0;
};
} // namespace vctl::vehicle
