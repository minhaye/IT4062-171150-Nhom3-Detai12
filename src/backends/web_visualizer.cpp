#include "web_visualizer.hpp"
#include "web_assets.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace vctl::backends {

namespace {
void set_nonblocking(int fd) noexcept {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}
} // namespace

WebVisualizer::WebVisualizer(std::uint16_t port) noexcept : port_(port) {}

WebVisualizer::~WebVisualizer() {
    stop();
}

bool WebVisualizer::start() {
    if (running_.load()) return true;

    server_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd_ < 0) return false;

    int opt = 1;
    ::setsockopt(server_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port_);

    if (::bind(server_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(server_fd_);
        server_fd_ = -1;
        return false;
    }

    if (::listen(server_fd_, 16) < 0) {
        ::close(server_fd_);
        server_fd_ = -1;
        return false;
    }

    running_.store(true);
    thread_ = std::make_unique<std::thread>(&WebVisualizer::server_worker, this);
    return true;
}

void WebVisualizer::stop() noexcept {
    if (!running_.exchange(false)) return;

    if (server_fd_ >= 0) {
        ::shutdown(server_fd_, SHUT_RDWR);
        ::close(server_fd_);
        server_fd_ = -1;
    }

    if (thread_ && thread_->joinable()) {
        thread_->join();
    }
}

void WebVisualizer::update_state(const VehicleStateSnapshot& snapshot, std::uint8_t safety_status) noexcept {
    const uint64_t next_seq = seq_.load(std::memory_order_relaxed) + 1;
    const size_t idx = next_seq % 2;

    buffers_[idx].snap = snapshot;
    buffers_[idx].safety_status = safety_status;
    buffers_[idx].update_time_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());

    seq_.store(next_seq, std::memory_order_release);
}

void WebVisualizer::send_http_response(int client_fd, const std::string& content_type, const std::string& body) {
    std::ostringstream oss;
    oss << "HTTP/1.1 200 OK\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    const std::string resp = oss.str();
    ::send(client_fd, resp.data(), resp.size(), 0);
}

void WebVisualizer::stream_sse(int client_fd) {
    int nodelay = 1;
    ::setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    const std::string headers =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: keep-alive\r\n"
        "Access-Control-Allow-Origin: *\r\n\r\n";

    if (::send(client_fd, headers.data(), headers.size(), MSG_NOSIGNAL) < 0) {
        return;
    }

    uint64_t last_seen_seq = 0;
    char buffer[256];

    while (running_.load()) {
        const uint64_t current_seq = seq_.load(std::memory_order_acquire);
        if (current_seq != last_seen_seq) {
            last_seen_seq = current_seq;
            const auto& state = buffers_[current_seq % 2];

            int len = std::snprintf(buffer, sizeof(buffer),
                "data: {\"x\":%.3f,\"y\":%.3f,\"th\":%.3f,\"v\":%.3f,\"steer\":%.3f,\"th_pct\":%d,\"st_pct\":%d,\"status\":%u,\"fault\":%d}\n\n",
                state.snap.x, state.snap.y, state.snap.theta, state.snap.velocity,
                state.snap.steering_angle, state.snap.applied_throttle, state.snap.applied_steering,
                state.safety_status, state.snap.collision_fault ? 1 : 0);

            if (len > 0) {
                ssize_t sent = ::send(client_fd, buffer, static_cast<size_t>(len), MSG_NOSIGNAL);
                if (sent < 0) {
                    break; // Trình duyệt đóng tab / ngắt kết nối
                }
            }
        }
        // Phát dữ liệu theo chu kỳ 50ms (20Hz)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

void WebVisualizer::handle_client(int client_fd) {
    char req_buf[1024];
    ssize_t n = ::recv(client_fd, req_buf, sizeof(req_buf) - 1, 0);
    if (n <= 0) {
        ::close(client_fd);
        return;
    }
    req_buf[n] = '\0';

    if (std::strstr(req_buf, "GET /stream") != nullptr) {
        stream_sse(client_fd);
    } else {
        // Phục vụ trang HTML Canvas trực tiếp
        send_http_response(client_fd, "text/html; charset=utf-8", INDEX_HTML);
    }

    ::close(client_fd);
}

void WebVisualizer::server_worker() {
    while (running_.load()) {
        sockaddr_in client_addr{};
        socklen_t addr_len = sizeof(client_addr);
        int client_fd = ::accept(server_fd_, reinterpret_cast<sockaddr*>(&client_addr), &addr_len);
        if (client_fd < 0) {
            if (!running_.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        // Tạo thread nhẹ phục vụ client hoặc xử lý trực tiếp
        std::thread([this, client_fd]() {
            handle_client(client_fd);
        }).detach();
    }
}

} // namespace vctl::backends
