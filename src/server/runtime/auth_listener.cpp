#include "server/control/application_guard.hpp"
#include "server/auth/auth.hpp"
#include "server/auth/credentials.hpp"
#include "server/pairing/pair_registry.hpp"
#include "vctl/frame_parser.hpp"
#include "vctl/protocol.hpp"
#include "vctl/transport.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {
namespace protocol = vctl::protocol;
namespace net = vctl::net;
namespace auth = vctl::server::auth;
namespace server = vctl::server;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto AUTH_TIMEOUT = 5000ms;
constexpr auto TX_STALL_TIMEOUT = 1000ms;
constexpr std::size_t MAX_PEERS = 64; // M2-B test capacity; không phải số cặp đã active.
constexpr std::size_t MAX_PENDING_FRAMES = 3;
volatile std::sig_atomic_t stop_requested = 0;
// Đặt cờ yêu cầu vòng lặp chính dừng khi nhận tín hiệu.
void on_signal(int) { stop_requested = 1; }

enum class Phase { SendingChallenge, AwaitResponse, Authenticated, Closing };

struct Peer {
    net::UniqueFd socket;
    protocol::FrameParser parser;
    net::TxCursor tx;
    std::deque<std::vector<std::uint8_t>> pending;
    auth::Nonce nonce{};
    Phase phase = Phase::SendingChallenge;
    Clock::time_point deadline{};
    Clock::time_point tx_progress = Clock::now();
    std::string owner_id;
    std::string pair_id;
    server::ConnectionGeneration generation = 0;
    std::uint8_t disconnect_reason = 3; // CONNECTION_FAILED mặc định.
    bool closed = false;

    // Nhận quyền sở hữu socket cùng trạng thái xác thực riêng của kết nối.
    explicit Peer(int fd) : socket(fd) {}
};

// Mã hóa và xếp khung theo thứ tự gửi; trả false nếu lỗi hoặc hàng đợi đầy.
bool queue_message(Peer& peer, const protocol::Message& message) {
    auto encoded = protocol::encode_frame(message);
    auto* frame = std::get_if<std::vector<std::uint8_t>>(&encoded);
    if (!frame) return false;
    if (peer.tx.empty()) {
        peer.tx_progress = Clock::now();
        return peer.tx.set_unsent_frame(std::move(*frame));
    }
    if (peer.pending.size() >= MAX_PENDING_FRAMES) return false;
    peer.pending.push_back(std::move(*frame));
    return true;
}

// Xếp phản hồi lỗi rồi chuyển sang đóng sau khi gửi; đóng ngay nếu không xếp được.
void queue_failure(Peer& peer, const protocol::Message& message) {
    if (!queue_message(peer, message)) {
        peer.closed = true;
        return;
    }
    peer.phase = Phase::Closing; // Chỉ đóng sau khi byte trả lời đã được gửi hết.
}

// Gửi tối đa bốn lượt không chặn và giữ nguyên khung đang gửi dở.
// Chỉ bắt đầu hạn xác thực sau khi gửi trọn challenge; đóng sau phản hồi cuối.
void flush_tx(Peer& peer) {
    for (int attempts = 0; attempts < 4 && !peer.closed; ++attempts) {
        if (peer.tx.empty()) {
            if (!peer.pending.empty()) {
                auto next = std::move(peer.pending.front());
                peer.pending.pop_front();
                if (!peer.tx.set_unsent_frame(std::move(next))) { peer.closed = true; return; }
                peer.tx_progress = Clock::now();
            } else {
                if (peer.phase == Phase::SendingChallenge) {
                    // AUTH_TIMEOUT chỉ bắt đầu sau khi gửi trọn frame challenge.
                    peer.phase = Phase::AwaitResponse;
                    peer.deadline = Clock::now() + AUTH_TIMEOUT;
                } else if (peer.phase == Phase::Closing) {
                    peer.closed = true;
                }
                return;
            }
        }
        const auto io = net::send_some(peer.socket.get(), peer.tx.current_data(), peer.tx.remaining());
        if (io.status == net::IoStatus::WouldBlock) return;
        if (io.status == net::IoStatus::Interrupted) continue;
        if (io.status != net::IoStatus::Progress || !peer.tx.advance(io.bytes)) {
            peer.closed = true;
            return;
        }
        peer.tx_progress = Clock::now();
    }
    // Nếu đủ 4 lần gửi mà vừa hoàn thành challenge, để lần kế tiếp cập nhật deadline.
    if (peer.tx.empty() && peer.pending.empty()) {
        if (peer.phase == Phase::SendingChallenge) {
            peer.phase = Phase::AwaitResponse;
            peer.deadline = Clock::now() + AUTH_TIMEOUT;
        } else if (peer.phase == Phase::Closing) {
            peer.closed = true;
        }
    }
}

// Giải mã khung, xác thực ID/HMAC và gắn quyền sở hữu phiên vào registry.
// Sau xác thực chỉ áp dụng chính sách WAITING, không phát ONLINE hay định tuyến.
void handle_frame(Peer& peer, const protocol::RawFrame& raw,
                  const vctl::server::CredentialMap& credentials,
                  const std::vector<Peer>& peers, server::PairRegistry& registry) {
    if (peer.closed || peer.phase == Phase::Closing) return;
    const auto decoded = protocol::decode_payload(raw.message_type, raw.payload);
    if (const auto* error = std::get_if<protocol::CodecError>(&decoded)) {
        // Unknown bounded type khác với known type sai exact payload length.
        const std::uint8_t code = peer.phase == Phase::Authenticated &&
                                   *error == protocol::CodecError::UnknownMessageType
                                      ? 6 : 7; // UNSUPPORTED_MESSAGE / MALFORMED_MESSAGE.
        if (peer.phase == Phase::Authenticated) {
            if (!queue_message(peer, protocol::ErrorMessage{code, raw.message_type}))
                peer.closed = true;
        } else {
            queue_failure(peer, protocol::ErrorMessage{code, raw.message_type});
        }
        return;
    }
    const auto& message = std::get<protocol::Message>(decoded);
    if (peer.phase == Phase::AwaitResponse) {
        const auto* response = std::get_if<protocol::AuthResponse>(&message);
        if (!response) {
            queue_failure(peer, protocol::ErrorMessage{1, raw.message_type}); // NOT_AUTHENTICATED
            return;
        }
        const auto id = auth::decode_client_id(response->client_id_field);
        // Sai canonical ID được coi là malformed, không tra registry bằng byte tùy ý.
        if (!id) {
            queue_failure(peer, protocol::ErrorMessage{7, raw.message_type});
            return;
        }
        const auto identity = credentials.find(*id);
        if (identity == credentials.end()) {
            queue_failure(peer, protocol::AuthResult{1}); // UNKNOWN_CLIENT
            return;
        }
        if (!auth::verify_authenticator(identity->second.secret, peer.nonce,
                                         response->client_id_field, response->authenticator)) {
            queue_failure(peer, protocol::AuthResult{2}); // AUTH_FAILED
            return;
        }
        for (const auto& existing : peers) {
            if (&existing != &peer && !existing.closed &&
                existing.phase == Phase::Authenticated && existing.owner_id == *id) {
                queue_failure(peer, protocol::AuthResult{3}); // ALREADY_CONNECTED
                return;
            }
        }
        // Ràng buộc generation với role/pair đã cấu hình, không lấy từ client.
        if (!registry.attach(*id, peer.generation)) {
            queue_failure(peer, protocol::AuthResult{3}); // ALREADY_CONNECTED.
            return;
        }
        peer.owner_id = *id;
        peer.pair_id = identity->second.pair_id;
        peer.phase = Phase::Authenticated;
        // Có đủ hai socket auth KHÔNG đồng nghĩa đã application-active.
        // M3 mới có routing + receipt barrier nên tuyệt đối chưa phát ONLINE.
        if (!queue_message(peer, protocol::AuthResult{0}) ||
            !queue_message(peer, protocol::PeerStatus{0, 0})) {
            peer.closed = true;
        }
        if (registry.both_authenticated(peer.pair_id)) {
            std::cout << "PAIR_PRESENT_WAITING " << peer.pair_id << '\n';
        }
        return;
    }
    if (peer.phase == Phase::Authenticated) {
        const auto credential = credentials.find(peer.owner_id);
        if (credential == credentials.end()) { peer.closed = true; return; }

        // M3-A1: chỉ policy khi WAITING. Chưa có receipt barrier / scheduler nên
        // cặp KHÔNG được phát ONLINE và không có message nào được forward.
        const auto decision = server::check_waiting_message(credential->second.role, message);
        if (decision.action == server::WaitingAction::Drop) return;
        const protocol::ErrorMessage error{decision.error_code, raw.message_type};
        if (decision.action == server::WaitingAction::RejectAndClose) {
            queue_failure(peer, error);
        } else if (!queue_message(peer, error)) {
            peer.closed = true;
        }
    }
}

// Nhận tối đa bốn lượt byte và chuyển khung đầy đủ sang xử lý xác thực/WAITING.
// Đánh dấu đóng khi EOF hoặc lỗi luồng; không cố đồng bộ lại framing hỏng.
void receive_peer(Peer& peer, const vctl::server::CredentialMap& credentials,
                  const std::vector<Peer>& peers, server::PairRegistry& registry) {
    std::array<std::uint8_t, 1024> buffer{};
    for (int i = 0; i < 4 && !peer.closed; ++i) {
        const auto io = net::recv_some(peer.socket.get(), buffer.data(), buffer.size());
        if (io.status == net::IoStatus::WouldBlock) return;
        if (io.status == net::IoStatus::Interrupted) continue;
        if (io.status == net::IoStatus::Closed) {
            // EOF giữa frame là lỗi framing; cả hai đều phải teardown connection.
            peer.disconnect_reason = peer.parser.finish_on_eof() == protocol::ParseStatus::Ok
                                         ? 2 : 3; // DISCONNECTED hoặc CONNECTION_FAILED.
            peer.closed = true;
            return;
        }
        if (io.status != net::IoStatus::Progress) { peer.closed = true; return; }
        const auto result = peer.parser.feed(buffer.data(), io.bytes,
            [&](protocol::RawFrame&& raw) { handle_frame(peer, raw, credentials, peers, registry); });
        if (result.status != protocol::ParseStatus::Ok) {
            peer.closed = true; // Không resynchronize stream bị lỗi fatal.
            return;
        }
    }
}

// Teardown tách khỏi vector::erase để stale generation không làm mất slot mới.
// Nếu counterpart còn sống, gửi OFFLINE với lý do disconnect; không gửi ONLINE
// vì M2-C chưa cho phép cặp bắt đầu traffic điều khiển.
void cleanup_peers(std::vector<Peer>& peers, server::PairRegistry& registry) {
    // Có thể đóng thêm một socket khi thông báo OFFLINE bị backpressure.
    // Duyệt đến khi mọi owner đóng đều được detach, tránh quên slot khi
    // peer cần detach nằm trước peer vừa gây lỗi gửi thông báo.
    bool released = false;
    do {
        released = false;
        for (auto& peer : peers) {
            if (!peer.closed || peer.owner_id.empty()) continue;
            const auto owner_id = std::move(peer.owner_id);
            peer.owner_id.clear(); // Mỗi generation chỉ release đúng một lần.
            released = true;
            const auto counterpart = registry.counterpart(owner_id);
            if (!registry.detach(owner_id, peer.generation)) continue;
            if (counterpart) {
                for (auto& other : peers) {
                    if (!other.closed && other.generation == *counterpart &&
                        other.phase == Phase::Authenticated) {
                        if (!queue_message(other,
                              protocol::PeerStatus{0, peer.disconnect_reason})) {
                            other.closed = true;
                        }
                        break;
                    }
                }
            }
        }
    } while (released);
    peers.erase(std::remove_if(peers.begin(), peers.end(),
                [](const Peer& p) { return p.closed; }), peers.end());
}

// Đọc toàn bộ chuỗi thành cổng 0–65535; trả false nếu chuyển đổi thất bại.
bool parse_port(const std::string& text, std::uint16_t& port) {
    if (text.empty()) return false;
    try {
        std::size_t parsed = 0;
        const auto value = std::stoul(text, &parsed);
        if (parsed != text.size() || value > 65535) return false;
        port = static_cast<std::uint16_t>(value);
        return true;
    } catch (...) { return false; }
}

// Đóng kết nối gửi không tiến triển và xếp AUTH_TIMEOUT khi quá hạn xác thực.
void enforce_deadlines(std::vector<Peer>& peers, Clock::time_point now) {
    for (auto& peer : peers) {
        if (peer.closed) continue;
        if (!peer.tx.empty() && now - peer.tx_progress >= TX_STALL_TIMEOUT) {
            peer.closed = true;
            continue;
        }
        if (peer.phase == Phase::AwaitResponse && now >= peer.deadline) {
            // AUTH_RESULT(TIMEOUT) được gửi best-effort, rồi mới đóng.
            queue_failure(peer, protocol::AuthResult{4});
        }
    }
}

// Chạy vòng poll không chặn để nhận kết nối, xác thực và quản lý hiện diện cặp.
// Kiểm tra hạn và dọn quyền sở hữu từng phiên; không định tuyến dữ liệu điều khiển.
int run(const std::string& ip, std::uint16_t port,
        const vctl::server::CredentialMap& credentials) {
    net::UniqueFd listener(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!listener) { std::perror("socket"); return 1; }
    const int yes = 1;
    (void)::setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    if (::inet_pton(AF_INET, ip.c_str(), &address.sin_addr) != 1) {
        std::cerr << "invalid IPv4 listen address\n"; return 2;
    }
    if (::bind(listener.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::listen(listener.get(), 64) != 0) {
        std::perror("bind/listen"); return 1;
    }
    socklen_t len = sizeof(address);
    if (::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&address), &len) != 0) {
        std::perror("getsockname"); return 1;
    }
    std::cout << "M2-B AUTH-ONLY: NO ROUTING OR ACTUATION\n";
    std::cout << "M2-C PAIR-PRESENCE: NO ROUTING OR ACTUATION\n";
    std::cout << "M3-A1 WAITING-GUARD: NO ROUTING OR ACTUATION\n";
    std::cout << "LISTENING " << ip << ' ' << ntohs(address.sin_port) << std::endl;
    std::vector<Peer> peers;
    server::PairRegistry registry(credentials);
    server::ConnectionGeneration next_generation = 1;
    while (!stop_requested) {
        enforce_deadlines(peers, Clock::now());
        cleanup_peers(peers, registry);

        std::vector<pollfd> pollfds;
        pollfds.reserve(peers.size() + 1);
        pollfds.push_back({listener.get(), POLLIN, 0});
        for (const auto& peer : peers) {
            short events = 0;
            if (peer.phase == Phase::AwaitResponse || peer.phase == Phase::Authenticated)
                events |= POLLIN;
            if (!peer.tx.empty() || !peer.pending.empty()) events |= POLLOUT;
            pollfds.push_back({peer.socket.get(), events, 0});
        }
        const int ready = ::poll(pollfds.data(), static_cast<nfds_t>(pollfds.size()), 50);
        if (ready < 0) { if (errno == EINTR) continue; std::perror("poll"); return 1; }
        // Re-check deadlines BEFORE consuming readable frames, even under continuous RX load.
        enforce_deadlines(peers, Clock::now());
        if (ready <= 0) continue;
        for (std::size_t i = 0; i < peers.size(); ++i) {
            auto& peer = peers[i];
            if (peer.closed) continue;
            const short events = pollfds[i + 1].revents;
            if (events & (POLLERR | POLLNVAL)) { peer.closed = true; continue; }
            if (events & POLLOUT) flush_tx(peer);
            if (!peer.closed && (events & (POLLIN | POLLHUP)) &&
                (peer.phase == Phase::AwaitResponse || peer.phase == Phase::Authenticated)) {
                receive_peer(peer, credentials, peers, registry);
            }
        }
        if (pollfds[0].revents & POLLIN) {
            for (int n = 0; n < 16; ++n) {
                sockaddr_in client{};
                socklen_t clen = sizeof(client);
                const int fd = ::accept4(listener.get(), reinterpret_cast<sockaddr*>(&client),
                                         &clen, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (fd < 0) {
                    if (errno == EINTR) continue;
                    if (errno != EAGAIN && errno != EWOULDBLOCK) std::perror("accept4");
                    break;
                }
                if (peers.size() >= MAX_PEERS) { (void)::close(fd); continue; }
                // Không dùng fd làm identity: fd có thể tái sử dụng sau close().
                if (next_generation == 0) { (void)::close(fd); continue; }
                peers.emplace_back(fd);
                auto& peer = peers.back();
                peer.generation = next_generation++;
                if (!auth::generate_nonce(peer.nonce) ||
                    !queue_message(peer, protocol::AuthChallenge{peer.nonce})) {
                    peer.closed = true;
                }
            }
        }
    }
    return 0;
}
} // namespace

// Đọc tùy chọn và cấu hình xác thực, đăng ký tín hiệu rồi chạy listener auth-only.
int main(int argc, char** argv) {
    std::string ip = "127.0.0.1";
    std::uint16_t port = 9001;
    std::string credentials_path;
    for (int i = 1; i < argc; ++i) {
        const std::string option(argv[i]);
        if (i + 1 >= argc) {
            std::cerr << "Usage: vctl-auth-server --credentials FILE [--listen IPv4] [--port N]\n";
            return 2;
        }
        const std::string value(argv[++i]);
        if (option == "--credentials") credentials_path = value;
        else if (option == "--listen") ip = value;
        else if (option == "--port") {
            if (!parse_port(value, port)) { std::cerr << "invalid port\n"; return 2; }
        } else { std::cerr << "unknown option\n"; return 2; }
    }
    if (credentials_path.empty()) { std::cerr << "--credentials FILE is required\n"; return 2; }
    vctl::server::CredentialMap credentials;
    std::string error;
    if (!vctl::server::load_credentials(credentials_path, credentials, error)) {
        std::cerr << "credentials error: " << error << '\n'; return 2;
    }
    struct sigaction signal_action{};
    signal_action.sa_handler = on_signal;
    sigemptyset(&signal_action.sa_mask);
    (void)::sigaction(SIGTERM, &signal_action, nullptr);
    (void)::sigaction(SIGINT, &signal_action, nullptr);
    return run(ip, port, credentials);
}
