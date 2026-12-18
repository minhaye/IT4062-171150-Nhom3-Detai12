#include "vehicle/agent_runtime.hpp"

#include <arpa/inet.h>
#include <poll.h>
#include <algorithm>
#include <charconv>
#include <limits>
#include <string_view>
#include <utility>

namespace vctl::vehicle {
namespace {
using Clock = VehicleSafety::Clock;
using namespace std::chrono_literals;
bool number(std::string_view text, int& value) noexcept {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() && value >= 0;
}
}

bool parse_runtime_config(int argc, char** argv, RuntimeConfig& config) noexcept {
    try {
        config = RuntimeConfig{};
        bool bridge_option = false;
        for (int i = 1; i < argc; i += 2) {
            if (i + 1 == argc) return false;
            const std::string_view flag = argv[i], value = argv[i + 1];
            if (flag == "--host") config.network.host = value;
            else if (flag == "--id") config.network.client_id = value;
            else if (flag == "--backend") config.backend = value;
            else if (flag == "--bridge-host") {
                in_addr address{};
                config.bridge_host = value;
                if (::inet_pton(AF_INET, config.bridge_host.c_str(), &address) != 1) return false;
                bridge_option = true;
            } else {
                int n = 0;
                if (!number(value, n)) return false;
                if (flag == "--bridge-port" && n > 0 && n <= 65535) {
                    config.bridge_port = static_cast<std::uint16_t>(n);
                    bridge_option = true;
                } else if (flag == "--port" && n > 0 && n <= 65535)
                    config.network.port = static_cast<std::uint16_t>(n);
                else if (flag == "--connect-timeout-ms" && n > 0) config.network.connect_timeout = std::chrono::milliseconds(n);
                else if (flag == "--auth-timeout-ms" && n > 0) config.network.auth_timeout = std::chrono::milliseconds(n);
                else if (flag == "--reconnect-ms") config.reconnect = std::chrono::milliseconds(n);
                else return false;
            }
        }
        // Recognized selector is NOT a claim that its implementation exists.
        // --bridge-* options only make sense for the physical backend (never silently ignored).
        if (bridge_option && config.backend != "physical") return false;
        return (config.backend == "simulated" || config.backend == "spatial" || config.backend == "physical") &&
               valid_network_config(config.network);
    } catch (...) { return false; }
}

AgentRuntime::AgentRuntime(RuntimeConfig config, NetworkObserver& observer,
                           std::unique_ptr<backend::VehicleHardwareInterface> backend)
    : config_(std::move(config)), application_(std::move(backend), config_.safe_grace,
                                               config_.startup_timeout, config_.trace_drive, config_.diagnostics),
      network_(config_.network, observer, &application_) {}

AgentRuntime::~AgentRuntime() {
    if (!finished_) {
        request_shutdown();
        application_.service(); // bounded fallback, not a physical-stop promise
        application_.finish_shutdown();
    }
}

bool AgentRuntime::start() {
    if (started_ || finished_ || shutdown_deadline_) return false;
    started_ = true;
    if (config_.reconnect.count() < 0 || config_.reconnect.count() > std::numeric_limits<int>::max() ||
        !network_.prepare()) {
        exit_code_ = 2; request_shutdown(); return false;
    }
    if (config_.startup_timeout.count() > 0) startup_deadline_ = Clock::now() + config_.startup_timeout;
    else if (!network_.connect()) disconnected();
    return !shutdown_deadline_;
}

void AgentRuntime::request_shutdown() noexcept {
    if (shutdown_deadline_ || finished_) return;
    retry_.reset();
    network_.disconnect();
    application_.begin_shutdown();
    shutdown_deadline_ = Clock::now() + 1000ms;
}

void AgentRuntime::disconnected() {
    if (shutdown_deadline_ || retry_) return;
    const auto failure = network_.failure();
    const bool retryable = failure == NetworkFailure::Connect || failure == NetworkFailure::ConnectTimeout ||
        failure == NetworkFailure::AuthTimeout || failure == NetworkFailure::Eof ||
        failure == NetworkFailure::Socket || failure == NetworkFailure::Poll || failure == NetworkFailure::TxStall;
    if (retryable && config_.reconnect.count() > 0 && application_.healthy()) {
        retry_ = Clock::now() + config_.reconnect;
    } else {
        exit_code_ = failure == NetworkFailure::Configuration || failure == NetworkFailure::AuthRejected ? 2 : 1;
        request_shutdown();
    }
}

void AgentRuntime::wait_until(int cap, Clock::time_point deadline) {
    if (const auto app = application_.next_deadline(); app && *app < deadline) deadline = *app;
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
    const int wait = static_cast<int>(std::max<std::int64_t>(0, std::min<std::int64_t>(cap, left)));
    // No socket while disconnected; timed poll allows signals, no sleep/spin loop.
    ::poll(nullptr, 0, wait);
}

void AgentRuntime::step(int max_wait_ms) {
    if (finished_) return;
    if (!started_ || max_wait_ms < 0) { exit_code_ = 2; request_shutdown(); }
    if (shutdown_deadline_) {
        application_.service();
        if (application_.shutdown_safe() || Clock::now() >= *shutdown_deadline_) {
            if (!application_.shutdown_safe() && exit_code_ == 0) exit_code_ = 1;
            application_.finish_shutdown(); finished_ = true;
        } else wait_until(std::max(0, max_wait_ms), *shutdown_deadline_);
        return;
    }
    if (startup_deadline_) {
        // Stay outside the active VCTL pair until the backend confirms its initial STOP.
        // This preserves activation status and the telemetry contract for every active peer.
        application_.service();
        if (application_.last_fault() || Clock::now() >= *startup_deadline_) {
            DiagnosticOutput::report(config_.diagnostics, "[agent] startup failed: no confirmed initial STOP\n");
            exit_code_ = 1;
            request_shutdown();
        } else if (application_.startup_ready()) {
            startup_deadline_.reset();
            if (!network_.connect()) disconnected();
        } else wait_until(max_wait_ms, *startup_deadline_);
        return;
    }
    if (retry_) {
        application_.service();
        if (!application_.healthy()) { exit_code_ = 1; request_shutdown(); return; }
        if (Clock::now() < *retry_) { wait_until(max_wait_ms, *retry_); return; }
        retry_.reset();
        if (!network_.connect()) disconnected();
        return;
    }
    network_.poll_once(max_wait_ms);
    if (network_.phase() == NetworkPhase::Disconnected) disconnected();
}
} // namespace vctl::vehicle
