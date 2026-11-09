#include "vctl/frame_parser.hpp"
#include "vctl/protocol.hpp"
#include "vctl/transport.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace {
volatile std::sig_atomic_t stop_requested = 0;

// Ghi nhận yêu cầu dừng để vòng lặp chính thoát ngoài trình xử lý tín hiệu.
void on_signal(int) { stop_requested = 1; }

// Bật TCP keepalive với mốc nhàn rỗi 5 giây, chu kỳ 2 giây và 3 lần thử.
void enable_keepalive(int fd) {
    const int enable = 1;
    const int idle = 5;
    const int interval = 2;
    const int count = 3;
    (void)::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &enable, sizeof(enable));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
}

struct Peer {
    vctl::net::UniqueFd socket;
    vctl::protocol::FrameParser parser;
    bool closing = false;
    // Nhận quyền sở hữu socket cho một kết nối có bộ phân tích riêng.
    explicit Peer(int fd) : socket(fd) {}
};

// Đọc toàn bộ chuỗi thành cổng 0–65535; chỉ ghi đầu ra khi hợp lệ.
bool parse_port(const std::string& text, std::uint16_t& port) {
    try {
        std::size_t end = 0;
        const unsigned long value = std::stoul(text, &end);
        if (end != text.size() || value > 65535 || text.empty()) return false;
        port = static_cast<std::uint16_t>(value);
        return true;
    } catch (...) {
        return false;
    }
}

// M1 chỉ quan sát framing/codec. Không phản hồi, không xác thực và không route.
void receive_peer(Peer& peer) {
    std::array<std::uint8_t, 1024> bytes{};
    for (int attempt = 0; attempt < 4; ++attempt) {
        const auto io = vctl::net::recv_some(peer.socket.get(), bytes.data(), bytes.size());
        if (io.status == vctl::net::IoStatus::WouldBlock) return;
        if (io.status == vctl::net::IoStatus::Interrupted) continue;
        if (io.status == vctl::net::IoStatus::Closed) {
            const auto final = peer.parser.finish_on_eof();
            std::cout << (final == vctl::protocol::ParseStatus::Ok ? "EOF" : "TRUNCATED_EOF")
                      << " fd=" << peer.socket.get() << std::endl;
            peer.closing = true;
            return;
        }
        if (io.status == vctl::net::IoStatus::Error) {
            std::cout << "RX_ERROR fd=" << peer.socket.get() << " errno="
                      << io.system_error << std::endl;
            peer.closing = true;
            return;
        }

        const auto parse = peer.parser.feed(bytes.data(), io.bytes,
            [&](vctl::protocol::RawFrame&& raw) {
                const auto decoded = vctl::protocol::decode_payload(raw.message_type, raw.payload);
                if (std::holds_alternative<vctl::protocol::Message>(decoded)) {
                    std::cout << "FRAME fd=" << peer.socket.get()
                              << " type=" << static_cast<unsigned>(raw.message_type)
                              << " length=" << raw.payload.size() << std::endl;
                } else {
                    std::cout << "APPLICATION_FORMAT_ERROR fd=" << peer.socket.get()
                              << " type=" << static_cast<unsigned>(raw.message_type)
                              << std::endl;
                }
            });
        if (parse.status != vctl::protocol::ParseStatus::Ok) {
            std::cout << "FRAMING_ERROR fd=" << peer.socket.get()
                      << " status=" << static_cast<int>(parse.status) << std::endl;
            peer.closing = true;
            return;
        }
    }
}

// Chạy listener M1 không chặn để quan sát khung, cô lập lỗi từng kết nối.
// Trả mã thoát khi dừng hoặc lỗi khởi tạo/I/O; không xác thực hay điều khiển xe.
int run(const std::string& listen_ip, std::uint16_t port) {
    vctl::net::UniqueFd listener(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!listener) { std::perror("socket"); return 1; }
    const int reuse = 1;
    (void)::setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, listen_ip.c_str(), &bind_addr.sin_addr) != 1) {
        std::cerr << "Invalid IPv4 listen address\n";
        return 2;
    }
    if (::bind(listener.get(), reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) < 0 ||
        ::listen(listener.get(), 64) < 0) {
        std::perror("bind/listen");
        return 1;
    }
    socklen_t size = sizeof(bind_addr);
    if (::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&bind_addr), &size) < 0) {
        std::perror("getsockname"); return 1;
    }
    std::cout << "M1 TEST-ONLY listener: UNAUTHENTICATED, NO ROUTING, NO ACTUATION\n";
    std::cout << "LISTENING " << listen_ip << " " << ntohs(bind_addr.sin_port) << std::endl;

    std::vector<Peer> peers;
    constexpr std::size_t MAX_PEERS = 64; // Test harness capacity, không phải giới hạn sản phẩm.
    while (!stop_requested) {
        std::vector<pollfd> fds;
        fds.reserve(1 + peers.size());
        fds.push_back({listener.get(), POLLIN, 0});
        for (auto& peer : peers) fds.push_back({peer.socket.get(), POLLIN, 0});

        // Poll chờ I/O; 100 ms chỉ để kiểm tra tín hiệu shutdown của harness.
        const int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            std::perror("poll"); return 1;
        }
        if (ready == 0) continue;

        // Chưa thêm Peer mới trước khi xử lý fds snapshot của vòng hiện tại.
        for (std::size_t i = 0; i < peers.size(); ++i) {
            if (fds[i + 1].revents & (POLLIN | POLLHUP)) receive_peer(peers[i]);
            if (fds[i + 1].revents & (POLLERR | POLLNVAL)) peers[i].closing = true;
        }
        peers.erase(std::remove_if(peers.begin(), peers.end(),
            [](const Peer& p) { return p.closing; }), peers.end());

        if (fds[0].revents & POLLIN) {
            // Có giới hạn accept mỗi vòng để một peer không chiếm hết event loop.
            for (int attempt = 0; attempt < 16; ++attempt) {
                sockaddr_in address{};
                socklen_t length = sizeof(address);
                int fd = ::accept4(listener.get(), reinterpret_cast<sockaddr*>(&address),
                                   &length, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (fd < 0) {
                    if (errno == EINTR) continue;
                    if (errno != EAGAIN && errno != EWOULDBLOCK) std::perror("accept4");
                    break;
                }
                if (peers.size() >= MAX_PEERS) { ::close(fd); continue; }
                enable_keepalive(fd);
                peers.emplace_back(fd);
                std::cout << "ACCEPT fd=" << fd << std::endl;
            }
        }
    }
    std::cout << "M1 listener stopped\n";
    return 0;
}
} // namespace

// Đọc địa chỉ/cổng, đăng ký tín hiệu dừng và khởi chạy listener thử nghiệm M1.
int main(int argc, char** argv) {
    std::string ip = "127.0.0.1";
    std::uint16_t port = 9000;
    for (int i = 1; i < argc; ++i) {
        const std::string flag = argv[i];
        if (i + 1 >= argc) {
            std::cerr << "Usage: vctl-framing-server [--listen IPv4] [--port PORT]\n";
            return 2;
        }
        if (flag == "--listen") ip = argv[++i];
        else if (flag == "--port") {
            if (!parse_port(argv[++i], port)) { std::cerr << "Invalid port\n"; return 2; }
        } else { std::cerr << "Unexpected flag: " << flag << '\n'; return 2; }
    }
    struct sigaction action{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    (void)::sigaction(SIGTERM, &action, nullptr);
    (void)::sigaction(SIGINT, &action, nullptr);
    return run(ip, port);
}
