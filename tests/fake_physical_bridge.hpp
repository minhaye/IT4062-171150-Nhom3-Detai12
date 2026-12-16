#pragma once
// Scripted stand-in for bridge/vctl_ble_bridge.py over REAL loopback TCP: same 10/13 byte frames and
// firmware-like armed state, with injectable delay/faults. Test-only; NOT the real bridge, no BLE.
#include "backends/physical_backend.hpp"

#include <arpa/inet.h>
#include <array>
#include <cstdlib>
#include <deque>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace fakebridge {
using vctl::backend::Clock;
using namespace std::chrono_literals;
inline std::uint32_t le32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
}
inline std::int16_t le16(const std::uint8_t* p) { return static_cast<std::int16_t>(p[0] | p[1] << 8); }

class FakeBridge {
public:
    struct Req { std::uint8_t op; std::uint32_t id; std::int16_t left, right; Clock::time_point at; int session; };
    std::vector<Req> log;
    int sessions = 0;
    bool eof_seen = false;
    std::chrono::milliseconds delay{0};
    bool silent_drive = false, silent_all = false, wrong_id = false, duplicate = false, bad_magic = false;
    bool reply_not_ok = false, inconsistent_ok = false, flip_armed = false, split = false;
    int close_after = -1;                   // close the connection after this many requests of a session
    std::uint16_t port = 0;

    FakeBridge() {
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
        socklen_t n = sizeof a; ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &n);
        port = ntohs(a.sin_port);
        ::close(s);                          // only reserve the number; open() listens later
    }
    ~FakeBridge() { close_conn(); if (listener_ >= 0) ::close(listener_); }
    void open() {
        listener_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        const int one = 1; ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(listener_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) std::abort();
        if (::listen(listener_, 4) != 0) std::abort();
    }
    void close_conn() { if (conn_ >= 0) { ::close(conn_); conn_ = -1; } wire_.clear(); due_.clear(); in_ = 0; }
    bool connected() const { return conn_ >= 0; }
    void send_status(std::uint8_t err, bool armed_flag, bool ready) { queue(status_frame(err, armed_flag, ready), Clock::now()); }

    void service(Clock::time_point now) {
        if (listener_ >= 0 && conn_ < 0) {
            const int c = ::accept4(listener_, nullptr, nullptr, SOCK_NONBLOCK);
            if (c >= 0) {
                conn_ = c; ++sessions; armed_ = false; count_ = 0; in_ = 0;
                queue(status_frame(0, false, true), now);
            }
        }
        if (conn_ >= 0) {
            while (true) {
                const auto r = ::recv(conn_, in_buf_.data() + in_, in_buf_.size() - in_, MSG_DONTWAIT);
                if (r == 0) { eof_seen = true; close_conn(); break; }
                if (r < 0) break;
                in_ += static_cast<std::size_t>(r);
                if (in_ == in_buf_.size()) { in_ = 0; request(in_buf_, now); if (conn_ < 0) break; }
            }
        }
        while (conn_ >= 0 && !due_.empty() && due_.front().first <= now) {
            for (auto b : due_.front().second) wire_.push_back(b);
            due_.pop_front();
        }
        while (conn_ >= 0 && !wire_.empty()) {
            const std::size_t chunk = split ? 1 : wire_.size();
            std::array<std::uint8_t, 64> tmp{};
            const std::size_t n = std::min<std::size_t>(chunk, tmp.size());
            for (std::size_t i = 0; i < n; ++i) tmp[i] = wire_[i];
            const auto w = ::send(conn_, tmp.data(), n, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (w <= 0) break;
            wire_.erase(wire_.begin(), wire_.begin() + w);
            if (split) break;                // one byte per service call
        }
    }

private:
    using Frame = std::array<std::uint8_t, 13>;
    Frame reply_frame(std::uint8_t op, std::uint32_t id, bool ok, std::uint8_t err) const {
        Frame f{}; f[0] = bad_magic ? 0xB7 : 0xB6; f[1] = op;
        for (int i = 0; i < 4; ++i) f[2 + i] = static_cast<std::uint8_t>(id >> (8 * i));
        f[6] = ok; f[7] = inconsistent_ok ? 4 : err; f[8] = flip_armed ? !armed_ : armed_; f[9] = 1; f[10] = 0;
        return f;
    }
    Frame status_frame(std::uint8_t err, bool armed_flag, bool ready) const {
        Frame f{}; f[0] = 0xB6; f[1] = 0x10; f[6] = (err == 0); f[7] = err; f[8] = armed_flag; f[9] = ready; f[10] = 0;
        return f;
    }
    void queue(const Frame& f, Clock::time_point now) {
        due_.push_back({now + delay, std::vector<std::uint8_t>(f.begin(), f.end())});
    }
    void request(const std::array<std::uint8_t, 10>& b, Clock::time_point now) {
        Req r{b[1], le32(&b[2]), le16(&b[6]), le16(&b[8]), now, sessions};
        log.push_back(r);
        ++count_;
        if (close_after >= 0 && count_ >= close_after) { close_conn(); return; }
        bool ok = true; std::uint8_t err = 0;
        if (r.op == 1) armed_ = true;
        else if (r.op == 3) armed_ = false;
        else if (r.op == 2 && !armed_) { ok = false; err = 3; }
        if (reply_not_ok) { ok = false; err = 4; }
        if (silent_all || (silent_drive && r.op == 2)) return;
        const std::uint32_t id = wrong_id ? r.id + 1 : r.id;
        queue(reply_frame(r.op, id, ok, err), now);
        if (duplicate) queue(reply_frame(r.op, id, ok, err), now);
    }
    int listener_ = -1, conn_ = -1, count_ = 0;
    bool armed_ = false;
    std::array<std::uint8_t, 10> in_buf_{};
    std::size_t in_ = 0;
    std::deque<std::uint8_t> wire_;
    std::deque<std::pair<Clock::time_point, std::vector<std::uint8_t>>> due_;
};

} // namespace fakebridge
