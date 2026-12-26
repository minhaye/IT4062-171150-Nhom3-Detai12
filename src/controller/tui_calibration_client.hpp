#pragma once

// tui_calibration_client.hpp — nonblocking loopback TCP client for the Windows Bridge
// calibration manager (127.0.0.1:<cal_port>). Integrated into main.cpp's poll() loop.

#include "tui_input.hpp"

#include <arpa/inet.h>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace vctl::controller::tui {

class CalibrationClient {
public:
    using Clock = std::chrono::steady_clock;

    CalibrationClient() = default;
    CalibrationClient(const CalibrationClient&) = delete;
    CalibrationClient& operator=(const CalibrationClient&) = delete;
    ~CalibrationClient() { close_socket(); }

    void configure(std::uint16_t port, std::string token) {
        port_ = port;
        token_ = std::move(token);
        enabled_ = (port_ != 0);
        if (enabled_) {
            next_connect_ = Clock::time_point{};
        }
    }

    bool enabled() const noexcept { return enabled_; }
    bool connected() const noexcept { return fd_ >= 0 && !connecting_; }

    void append_pollfd(std::vector<struct pollfd>& pfds) {
        poll_index_ = -1;
        if (!enabled_ || fd_ < 0) return;
        poll_index_ = static_cast<int>(pfds.size());
        short events = POLLIN;
        if (connecting_ || !tx_buf_.empty()) events |= POLLOUT;
        pfds.push_back(pollfd{fd_, events, 0});
    }

    void service(const std::vector<struct pollfd>& pfds, Clock::time_point now, CalibrationUiState& state) {
        if (!enabled_) return;
        if (fd_ < 0) {
            state.manager_connected = false;
            if (now >= next_connect_) begin_connect(now, state);
            return;
        }
        if (poll_index_ < 0 || static_cast<std::size_t>(poll_index_) >= pfds.size()) return;
        const short revents = pfds[static_cast<std::size_t>(poll_index_)].revents;

        if (connecting_ && (revents & (POLLOUT | POLLERR | POLLHUP))) {
            int err = 0;
            socklen_t len = sizeof(err);
            if (::getsockopt(fd_, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err != 0) {
                disconnect(now, state);
                return;
            }
            connecting_ = false;
            state.manager_connected = true;
            if (!token_.empty()) {
                enqueue_line("{\"type\":\"auth\",\"token\":\"" + json_escape(token_) + "\"}");
            }
            send_get(state);
        }

        if (!connecting_ && (revents & POLLIN)) {
            char buf[2048];
            const ssize_t n = ::recv(fd_, buf, sizeof(buf), 0);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                disconnect(now, state);
                return;
            }
            if (n > 0) {
                if (rx_buf_.size() + static_cast<std::size_t>(n) > 16384) {
                    disconnect(now, state);
                    return;
                }
                rx_buf_.append(buf, static_cast<std::size_t>(n));
                std::size_t nl;
                while ((nl = rx_buf_.find('\n')) != std::string::npos) {
                    std::string line = rx_buf_.substr(0, nl);
                    rx_buf_.erase(0, nl + 1);
                    handle_line(line, state);
                }
            }
        }

        if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
            disconnect(now, state);
            return;
        }

        if (!connecting_ && !tx_buf_.empty() && (revents & POLLOUT)) {
            const ssize_t sent = ::send(fd_, tx_buf_.data(), tx_buf_.size(), MSG_NOSIGNAL);
            if (sent > 0) {
                tx_buf_.erase(0, static_cast<std::size_t>(sent));
            } else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                disconnect(now, state);
                return;
            }
        }
    }

    void send_get(CalibrationUiState& state) {
        if (!enabled_ || fd_ < 0 || connecting_) return;
        const auto req_id = state.allocate_req_id();
        enqueue_line("{\"type\":\"get\",\"req_id\":" + std::to_string(req_id) + "}");
    }

    void send_set(CalibrationUiState& state) {
        if (!enabled_ || fd_ < 0 || connecting_) return;
        const auto req_id = state.allocate_req_id();
        enqueue_line(
            "{\"type\":\"set\",\"req_id\":" + std::to_string(req_id) +
            ",\"gains\":[" + std::to_string(state.desired_gains[0]) + "," +
            std::to_string(state.desired_gains[1]) + "," +
            std::to_string(state.desired_gains[2]) + "," +
            std::to_string(state.desired_gains[3]) + "]}");
    }

    void send_sync(bool force = false) {
        if (!enabled_ || fd_ < 0 || connecting_) return;
        enqueue_line(std::string("{\"type\":\"sync\",\"force\":") + (force ? "true" : "false") + "}");
    }

private:
    void close_socket() noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        connecting_ = false;
        tx_buf_.clear();
        rx_buf_.clear();
    }

    void disconnect(Clock::time_point now, CalibrationUiState& state) noexcept {
        close_socket();
        state.manager_connected = false;
        state.ble_state = "DISCONNECTED";
        next_connect_ = now + std::chrono::milliseconds(500);
    }

    void begin_connect(Clock::time_point now, CalibrationUiState& state) {
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) {
            next_connect_ = now + std::chrono::milliseconds(500);
            return;
        }
        const int flags = ::fcntl(s, F_GETFL, 0);
        if (flags < 0 || ::fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0) {
            ::close(s);
            next_connect_ = now + std::chrono::milliseconds(500);
            return;
        }
        const int one = 1;
        (void)::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port_);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const int res = ::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        if (res == 0) {
            fd_ = s;
            connecting_ = false;
            state.manager_connected = true;
            if (!token_.empty()) {
                enqueue_line("{\"type\":\"auth\",\"token\":\"" + json_escape(token_) + "\"}");
            }
            send_get(state);
        } else if (errno == EINPROGRESS) {
            fd_ = s;
            connecting_ = true;
        } else {
            ::close(s);
            next_connect_ = now + std::chrono::milliseconds(500);
        }
    }

    void enqueue_line(const std::string& line) {
        if (tx_buf_.size() + line.size() + 1 > 8192) return;
        tx_buf_ += line;
        tx_buf_ += '\n';
    }

    static std::string json_escape(const std::string& s) {
        std::string out;
        out.reserve(s.size());
        for (char c : s) {
            if (c == '"' || c == '\\') out.push_back('\\');
            out.push_back(c);
        }
        return out;
    }

    static std::optional<std::string> extract_str(const std::string& json, const std::string& key) {
        const std::string pat = "\"" + key + "\":\"";
        const auto pos = json.find(pat);
        if (pos == std::string::npos) return std::nullopt;
        auto i = pos + pat.size();
        std::string val;
        while (i < json.size() && json[i] != '"') {
            if (json[i] == '\\' && i + 1 < json.size()) ++i;
            val.push_back(json[i++]);
        }
        return val;
    }

    static std::optional<std::uint64_t> extract_u64(const std::string& json, const std::string& key) {
        const std::string pat = "\"" + key + "\":";
        const auto pos = json.find(pat);
        if (pos == std::string::npos) return std::nullopt;
        const char* start = json.c_str() + pos + pat.size();
        char* end = nullptr;
        const unsigned long long v = std::strtoull(start, &end, 10);
        if (end == start) return std::nullopt;
        return static_cast<std::uint64_t>(v);
    }

    static std::optional<bool> extract_bool(const std::string& json, const std::string& key) {
        const std::string pat = "\"" + key + "\":";
        const auto pos = json.find(pat);
        if (pos == std::string::npos) return std::nullopt;
        const auto rest = json.substr(pos + pat.size(), 5);
        if (rest.rfind("true", 0) == 0) return true;
        if (rest.rfind("false", 0) == 0) return false;
        return std::nullopt;
    }

    static std::optional<std::array<int, 4>> extract_gains(const std::string& json, const std::string& key) {
        const std::string pat = "\"" + key + "\":[";
        const auto pos = json.find(pat);
        if (pos == std::string::npos) return std::nullopt;
        const auto end = json.find(']', pos + pat.size());
        if (end == std::string::npos) return std::nullopt;
        std::array<int, 4> out{};
        const char* p = json.c_str() + pos + pat.size();
        for (std::size_t idx = 0; idx < 4; ++idx) {
            char* next = nullptr;
            const long v = std::strtol(p, &next, 10);
            if (next == p) return std::nullopt;
            out[idx] = static_cast<int>(v);
            p = next;
            if (idx < 3) {
                if (*p != ',') return std::nullopt;
                ++p;
            }
        }
        return out;
    }

    void handle_line(const std::string& line, CalibrationUiState& state) {
        if (extract_str(line, "type") != std::optional<std::string>("state")) return;
        const auto gains = extract_gains(line, "gains");
        if (!gains) return;
        const auto desired = extract_gains(line, "desired_gains").value_or(*gains);
        const auto req_id = extract_u64(line, "req_id").value_or(0);
        const auto rev = static_cast<std::uint32_t>(extract_u64(line, "revision").value_or(1));
        const auto confirmed = extract_bool(line, "device_confirmed").value_or(false);
        const auto ble = extract_str(line, "ble").value_or("DISCONNECTED");
        const auto apply_st = extract_str(line, "apply_state").value_or("IDLE");
        const auto apply_err = extract_str(line, "apply_error").value_or("");
        const auto save_st = extract_str(line, "save_state").value_or("IDLE");
        const auto save_err = extract_str(line, "save_error").value_or("");
        const auto gh_sync = extract_str(line, "github_sync").value_or("DISABLED");
        const auto vm_s = extract_str(line, "vm_sync").value_or("DISABLED");
        const auto sync_err = extract_str(line, "sync_error").value_or("");
        state.on_remote_state(req_id, *gains, desired, rev, confirmed,
                              ble, apply_st, apply_err, save_st, save_err,
                              gh_sync, vm_s, sync_err);
    }

    std::uint16_t port_ = 0;
    std::string token_;
    bool enabled_ = false;
    int fd_ = -1;
    bool connecting_ = false;
    int poll_index_ = -1;
    std::string tx_buf_;
    std::string rx_buf_;
    Clock::time_point next_connect_{};
};

} // namespace vctl::controller::tui
