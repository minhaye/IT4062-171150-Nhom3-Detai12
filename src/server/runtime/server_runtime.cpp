#include "server/runtime/server_runtime.hpp"
#include "server/runtime/server_state.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <iostream>

namespace vctl::server_runtime {

volatile std::sig_atomic_t stop_requested = 0;
// Đặt cờ để vòng lặp chính kết thúc khi nhận tín hiệu dừng.
void on_signal(int) { stop_requested = 1; }

namespace {
// Cấu hình TCP keepalive 5/2/3 để phát hiện kết nối nhàn rỗi đã mất.
void configure_keepalive(int fd) {
    const int yes = 1, idle = 5, interval = 2, count = 3;
    (void)::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &yes, sizeof(yes));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
}
} // namespace

// Chạy router thử nghiệm trên một vòng poll với RX/TX và số lần accept có giới hạn.
// Quản lý xác thực, hạn và vòng đời cặp; không trực tiếp điều khiển phần cứng.
int run(const std::string& ip, std::uint16_t port, const server::CredentialMap& credentials) {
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
    std::cout << "M3-A3 ROUTING TEST SERVER: NO VEHICLE ACTUATION\n";
    std::cout << "LISTENING " << ip << ' ' << ntohs(address.sin_port) << std::endl;
    Server state(credentials);
    while (!stop_requested) {
        state.deadlines(Clock::now());
        state.cleanup();
        std::vector<pollfd> fds;
        fds.reserve(state.peers.size() + 1);
        fds.push_back({listener.get(), POLLIN, 0});
        for (const auto& peer : state.peers) {
            short events = 0;
            if (peer.phase == Phase::AwaitResponse || peer.phase == Phase::Authenticated)
                events |= POLLIN;
            if (state.has_tx_work(peer)) events |= POLLOUT;
            fds.push_back({peer.socket.get(), events, 0});
        }
        const int timeout_ms = state.poll_timeout_ms(Clock::now());
        const int ready = ::poll(fds.data(), static_cast<nfds_t>(fds.size()), timeout_ms);
        if (ready < 0) { if (errno == EINTR) continue; std::perror("poll"); return 1; }
        state.deadlines(Clock::now());
        if (ready <= 0) continue;
        for (std::size_t i = 0; i < state.peers.size(); ++i) {
            auto& peer = state.peers[i];
            if (peer.closed) continue;
            const short events = fds[i + 1].revents;
            if (events & (POLLERR | POLLNVAL)) { peer.closed = true; continue; }
            if (events & POLLOUT) state.flush(peer);
            if (!peer.closed && (events & (POLLIN | POLLHUP)) &&
                (peer.phase == Phase::AwaitResponse || peer.phase == Phase::Authenticated))
                state.receive(peer);
        }
        if (fds[0].revents & POLLIN) {
            for (int i = 0; i < 16; ++i) {
                sockaddr_in client{};
                socklen_t size = sizeof(client);
                const int fd = ::accept4(listener.get(), reinterpret_cast<sockaddr*>(&client),
                                         &size, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (fd < 0) {
                    if (errno == EINTR) continue;
                    if (errno != EAGAIN && errno != EWOULDBLOCK) std::perror("accept4");
                    break;
                }
                if (state.peers.size() >= MAX_PEERS || state.next_generation == 0) {
                    (void)::close(fd); continue;
                }
                configure_keepalive(fd);
                state.peers.emplace_back(fd);
                auto& peer = state.peers.back();
                peer.generation = state.next_generation++;
                if (!auth::generate_nonce(peer.nonce) ||
                    !state.required(peer, protocol::AuthChallenge{peer.nonce})) peer.closed = true;
            }
        }
    }
    return 0;
}

} // namespace vctl::server_runtime
