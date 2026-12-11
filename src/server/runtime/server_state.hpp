#pragma once

// Private routing state: not part of the shared VCTL API.
#include "server/control/application_guard.hpp"
#include "server/auth/auth.hpp"
#include "server/control/control_gate.hpp"
#include "server/auth/credentials.hpp"
#include "server/pairing/pair_registry.hpp"
#include "vctl/frame_parser.hpp"
#include "vctl/protocol.hpp"
#include "vctl/transport.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace vctl::server_runtime {

namespace protocol = vctl::protocol;
namespace net = vctl::net;
namespace auth = vctl::server::auth;
namespace server = vctl::server;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

inline constexpr auto AUTH_TIMEOUT = 5000ms;
inline constexpr auto TX_STALL_TIMEOUT = 1000ms;
inline constexpr auto POLL_MAX_WAIT = 50ms;
inline constexpr std::size_t MAX_PEERS = 64;
inline constexpr std::size_t MAX_REQUIRED_EVENTS = 16;

enum class Phase { SendingChallenge, AwaitResponse, Authenticated, Closing };
enum class TxKind { None, Required, Control, Telemetry };

struct Peer {
    net::UniqueFd socket;
    protocol::FrameParser parser;
    net::TxCursor tx;
    TxKind tx_kind = TxKind::None;
    std::uint32_t tx_control_seq = 0;
    server::ConnectionGeneration tx_controller_generation = 0;
    std::optional<protocol::Telemetry> tx_telemetry;
    std::optional<std::uint32_t> tx_unstop_seq;
    std::deque<protocol::Message> required;
    std::optional<protocol::Telemetry> latest_telemetry;
    auth::Nonce nonce{};
    Phase phase = Phase::SendingChallenge;
    Clock::time_point deadline{};
    // Absent only between TX episodes; selecting/replacing a frame is not progress.
    std::optional<Clock::time_point> tx_progress;
    std::string owner_id;
    std::string pair_id;
    server::ConnectionGeneration generation = 0;
    std::uint8_t disconnect_reason = 3; // CONNECTION_FAILED
    bool closed = false;
    // Nhận quyền sở hữu socket và tạo trạng thái RX/TX riêng cho kết nối.
    explicit Peer(int fd) : socket(fd) {}
};

struct PairFlow {
    bool active = false;
    server::ControlGate gate;
    std::uint32_t controller_watermark = 0;
    std::uint32_t telemetry_watermark = 0;
    // Một giao dịch UNSTOP hoặc một kết quả muộn đã bị STOP hủy.
    struct UnstopTxn {
        std::uint32_t sequence;
        server::ConnectionGeneration controller;
        server::ConnectionGeneration vehicle;
        bool started = false;
        bool sent = false;
        bool canceled = false;
        Clock::time_point cancellation_deadline{};
    };
    std::optional<UnstopTxn> unstop;
};

struct Server {
    const server::CredentialMap& credentials;
    server::PairRegistry registry;
    std::map<std::string, PairFlow> flows;
    std::vector<Peer> peers;
    server::ConnectionGeneration next_generation = 1;

    explicit Server(const server::CredentialMap& config);
    Peer* find(server::ConnectionGeneration generation);
    Peer* counterpart(const Peer& peer);
    PairFlow& flow(const Peer& peer);
    bool required(Peer& peer, const protocol::Message& message);
    void error(Peer& peer, std::uint8_t code, std::uint8_t related);
    void failure(Peer& peer, const protocol::Message& message);
    void cancel_unstop(PairFlow& state, Peer& vehicle);
    void activate(Peer& peer);
    bool has_control_work(const Peer& peer);
    bool has_tx_work(const Peer& peer);
    void update_tx_episode(Peer& peer, Clock::time_point now);
    bool expire_tx(Peer& peer, Clock::time_point now);
    bool expire_auth(Peer& peer, Clock::time_point now);
    void sync_zero_byte_tx(Peer& peer);
    bool choose_next(Peer& peer);
    void flush(Peer& peer);
    void handle_controller(Peer& peer, const protocol::Message& message);
    void fatal_vehicle(Peer& peer, std::uint8_t related);
    void handle_vehicle(Peer& peer, const protocol::Message& message);
    void handle_frame(Peer& peer, const protocol::RawFrame& raw);
    void receive(Peer& peer);
    void cleanup();
    void deadlines(Clock::time_point now);
    int poll_timeout_ms(Clock::time_point now) const;
};

} // namespace vctl::server_runtime
