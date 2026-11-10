// I-03A TEST HARNESS ONLY. No VehicleSafety/backend; never emits application TX.
#include "vehicle/agent_network.hpp"

#include <algorithm>
#include <charconv>
#include <csignal>
#include <iostream>
#include <limits>
#include <string_view>

namespace {
using namespace vctl::vehicle;
volatile std::sig_atomic_t stopped = 0;
void stop(int) { stopped = 1; }
bool number(std::string_view text, int& value) {
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return !text.empty() && text.front() >= '0' && text.front() <= '9' &&
           result.ec == std::errc{} && result.ptr == text.data() + text.size() && value > 0;
}
int usage() {
    std::cerr << "TEST ONLY: vehicle-network-harness --id ID [--host HOST] [--port PORT] "
                 "[--connect-timeout-ms N] [--auth-timeout-ms N] [--run-ms N]\n"
                 "VCTL_PSK_HEX required; no backend, application handlers or automatic retry.\n";
    return 2;
}
struct Output : NetworkObserver {
    void observe(const NetworkEvent& event) noexcept override {
        const char* label = "DISCONNECTED";
        switch (event.kind) {
        case NetworkEventKind::Connected: label = "TCP_CONNECTED"; break;
        case NetworkEventKind::Challenge: label = "AUTH_CHALLENGE_VALID"; break;
        case NetworkEventKind::ResponseSent: label = "AUTH_RESPONSE_SENT"; break;
        case NetworkEventKind::Authenticated: label = "AUTH_RESULT_OK_WAITING"; break;
        case NetworkEventKind::PeerStatus:
            label = event.code == 1 ? "PEER_ONLINE_OBSERVED" : "PEER_OFFLINE_OBSERVED"; break;
        case NetworkEventKind::ServerError: label = "SERVER_ERROR"; break;
        case NetworkEventKind::Disconnected: break;
        }
        std::cout << "TEST_NETWORK " << label << " connection=" << event.connection
                  << " peer_lifecycle=" << event.peer_lifecycle
                  << " code=" << unsigned(event.code) << " reason=" << unsigned(event.reason)
                  << " failure=" << network_failure_name(event.failure) << std::endl;
    }
};
int run(int argc, char** argv) {
    NetworkConfig config;
    int run_ms = 10000;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc) return usage();
        const std::string_view flag = argv[i], value = argv[i + 1];
        int numeric = 0;
        if (flag == "--id") config.client_id = value;
        else if (flag == "--host") config.host = value;
        else if (flag == "--port") {
            if (!number(value, numeric) || numeric > 65535) return usage();
            config.port = static_cast<std::uint16_t>(numeric);
        } else if (flag == "--connect-timeout-ms" || flag == "--auth-timeout-ms" || flag == "--run-ms") {
            if (!number(value, numeric)) return usage();
            if (flag == "--run-ms") run_ms = numeric;
            else if (flag == "--connect-timeout-ms") config.connect_timeout = std::chrono::milliseconds(numeric);
            else config.auth_timeout = std::chrono::milliseconds(numeric);
        } else return usage();
    }
    Output output;
    AgentNetwork network(std::move(config), output);
    if (!network.prepare()) return 2;
    struct sigaction action{};
    action.sa_handler = stop;
    sigemptyset(&action.sa_mask);
    if (::sigaction(SIGINT, &action, nullptr) != 0 || ::sigaction(SIGTERM, &action, nullptr) != 0)
        return 1;
    std::cout << "TEST ONLY: network/auth observation; NO safety/backend/E2E readiness" << std::endl;
    if (!network.connect()) return 1;
    const auto end = AgentNetwork::Clock::now() + std::chrono::milliseconds(run_ms);
    while (!stopped && network.phase() != NetworkPhase::Disconnected) {
        const auto left = end - AgentNetwork::Clock::now();
        if (left <= AgentNetwork::Clock::duration::zero()) break;
        const auto cap = std::chrono::ceil<std::chrono::milliseconds>(left).count();
        network.poll_once(static_cast<int>(std::min<std::int64_t>(cap, 1000)));
    }
    if (network.phase() == NetworkPhase::Disconnected)
        return network.failure() == NetworkFailure::AuthRejected ? 2 : 1;
    const bool observed_auth = network.authenticated();
    network.disconnect();
    // Success means only a bounded, authenticated observation, not application readiness.
    return observed_auth ? 0 : 1;
}
} // namespace
int main(int argc, char** argv) {
    try { return run(argc, argv); }
    catch (...) { std::cerr << "network harness resource failure\n"; return 1; }
}
