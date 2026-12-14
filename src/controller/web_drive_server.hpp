#pragma once

// web_drive_server.hpp — Lớp socket KHÔNG CHẶN cho Web Drive, chạy trong vòng poll() sẵn có
// của vctl-controller (cùng luồng, không thread nền). Mọi I/O đều non-blocking; client chậm
// hoặc treo bị cắt sau CLIENT_LIFETIME, nên không bao giờ làm trễ vòng an toàn.
// Chỉ bind 127.0.0.1. Logic request/response nằm ở web_drive.hpp.

#include "web_drive.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace vctl::controller::web {

class DriveServer {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t MAX_CLIENTS = 8;
    static constexpr auto CLIENT_LIFETIME = std::chrono::milliseconds(2000);
    static constexpr int ACCEPTS_PER_SERVICE = 4;

    DriveServer() = default;
    DriveServer(const DriveServer&) = delete;
    DriveServer& operator=(const DriveServer&) = delete;
    ~DriveServer() { close_all(); }

    bool enabled() const noexcept { return listen_fd_ >= 0; }
    std::uint16_t port() const noexcept { return port_; }
    std::size_t client_count() const noexcept { return clients_.size(); }

    // port = 0: hệ điều hành chọn cổng (dùng cho test), xem port() sau khi start.
    bool start(std::uint16_t port) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return false;
        int opt = 1;
        (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        if (!set_nonblocking(fd) ||
            ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
            ::listen(fd, 16) < 0) {
            ::close(fd);
            return false;
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) port_ = ntohs(addr.sin_port);
        else port_ = port;
        listen_fd_ = fd;
        return true;
    }

    // Thêm pollfd của server vào cuối `fds`. Phải gọi service() với cùng vector sau poll().
    void append_pollfds(std::vector<pollfd>& fds) {
        first_index_ = fds.size();
        pollfd listener{};
        listener.fd = (listen_fd_ >= 0 && clients_.size() < MAX_CLIENTS) ? listen_fd_ : -1;
        listener.events = POLLIN;
        fds.push_back(listener);
        for (const auto& c : clients_) {
            pollfd p{};
            p.fd = c.fd;
            p.events = c.responding ? POLLOUT : POLLIN;
            fds.push_back(p);
        }
        snapshot_clients_ = clients_.size();
    }

    // Xử lý kết quả poll(): đọc request, gọi api.handle(), ghi response, nhận client mới.
    void service(const std::vector<pollfd>& fds, Clock::time_point now, const Api& api) {
        if (listen_fd_ < 0 || first_index_ + 1 + snapshot_clients_ > fds.size()) return;

        for (std::size_t i = 0; i < snapshot_clients_ && i < clients_.size(); ++i) {
            Client& c = clients_[i];
            const short revents = fds[first_index_ + 1 + i].revents;
            if (now >= c.deadline) { c.dead = true; continue; }
            if (revents & (POLLERR | POLLNVAL)) { c.dead = true; continue; }
            if (!c.responding && (revents & (POLLIN | POLLHUP))) read_request(c, api);
            if (c.responding && !c.dead) write_response(c);
        }
        // Dọn các client đã xong/lỗi/hết hạn (kể cả client không có sự kiện nhưng quá hạn).
        for (std::size_t i = clients_.size(); i-- > 0;) {
            if (!clients_[i].dead && now >= clients_[i].deadline) clients_[i].dead = true;
            if (clients_[i].dead) {
                ::close(clients_[i].fd);
                clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
        accept_new(fds[first_index_].revents, now);
    }

    void close_all() noexcept {
        for (auto& c : clients_) ::close(c.fd);
        clients_.clear();
        if (listen_fd_ >= 0) { ::close(listen_fd_); listen_fd_ = -1; }
    }

private:
    struct Client {
        int fd = -1;
        HttpRequestParser parser;
        std::string out;
        std::size_t out_offset = 0;
        bool responding = false;
        bool dead = false;
        Clock::time_point deadline;
    };

    static bool set_nonblocking(int fd) noexcept {
        const int flags = ::fcntl(fd, F_GETFL, 0);
        return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
    }

    void accept_new(short listener_revents, Clock::time_point now) {
        if (!(listener_revents & POLLIN)) return;
        for (int n = 0; n < ACCEPTS_PER_SERVICE; ++n) {
            const int fd = ::accept(listen_fd_, nullptr, nullptr);
            if (fd < 0) return;                               // EAGAIN hoặc lỗi tạm thời
            if (clients_.size() >= MAX_CLIENTS || !set_nonblocking(fd)) { ::close(fd); continue; }
            Client c;
            c.fd = fd;
            c.deadline = now + CLIENT_LIFETIME;
            clients_.push_back(std::move(c));
        }
    }

    void read_request(Client& c, const Api& api) {
        char buf[1024];
        for (int rounds = 0; rounds < 4 && !c.responding; ++rounds) {
            const ssize_t n = ::recv(c.fd, buf, sizeof(buf), 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                if (errno == EINTR) continue;
                c.dead = true;
                return;
            }
            if (n == 0) { c.dead = true; return; }            // peer đóng trước khi đủ request
            const auto state = c.parser.feed(buf, static_cast<std::size_t>(n));
            if (state == HttpRequestParser::State::Complete) {
                c.out = serialize(api.handle(c.parser.request()));
                c.responding = true;
            } else if (state == HttpRequestParser::State::Error) {
                const int status = c.parser.error_status() > 0 ? c.parser.error_status() : 400;
                c.out = serialize(error_response(status, "bad_request"));
                c.responding = true;
            }
        }
    }

    void write_response(Client& c) {
        for (int attempt = 0; attempt < 4 && c.out_offset < c.out.size(); ++attempt) {
            const ssize_t n = ::send(c.fd, c.out.data() + c.out_offset, c.out.size() - c.out_offset,
                                     MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;   // thử lại khi POLLOUT
                if (errno == EINTR) continue;
                c.dead = true;
                return;
            }
            if (n == 0) { c.dead = true; return; }
            c.out_offset += static_cast<std::size_t>(n);
        }
        c.dead = c.out_offset == c.out.size();                  // Connection: close — xong thì đóng
    }

    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::vector<Client> clients_;
    std::size_t first_index_ = 0;
    std::size_t snapshot_clients_ = 0;
};

} // namespace vctl::controller::web
