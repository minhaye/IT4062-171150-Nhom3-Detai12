#pragma once

#include "vctl/frame_parser.hpp"
#include "vctl/transport.hpp"

#include <sys/socket.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace vctl::vehicle {

struct NetworkConfig {
    std::string host = "127.0.0.1";
    std::uint16_t port = 9000;
    std::string client_id;
    std::chrono::milliseconds connect_timeout{5000};
    std::chrono::milliseconds auth_timeout{7000};
};

enum class NetworkPhase {
    Disconnected, Connecting, WaitChallenge, WaitAuthResult,
    AuthenticatedWaiting, PeerOnline
};
enum class NetworkFailure {
    None, Configuration, Resolution, Connect, ConnectTimeout, AuthTimeout,
    AuthRejected, Framing, Protocol, UnsupportedApplication, Eof, TruncatedEof,
    Socket, Poll, TxStall, Resource, IncarnationExhausted, Requested
};
enum class NetworkEventKind {
    Connected, Challenge, ResponseSent, Authenticated, PeerStatus, ServerError,
    Disconnected
};
struct NetworkEvent {
    NetworkEventKind kind;
    std::uint64_t connection;
    std::uint64_t peer_lifecycle;
    NetworkPhase phase;
    NetworkFailure failure = NetworkFailure::None;
    std::uint8_t code = 0;
    std::uint8_t reason = 0;
};

// Internal Agent boundary, NOT a shared VCTL API. Observer must be prompt,
// nonthrowing and non-reentrant (must not mutate this client in a callback).
// Events observe communication only; no event grants actuation permission.
class NetworkObserver {
public:
    virtual ~NetworkObserver() = default;
    virtual void observe(const NetworkEvent& event) noexcept = 0;
};

// Internal, single-thread application port. Unlike the diagnostic observer,
// this port may update its OWN safety/backend/outbox state, never AgentNetwork.
// Network pulls owned required events after a callback returns. No inline calls
// back into the network, retained Message references or blocking work are legal.
class NetworkApplication {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    virtual ~NetworkApplication() = default;
    virtual void network_event(const NetworkEvent& event) noexcept = 0;
    virtual bool dispatch(const protocol::Message& message) noexcept = 0;
    virtual void check_time() noexcept = 0;
    virtual void service() noexcept = 0;
    virtual std::optional<TimePoint> next_deadline() const noexcept = 0;
    virtual std::optional<protocol::Message> take_required() noexcept = 0;
    // The application owns the sole latest unsent snapshot until first-byte TX.
    // Defaults preserve network-only/required-only adapters.
    virtual std::optional<protocol::Telemetry> telemetry() const noexcept { return std::nullopt; }
    virtual void telemetry_started(std::uint32_t) noexcept {}
    virtual bool healthy() const noexcept = 0;
};

class AgentNetwork {
public:
    using Clock = std::chrono::steady_clock;
    explicit AgentNetwork(NetworkConfig config, NetworkObserver& observer,
                          NetworkApplication* application = nullptr);
    ~AgentNetwork();
    AgentNetwork(const AgentNetwork&) = delete;
    AgentNetwork& operator=(const AgentNetwork&) = delete;

    // Validate VCTL_PSK_HEX and canonical ID before DNS or socket creation.
    // DNS is synchronous startup-only; never call during a live session.
    // Resolve once, selecting the first usable TCP address (no address failover).
    bool prepare();
    // Explicit reconnect only. Caller owns later retry/backoff policy. Each call
    // starts a fresh incarnation, never resumes retired RX/TX/auth state.
    bool connect();
    // One bounded poll turn, at most 4 calls/direction, 1024 bytes/RX call.
    // max_wait_ms >= 0 is the caller's outer deadline cap; nearest internal
    // monotonic deadline may shorten it. Idle sockets do not request POLLOUT.
    void poll_once(int max_wait_ms);
    void disconnect() noexcept;

    NetworkPhase phase() const noexcept { return phase_; }
    NetworkFailure failure() const noexcept { return failure_; }
    std::uint64_t incarnation() const noexcept { return incarnation_; }
    bool authenticated() const noexcept;

private:
    void established();
    void receive();
    void flush();
    void dispatch(protocol::RawFrame&& frame);
    void check_deadlines();
    void select_required() noexcept;
    int wait_ms(int cap) const;
    void retire(NetworkFailure failure, std::uint8_t code = 0) noexcept;
    void emit(NetworkEventKind kind, std::uint8_t code = 0,
              std::uint8_t reason = 0) noexcept;

    NetworkConfig config_;
    NetworkObserver& observer_;
    NetworkApplication* application_; // borrowed; must outlive this network
    net::UniqueFd socket_;
    protocol::FrameParser parser_;
    net::TxCursor tx_;
    std::array<std::uint8_t, 32> psk_{};
    std::array<std::uint8_t, protocol::CLIENT_ID_SIZE> id_{};
    sockaddr_storage address_{};
    socklen_t address_length_ = 0;
    int family_ = 0;
    bool prepared_ = false;
    bool feeding_ = false;
    bool tx_auth_ = false;
    std::optional<std::uint32_t> tx_telemetry_;
    NetworkPhase phase_ = NetworkPhase::Disconnected;
    NetworkFailure failure_ = NetworkFailure::None;
    std::uint64_t incarnation_ = 0;
    std::uint64_t peer_lifecycle_ = 0;
    std::optional<Clock::time_point> deadline_;
    std::optional<Clock::time_point> tx_progress_;
};

const char* network_failure_name(NetworkFailure failure) noexcept;
// Configuration/credential validation only: no DNS, socket, secret diagnostics.
bool valid_network_config(const NetworkConfig& config) noexcept;

} // namespace vctl::vehicle
