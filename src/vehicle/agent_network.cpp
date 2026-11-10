#include "vehicle/agent_network.hpp"

#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <utility>

namespace vctl::vehicle {
namespace {
using namespace std::chrono_literals;
constexpr auto TX_STALL = 1000ms;

int hex_digit(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool id_character(unsigned char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}
bool keepalive(int fd) noexcept {
    const int on = 1, idle = 5, interval = 2, count = 3;
    return ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on)) == 0 &&
           ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle)) == 0 &&
           ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval)) == 0 &&
           ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count)) == 0;
}
} // namespace

bool valid_network_config(const NetworkConfig& config) noexcept {
    const char* secret = std::getenv("VCTL_PSK_HEX");
    if (!secret || std::strlen(secret) != 64 || config.host.empty() ||
        config.host.find('\0') != std::string::npos || config.port == 0 ||
        config.client_id.empty() || config.client_id.size() > protocol::CLIENT_ID_SIZE ||
        config.connect_timeout.count() <= 0 || config.auth_timeout.count() <= 0 ||
        config.connect_timeout.count() > std::numeric_limits<int>::max() ||
        config.auth_timeout.count() > std::numeric_limits<int>::max()) return false;
    for (unsigned i = 0; i < 64; ++i) if (hex_digit(secret[i]) < 0) return false;
    for (const auto c : config.client_id) if (!id_character(static_cast<unsigned char>(c))) return false;
    return true;
}

AgentNetwork::AgentNetwork(NetworkConfig config, NetworkObserver& observer,
                           NetworkApplication* application)
    : config_(std::move(config)), observer_(observer), application_(application) {}

AgentNetwork::~AgentNetwork() {
    // Destruction closes silently: observer may already be tearing down.
    socket_.reset();
    if (application_ && phase_ != NetworkPhase::Disconnected)
        application_->network_event({NetworkEventKind::Disconnected, incarnation_,
            peer_lifecycle_, NetworkPhase::Disconnected, NetworkFailure::Requested});
    OPENSSL_cleanse(psk_.data(), psk_.size());
}

bool AgentNetwork::prepare() {
    if (phase_ != NetworkPhase::Disconnected) return false;
    prepared_ = false;
    OPENSSL_cleanse(psk_.data(), psk_.size());
    id_.fill(0);
    const char* secret = std::getenv("VCTL_PSK_HEX");
    if (!valid_network_config(config_)) {
        retire(NetworkFailure::Configuration); return false;
    }
    for (std::size_t i = 0; i < 32; ++i) {
        const int hi = hex_digit(secret[2 * i]), lo = hex_digit(secret[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            OPENSSL_cleanse(psk_.data(), psk_.size());
            retire(NetworkFailure::Configuration); return false;
        }
        psk_[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    for (std::size_t i = 0; i < config_.client_id.size(); ++i) {
        if (!id_character(static_cast<unsigned char>(config_.client_id[i]))) {
            OPENSSL_cleanse(psk_.data(), psk_.size());
            retire(NetworkFailure::Configuration); return false;
        }
        id_[i] = static_cast<std::uint8_t>(config_.client_id[i]);
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* raw = nullptr;
    const auto service = std::to_string(config_.port);
    const int rc = ::getaddrinfo(config_.host.c_str(), service.c_str(), &hints, &raw);
    std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> addresses(raw, ::freeaddrinfo);
    if (rc == 0) {
        for (auto* item = raw; item; item = item->ai_next) {
            if ((item->ai_family != AF_INET && item->ai_family != AF_INET6) ||
                item->ai_addrlen > sizeof(address_)) continue;
            std::memcpy(&address_, item->ai_addr, item->ai_addrlen);
            address_length_ = item->ai_addrlen;
            family_ = item->ai_family;
            prepared_ = true;
            failure_ = NetworkFailure::None;
            return true;
        }
    }
    OPENSSL_cleanse(psk_.data(), psk_.size());
    retire(NetworkFailure::Resolution);
    return false;
}

bool AgentNetwork::connect() {
    if (!prepared_ || phase_ != NetworkPhase::Disconnected) return false;
    if (incarnation_ == std::numeric_limits<std::uint64_t>::max()) {
        retire(NetworkFailure::IncarnationExhausted); return false;
    }
    ++incarnation_;
    parser_.reset(); tx_.clear(); tx_progress_.reset(); tx_auth_ = false; tx_telemetry_.reset();
    peer_lifecycle_ = 0;
    failure_ = NetworkFailure::None;
    socket_.reset(::socket(family_, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP));
    if (!socket_ || !keepalive(socket_.get())) {
        retire(NetworkFailure::Socket); return false;
    }
    phase_ = NetworkPhase::Connecting;
    deadline_ = Clock::now() + config_.connect_timeout;
    const int rc = ::connect(socket_.get(), reinterpret_cast<const sockaddr*>(&address_),
                             address_length_);
    if (rc == 0) {
        established();
    } else if (errno != EINPROGRESS) {
        retire(NetworkFailure::Connect);
    }
    return phase_ != NetworkPhase::Disconnected;
}

void AgentNetwork::established() {
    check_deadlines();
    if (phase_ == NetworkPhase::Disconnected) return;
    phase_ = NetworkPhase::WaitChallenge;
    deadline_ = Clock::now() + config_.auth_timeout;
    emit(NetworkEventKind::Connected);
}

bool AgentNetwork::authenticated() const noexcept {
    return phase_ == NetworkPhase::AuthenticatedWaiting || phase_ == NetworkPhase::PeerOnline;
}

void AgentNetwork::emit(NetworkEventKind kind, std::uint8_t code, std::uint8_t reason) noexcept {
    const NetworkEvent event{kind, incarnation_, peer_lifecycle_, phase_, failure_, code, reason};
    if (application_) application_->network_event(event);
    observer_.observe(event);
}

void AgentNetwork::retire(NetworkFailure failure, std::uint8_t code) noexcept {
    socket_.reset();
    phase_ = NetworkPhase::Disconnected;
    failure_ = failure;
    deadline_.reset(); tx_progress_.reset();
    tx_.clear(); tx_auth_ = false; tx_telemetry_.reset();
    // FrameParser::feed owns its active stack; reset only after it returns.
    if (!feeding_) parser_.reset();
    emit(NetworkEventKind::Disconnected, code);
    peer_lifecycle_ = 0;
}

void AgentNetwork::disconnect() noexcept { retire(NetworkFailure::Requested); }

void AgentNetwork::check_deadlines() {
    if (phase_ == NetworkPhase::Disconnected) return;
    if (application_) {
        application_->check_time();
        if (!application_->healthy()) { retire(NetworkFailure::Resource); return; }
    }
    const auto now = Clock::now();
    if (deadline_ && now >= *deadline_) {
        retire(phase_ == NetworkPhase::Connecting ? NetworkFailure::ConnectTimeout
                                                  : NetworkFailure::AuthTimeout);
    } else if (tx_progress_ && !tx_.empty() && now - *tx_progress_ >= TX_STALL) {
        retire(NetworkFailure::TxStall);
    }
}

void AgentNetwork::select_required() noexcept {
    if (!application_ || !authenticated()) return;
    // A selected zero-byte snapshot remains application-owned/replaceable.
    // Preserve its no-progress origin even when replacing it or yielding to FIFO.
    if (tx_telemetry_ && !tx_.started()) {
        tx_.clear(); tx_telemetry_.reset();
    }
    if (!tx_.empty()) return;
    auto message = application_->take_required();
    if (!message && phase_ == NetworkPhase::PeerOnline) {
        if (const auto sample = application_->telemetry()) message = *sample;
    }
    if (!message) { tx_progress_.reset(); return; }
    try {
        auto encoded = protocol::encode_frame(*message);
        auto* bytes = std::get_if<std::vector<std::uint8_t>>(&encoded);
        if (!bytes || !tx_.set_unsent_frame(std::move(*bytes))) {
            retire(NetworkFailure::Resource); return;
        }
        tx_auth_ = false;
        if (const auto* sample = std::get_if<protocol::Telemetry>(&*message))
            tx_telemetry_ = sample->telemetry_seq;
        if (!tx_progress_) tx_progress_ = Clock::now();
    } catch (...) {
        retire(NetworkFailure::Resource);
    }
}

int AgentNetwork::wait_ms(int cap) const {
    auto next = deadline_;
    if (application_) {
        const auto app = application_->next_deadline();
        if (app && (!next || *app < *next)) next = app;
    }
    if (tx_progress_ && !tx_.empty()) {
        const auto stall = *tx_progress_ + TX_STALL;
        if (!next || stall < *next) next = stall;
    }
    if (!next) return cap;
    const auto left = *next - Clock::now();
    if (left <= Clock::duration::zero()) return 0;
    // Round UP: a positive sub-ms remainder must not cause idle spinning.
    const auto ms = std::chrono::ceil<std::chrono::milliseconds>(left).count();
    return static_cast<int>(std::min<std::int64_t>(cap, ms));
}

void AgentNetwork::poll_once(int max_wait_ms) {
    // Backend SAFE/recovery continues while disconnected; no network replay.
    if (phase_ == NetworkPhase::Disconnected) {
        if (application_) application_->service();
        return;
    }
    if (max_wait_ms < 0) { retire(NetworkFailure::Configuration); return; }
    // An already-expired network deadline must retire/fence before backend
    // progress can accept even a still-fresh candidate on this unusable session.
    check_deadlines();
    if (phase_ == NetworkPhase::Disconnected) return;
    if (application_) application_->service();
    check_deadlines();
    select_required();
    if (phase_ == NetworkPhase::Disconnected) return;
    const auto generation = incarnation_;
    pollfd pfd{socket_.get(), POLLIN, 0};
    if (phase_ == NetworkPhase::Connecting || !tx_.empty()) pfd.events |= POLLOUT;
    const int result = ::poll(&pfd, 1, wait_ms(max_wait_ms));
    const int error = errno;
    check_deadlines(); // Readiness at the deadline never rescues late auth/connect.
    if (phase_ == NetworkPhase::Disconnected || generation != incarnation_) return;
    if (result < 0) {
        if (error != EINTR) retire(NetworkFailure::Poll);
        return;
    }
    if (result == 0) {
        if (application_) application_->service();
        check_deadlines();
        return;
    }
    if (pfd.revents & POLLNVAL) { retire(NetworkFailure::Socket); return; }
    if (phase_ == NetworkPhase::Connecting && (pfd.revents & (POLLOUT | POLLIN | POLLERR | POLLHUP))) {
        int socket_error = 0;
        socklen_t length = sizeof(socket_error);
        if (::getsockopt(socket_.get(), SOL_SOCKET, SO_ERROR, &socket_error, &length) != 0 ||
            socket_error != 0) { retire(NetworkFailure::Connect); return; }
        established();
        if (phase_ == NetworkPhase::Disconnected) return;
    }
    // Definitive loss takes priority over buffered messages, especially future controls.
    if (pfd.revents & (POLLERR | POLLHUP)) { retire(NetworkFailure::Socket); return; }
    if (pfd.revents & POLLIN) receive();
    if (phase_ != NetworkPhase::Disconnected && (pfd.revents & POLLOUT)) flush();
    if (application_) application_->service();
    check_deadlines();
}

void AgentNetwork::receive() {
    for (unsigned budget = 0; budget < 4; ++budget) {
        check_deadlines();
        if (phase_ == NetworkPhase::Disconnected) return;
        std::array<std::uint8_t, 1024> bytes{};
        const auto io = net::recv_some(socket_.get(), bytes.data(), bytes.size());
        switch (io.status) {
        case net::IoStatus::Progress:
            try {
                feeding_ = true;
                const auto parsed = parser_.feed(bytes.data(), io.bytes,
                    [this](protocol::RawFrame&& frame) noexcept {
                        if (phase_ == NetworkPhase::Disconnected) return;
                        try {
                            check_deadlines();
                            if (phase_ != NetworkPhase::Disconnected) {
                                dispatch(std::move(frame));
                                check_deadlines();
                                select_required();
                            }
                        } catch (...) { retire(NetworkFailure::Resource); }
                    });
                feeding_ = false;
                if (phase_ != NetworkPhase::Disconnected && parsed.status != protocol::ParseStatus::Ok)
                    retire(NetworkFailure::Framing);
            } catch (...) { feeding_ = false; retire(NetworkFailure::Resource); }
            if (phase_ == NetworkPhase::Disconnected) { parser_.reset(); return; }
            break;
        case net::IoStatus::Interrupted: break;
        case net::IoStatus::WouldBlock: return;
        case net::IoStatus::Closed:
            retire(parser_.finish_on_eof() == protocol::ParseStatus::Ok
                       ? NetworkFailure::Eof : NetworkFailure::TruncatedEof);
            return;
        case net::IoStatus::Error: retire(NetworkFailure::Socket); return;
        }
    }
}

void AgentNetwork::flush() {
    for (unsigned budget = 0; budget < 4; ++budget) {
        check_deadlines();
        select_required();
        if (phase_ == NetworkPhase::Disconnected || tx_.empty()) return;
        const auto io = net::send_some(socket_.get(), tx_.current_data(), tx_.remaining());
        switch (io.status) {
        case net::IoStatus::Progress:
            if (tx_telemetry_ && !tx_.started())
                application_->telemetry_started(*tx_telemetry_);
            if (!tx_.advance(io.bytes)) { retire(NetworkFailure::Socket); return; }
            tx_progress_ = Clock::now();
            if (tx_.empty()) {
                tx_telemetry_.reset();
                tx_progress_.reset();
                if (tx_auth_) { tx_auth_ = false; emit(NetworkEventKind::ResponseSent); }
                select_required();
            }
            break;
        case net::IoStatus::Interrupted: break;
        case net::IoStatus::WouldBlock: return;
        case net::IoStatus::Closed:
        case net::IoStatus::Error: retire(NetworkFailure::Socket); return;
        }
    }
}

void AgentNetwork::dispatch(protocol::RawFrame&& frame) {
    const auto decoded = protocol::decode_payload(frame.message_type, frame.payload);
    const auto* message = std::get_if<protocol::Message>(&decoded);
    if (!message) { retire(NetworkFailure::Protocol); return; }
    if (phase_ == NetworkPhase::WaitChallenge) {
        const auto* challenge = std::get_if<protocol::AuthChallenge>(message);
        if (!challenge) { retire(NetworkFailure::Protocol); return; }
        protocol::AuthResponse response;
        response.client_id_field = id_;
        std::array<std::uint8_t, 64> input{};
        std::copy(challenge->nonce.begin(), challenge->nonce.end(), input.begin());
        std::copy(id_.begin(), id_.end(), input.begin() + challenge->nonce.size());
        unsigned length = 0;
        if (!::HMAC(::EVP_sha256(), psk_.data(), static_cast<int>(psk_.size()),
                    input.data(), input.size(), response.authenticator.data(), &length) ||
            length != response.authenticator.size()) {
            retire(NetworkFailure::Resource); return;
        }
        auto encoded = protocol::encode_frame(response);
        auto* bytes = std::get_if<std::vector<std::uint8_t>>(&encoded);
        if (!bytes || !tx_.set_unsent_frame(std::move(*bytes))) {
            retire(NetworkFailure::Resource); return;
        }
        tx_progress_ = Clock::now();
        tx_auth_ = true;
        phase_ = NetworkPhase::WaitAuthResult;
        emit(NetworkEventKind::Challenge);
        return;
    }
    if (phase_ == NetworkPhase::WaitAuthResult) {
        const auto* result = std::get_if<protocol::AuthResult>(message);
        if (!result || result->result_code > 4 || !tx_.empty()) {
            retire(NetworkFailure::Protocol); return;
        }
        if (result->result_code != 0) {
            retire(NetworkFailure::AuthRejected, result->result_code); return;
        }
        deadline_.reset();
        phase_ = NetworkPhase::AuthenticatedWaiting;
        emit(NetworkEventKind::Authenticated);
        return;
    }
    if (!authenticated()) { retire(NetworkFailure::Protocol); return; }
    if (const auto* peer = std::get_if<protocol::PeerStatus>(message)) {
        if (peer->peer_state > 1 || peer->reason > 4) {
            retire(NetworkFailure::Protocol); return;
        }
        if (peer->peer_state == 1 && phase_ != NetworkPhase::PeerOnline) {
            if (peer_lifecycle_ == std::numeric_limits<std::uint64_t>::max()) {
                retire(NetworkFailure::IncarnationExhausted); return;
            }
            ++peer_lifecycle_;
        }
        phase_ = peer->peer_state == 1 ? NetworkPhase::PeerOnline
                                       : NetworkPhase::AuthenticatedWaiting;
        emit(NetworkEventKind::PeerStatus, peer->peer_state, peer->reason);
        return;
    }
    if (const auto* error = std::get_if<protocol::ErrorMessage>(message)) {
        if (error->error_code < 1 || error->error_code > 7) {
            retire(NetworkFailure::Protocol); return;
        }
        emit(NetworkEventKind::ServerError, error->error_code, error->related_message_type);
        // No outgoing application messages exist in this slice. Any Server error
        // therefore terminates rather than guessing how to repair correlation.
        retire(NetworkFailure::Protocol); return;
    }
    if (std::holds_alternative<protocol::ControlState>(*message) ||
        std::holds_alternative<protocol::Stop>(*message) ||
        std::holds_alternative<protocol::Unstop>(*message)) {
        if (!application_) { retire(NetworkFailure::UnsupportedApplication); return; }
        const bool valid = application_->dispatch(*message);
        if (!application_->healthy()) retire(NetworkFailure::Resource);
        else if (!valid) retire(NetworkFailure::Protocol);
        return;
    }
    retire(NetworkFailure::Protocol); // wrong direction, duplicate auth, etc.
}

const char* network_failure_name(NetworkFailure failure) noexcept {
    switch (failure) {
    case NetworkFailure::None: return "none";
    case NetworkFailure::Configuration: return "configuration";
    case NetworkFailure::Resolution: return "resolution";
    case NetworkFailure::Connect: return "connect";
    case NetworkFailure::ConnectTimeout: return "connect-timeout";
    case NetworkFailure::AuthTimeout: return "auth-timeout";
    case NetworkFailure::AuthRejected: return "auth-rejected";
    case NetworkFailure::Framing: return "framing";
    case NetworkFailure::Protocol: return "protocol";
    case NetworkFailure::UnsupportedApplication: return "unsupported-application";
    case NetworkFailure::Eof: return "eof";
    case NetworkFailure::TruncatedEof: return "truncated-eof";
    case NetworkFailure::Socket: return "socket";
    case NetworkFailure::Poll: return "poll";
    case NetworkFailure::TxStall: return "tx-stall";
    case NetworkFailure::Resource: return "resource";
    case NetworkFailure::IncarnationExhausted: return "incarnation-exhausted";
    case NetworkFailure::Requested: return "requested";
    }
    return "unknown";
}
} // namespace vctl::vehicle
