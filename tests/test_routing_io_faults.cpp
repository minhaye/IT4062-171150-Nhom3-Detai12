// F04: unchanged private production runtime, codec, parser and transport.
// GNU ld seams are confined to this executable; no public/production test API.
#include "server/runtime/server_state.hpp"
#include "server/runtime/server_runtime.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <utility>
#include <variant>

using namespace vctl::server_runtime;

#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" ssize_t __real_recv(int, void*, size_t, int);
extern "C" int __real_poll(pollfd*, nfds_t, int);
extern "C" int __real_accept4(int, sockaddr*, socklen_t*, int);

namespace {
using Bytes = std::vector<std::uint8_t>;
Clock::time_point fake_now{10s};
bool trace = false;
struct Script {
    // >0: real syscall capped to N bytes; <0: errno; 0: syscall returns zero.
    std::deque<int> actions;
    int fallback = -EAGAIN;
    unsigned calls = 0;
};
std::map<int, Script> sends, receives;
std::map<int, unsigned> turn_sends, turn_receives;
bool loop_running = false;
std::function<int(pollfd*, nfds_t)> poll_script;
std::deque<int> accepts;

void check(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}
Bytes encode(const protocol::Message& msg) {
    return std::get<Bytes>(protocol::encode_frame(msg));
}
Bytes joined(const std::vector<protocol::Message>& messages) {
    Bytes result;
    for (const auto& message : messages) {
        const auto bytes = encode(message);
        result.insert(result.end(), bytes.begin(), bytes.end());
    }
    return result;
}
std::string hex(const Bytes& bytes) {
    std::ostringstream out;
    for (auto byte : bytes)
        out << std::hex << std::setfill('0') << std::setw(2) << unsigned(byte);
    return out.str();
}
Bytes drain(int fd, bool* eof = nullptr) {
    Bytes result;
    std::array<std::uint8_t, 4096> buf{};
    if (eof) *eof = false;
    for (int budget = 0; budget < 128; ++budget) {
        const auto n = __real_recv(fd, buf.data(), buf.size(), MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return result;
        if (n == 0) { if (eof) *eof = true; return result; }
        check(n > 0, "unexpected drain failure");
        result.insert(result.end(), buf.begin(), buf.begin() + n);
    }
    throw std::runtime_error("fixture drain budget exceeded");
}
void write_bytes(int fd, const Bytes& bytes) {
    check(__real_send(fd, bytes.data(), bytes.size(), MSG_DONTWAIT | MSG_NOSIGNAL) ==
          static_cast<ssize_t>(bytes.size()), "fixture input must be fully written");
}
void expect_bytes(const Bytes& actual, const Bytes& expected) {
    check(actual == expected, "stream mismatch expected=" + hex(expected) + " actual=" + hex(actual));
    if (trace) std::cout << "TRACE stream=" << hex(actual) << '\n';
}
server::CredentialMap config(unsigned count = 2) {
    server::CredentialMap result;
    for (unsigned i = 1; i <= count; ++i) {
        const auto suffix = std::to_string(i);
        // Empty secrets in authenticated-state fixtures only. Loop fixture sets test keys.
        result.emplace("c" + suffix, server::Credential{server::EndpointRole::Controller, "p" + suffix, {}});
        result.emplace("v" + suffix, server::Credential{server::EndpointRole::Vehicle, "p" + suffix, {}});
    }
    return result;
}
struct Fixture {
    server::CredentialMap credentials = config();
    Server router{credentials};
    std::map<server::ConnectionGeneration, net::UniqueFd> endpoints;
    std::uint32_t healthy_seq = 0;
    Fixture() {
        fake_now = Clock::time_point{10s};
        sends.clear(); receives.clear();
        router.peers.reserve(8);
        add("c1", 1); add("v1", 2); add("c2", 3); add("v2", 4);
        router.flows.at("p1").active = router.flows.at("p2").active = true;
    }
    ~Fixture() { sends.clear(); receives.clear(); }
    Peer& add(const std::string& id, server::ConnectionGeneration generation, int reuse = -1) {
        int pair[2];
        check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair) == 0,
              "socketpair");
        if (reuse >= 0) {
            // Keep the fixture endpoint away from either retired Server fd.
            const int high0 = ::fcntl(pair[0], F_DUPFD_CLOEXEC, 128);
            const int high1 = ::fcntl(pair[1], F_DUPFD_CLOEXEC, 128);
            check(high0 >= 128 && high1 >= 128, "reserve fixture descriptors");
            ::close(pair[0]); ::close(pair[1]); pair[0] = high0; pair[1] = high1;
            // Target was verified closed; never overwrite a live unrelated descriptor.
            check(::fcntl(reuse, F_GETFD) == -1 && errno == EBADF, "reuse target must be closed");
            check(pair[1] != reuse && ::dup3(pair[0], reuse, O_CLOEXEC) == reuse, "dup3 fd reuse");
            ::close(pair[0]); pair[0] = reuse;
        }
        endpoints.emplace(generation, net::UniqueFd{pair[1]});
        router.peers.emplace_back(pair[0]);
        auto& peer = router.peers.back();
        peer.phase = Phase::Authenticated; peer.owner_id = id;
        peer.pair_id = credentials.at(id).pair_id; peer.generation = generation;
        check(router.registry.attach(id, generation), "identity attach");
        return peer;
    }
    Peer& peer(server::ConnectionGeneration generation) {
        for (auto& p : router.peers) if (p.generation == generation) return p;
        throw std::runtime_error("fixture generation absent " + std::to_string(generation));
    }
    PairFlow& state() { return router.flows.at("p1"); }
    void rx(const protocol::Message& msg, server::ConnectionGeneration from = 1) {
        write_bytes(endpoints.at(from).get(), encode(msg));
        router.receive(peer(from));
    }
    void flush(server::ConnectionGeneration to = 2) {
        auto& p = peer(to);
        sends.erase(p.socket.get());
        for (int i = 0; i < 8 && !p.closed && router.has_tx_work(p); ++i) router.flush(p);
        check(!router.has_tx_work(p) || p.closed, "fixture TX drain budget");
    }
    void pause(std::size_t offset, server::ConnectionGeneration to = 2) {
        auto& p = peer(to);
        sends[p.socket.get()] = Script{{static_cast<int>(offset == 0 ? -EAGAIN : offset)}, -EAGAIN, 0};
        router.flush(p);
        check(!p.closed && !p.tx.empty() && p.tx.started() == (offset != 0), "partial selection");
    }
    void expect(std::vector<protocol::Message> messages, server::ConnectionGeneration to = 2,
                bool require_eof = false) {
        bool eof;
        const auto actual = drain(endpoints.at(to).get(), &eof);
        expect_bytes(actual, joined(messages));
        check(!require_eof || eof, "actual connection EOF required");
    }
    void healthy() {
        ++healthy_seq;
        const protocol::ControlState control{healthy_seq, 37, -19};
        rx(control, 3); flush(4); expect({control}, 4);
        rx(protocol::ControlReceived{healthy_seq}, 4);
        check(router.flows.at("p2").active && !peer(3).closed && !peer(4).closed,
              "unrelated pair must progress");
    }
    void failed_vehicle(std::vector<protocol::Message> before_eof = {}) {
        const int fd = peer(2).socket.get();
        router.cleanup();
        check(!router.find(2) && !router.registry.counterpart("c1"), "failed ownership released");
        check(::fcntl(fd, F_GETFD) == -1 && errno == EBADF, "failed fd closed");
        expect(std::move(before_eof), 2, true);
        flush(1); expect({protocol::PeerStatus{0, 3}}, 1);
        healthy();
    }
};

void io_interrupts_and_errors() {
    for (const int err : {EAGAIN, EWOULDBLOCK, EINTR}) {
        Fixture f;
        const protocol::ControlState control{1, 13, -17};
        f.rx(control);
        const int fd = f.peer(2).socket.get();
        sends[fd] = Script{{}, -err, 0};
        f.router.flush(f.peer(2));
        check(sends.at(fd).calls == (err == EINTR ? 4U : 1U), "bounded TX retries");
        check(!f.peer(2).closed && !f.peer(2).tx.started() &&
              !f.state().gate.has_outstanding_barrier(), "no progress must not reserve barrier");
        f.expect({}); f.healthy();
        sends[fd] = Script{{1, -EINTR, 2, -EAGAIN}, -EAGAIN, 0};
        f.router.flush(f.peer(2));
        check(sends.at(fd).calls == 4 && f.peer(2).tx.remaining() == encode(control).size() - 3,
              "mixed short sends/EINTR cursor");
        f.rx(protocol::Stop{2, 1}); f.flush(); f.expect({control, protocol::Stop{2, 1}});
        f.rx(protocol::ControlReceived{1}, 2);
    }
    for (const int err : {EPIPE, ECONNRESET, EIO, 0}) {
        Fixture f;
        f.rx(protocol::ControlState{1, 0, 0});
        sends[f.peer(2).socket.get()] = Script{{err == 0 ? 0 : -err}, -EAGAIN, 0};
        f.router.flush(f.peer(2));
        check(f.peer(2).closed, "fatal/zero send closes destination");
        f.failed_vehicle();
    }
    for (const int err : {EAGAIN, EWOULDBLOCK, EINTR, ECONNRESET, EIO}) {
        Fixture f;
        const int fd = f.peer(2).socket.get();
        receives[fd] = Script{{}, -err, 0};
        f.router.receive(f.peer(2));
        check(receives.at(fd).calls == (err == EINTR ? 4U : 1U), "bounded RX retries");
        receives.erase(fd);
        if (err == ECONNRESET || err == EIO) {
            check(f.peer(2).closed, "fatal recv closes source"); f.failed_vehicle();
        } else {
            check(!f.peer(2).closed, "temporary recv closes source");
            f.rx(protocol::Telemetry{1, 0, 9, -9}, 2);
            f.flush(1); f.expect({protocol::Telemetry{1, 0, 9, -9}}, 1); f.healthy();
        }
    }
}

void eof_malformed_and_sigpipe() {
    for (std::size_t offset = 0; offset < encode(protocol::Telemetry{}).size(); ++offset) {
        Fixture f;
        auto bytes = encode(protocol::Telemetry{1, 0, 1, -1}); bytes.resize(offset);
        if (!bytes.empty()) write_bytes(f.endpoints.at(2).get(), bytes);
        check(::shutdown(f.endpoints.at(2).get(), SHUT_WR) == 0, "EOF injection");
        f.router.receive(f.peer(2));
        check(f.peer(2).closed && f.peer(2).disconnect_reason == (offset == 0 ? 2 : 3),
              "clean versus truncated EOF classification");
        f.router.cleanup(); f.expect({}, 2, true);
        f.flush(1); f.expect({protocol::PeerStatus{0, static_cast<std::uint8_t>(offset == 0 ? 2 : 3)}}, 1);
        f.healthy();
    }
    for (const unsigned kind : {0U, 1U, 2U, 3U}) {
        Fixture f;
        auto bytes = encode(protocol::Telemetry{1, 0, 1, 0});
        if (kind == 0) bytes[0] = 'X';
        if (kind == 1 || kind == 2) bytes[4] = static_cast<std::uint8_t>(kind);
        if (kind == 3) { bytes[6] = 1; bytes[7] = 1; }
        write_bytes(f.endpoints.at(2).get(), bytes); f.router.receive(f.peer(2));
        check(f.peer(2).closed, "malformed framing must close");
        // Input remains unread after bad header: assert local fd/ownership cleanup,
        // not portable clean boundary EOF (a real TCP stream may reset here).
        f.router.cleanup(); check(!f.router.find(2), "malformed peer cleaned");
        f.flush(1); f.expect({protocol::PeerStatus{0, 3}}, 1); f.healthy();
    }
    Fixture f;
    struct sigaction previous{}, action{};
    action.sa_handler = SIG_DFL; sigemptyset(&action.sa_mask);
    check(::sigaction(SIGPIPE, &action, &previous) == 0, "set default SIGPIPE");
    f.endpoints.at(2).reset();
    f.rx(protocol::Stop{1, 1}); f.router.flush(f.peer(2));
    check(::sigaction(SIGPIPE, &previous, nullptr) == 0, "restore SIGPIPE");
    check(f.peer(2).closed, "real EPIPE must fail only destination, not kill process");
    f.router.cleanup(); f.flush(1); f.expect({protocol::PeerStatus{0, 3}}, 1); f.healthy();
}

void tx_stall_progress_clock() {
    for (const bool reset : {false, true}) {
        Fixture f;
        const auto start = fake_now;
        f.rx(protocol::ControlState{1, 10, -10}); f.pause(1);
        fake_now = start + 999ms;
        f.router.deadlines(fake_now); check(!f.peer(2).closed, "stall before 1000");
        if (reset) {
            f.pause(1); // Exactly one additional positive byte, then EAGAIN.
            check(f.peer(2).tx.remaining() == 14 && f.peer(2).tx_progress == fake_now,
                  "positive progress must reset timer");
            fake_now = start + 1000ms; f.router.deadlines(fake_now);
            check(!f.peer(2).closed, "not absolute frame-age limit");
            fake_now = start + 1998ms; f.router.deadlines(fake_now);
            check(!f.peer(2).closed, "reset deadline -1"); f.healthy();
        }
        fake_now = start + (reset ? 1999ms : 1000ms);
        f.router.flush(f.peer(2)); // EAGAIN cannot refresh progress.
        f.router.deadlines(fake_now); check(f.peer(2).closed, "stall exact deadline");
        const auto prefix = encode(protocol::ControlState{1, 10, -10});
        expect_bytes(drain(f.endpoints.at(2).get()), Bytes(prefix.begin(), prefix.begin() + (reset ? 2 : 1)));
        f.failed_vehicle();
        if (trace) std::cout << "TRACE stall reset=" << reset << " closed_at_ms="
                             << (reset ? 1999 : 1000) << '\n';
    }
}

// I-08B: real private scheduler + real socket bytes, scripted EAGAIN/fake time.
// These are not observations of a saturated kernel TCP send buffer.
void zero_byte_snapshot_stall(bool telemetry, bool replace) {
    Fixture f;
    const auto destination = telemetry ? 1U : 2U;
    const auto start = fake_now;
    auto offer = [&](std::uint32_t seq) {
        if (telemetry) f.rx(protocol::Telemetry{seq, 0, 10, -10}, 2);
        else f.rx(protocol::ControlState{seq, 10, -10});
    };
    offer(1); f.pause(0, destination);
    for (unsigned tick = 1; tick <= 9; ++tick) {
        fake_now = start + std::chrono::milliseconds(100 * tick);
        f.router.deadlines(fake_now);
        check(!f.peer(destination).closed, "snapshot stall before deadline");
        if (replace) offer(tick + 1);
        f.router.flush(f.peer(destination));
        check(!f.peer(destination).tx.started(), "replacement cannot send a first byte on EAGAIN");
        if (!telemetry) check(!f.state().gate.has_outstanding_barrier(), "selection is not receipt reservation");
        f.expect({}, destination); f.healthy();
    }
    fake_now = start + 999ms;
    f.router.deadlines(fake_now);
    check(!f.peer(destination).closed, "zero-byte snapshot alive at 999ms");
    f.router.flush(f.peer(destination));
    f.expect({}, destination); f.healthy();
    fake_now = start + 1000ms;
    f.router.deadlines(fake_now);
    check(f.peer(destination).closed, "zero-byte snapshot must retire at 1000ms despite replacement");
    if (telemetry) {
        f.router.cleanup(); f.expect({}, 1, true);
        check(!f.router.find(1) && !f.router.registry.counterpart("v1"), "stalled Controller ownership released");
        f.flush(); f.expect({protocol::PeerStatus{0, 3}}); f.healthy();
    } else f.failed_vehicle();
    std::cout << "I08B zero-byte role=" << (telemetry ? "Controller/telemetry" : "Vehicle/control")
              << " replacement=" << replace << " alive_ms=999 retired_ms=1000 target_bytes=0 healthy=verified\n";
}

void superseding_required_event_stall() {
    for (const bool telemetry : {false, true}) {
        Fixture f;
        const auto destination = telemetry ? 1U : 2U;
        const auto start = fake_now;
        if (telemetry) f.rx(protocol::Telemetry{1, 0, 10, -10}, 2);
        else f.rx(protocol::ControlState{1, 10, -10});
        f.pause(0, destination);
        fake_now = start + 999ms;
        f.router.deadlines(fake_now);
        if (telemetry) f.rx(protocol::VehicleStatus{0, 4}, 2);
        else f.rx(protocol::Stop{2, 1});
        f.router.flush(f.peer(destination));
        check(!f.peer(destination).closed && f.peer(destination).tx_kind == TxKind::Required &&
              !f.peer(destination).tx.started(), "required event supersedes only zero-byte snapshot");
        f.expect({}, destination); f.healthy();
        fake_now = start + 1000ms;
        f.router.deadlines(fake_now);
        check(f.peer(destination).closed, "required selection cannot reset continuous stall");
        f.router.cleanup(); f.expect({}, destination, true);
        f.flush(telemetry ? 2 : 1); f.expect({protocol::PeerStatus{0, 3}}, telemetry ? 2 : 1);
        f.healthy();
    }
}

void zero_byte_positive_reset() {
    for (const bool telemetry : {false, true}) {
        Fixture f;
        const auto destination = telemetry ? 1U : 2U;
        const auto start = fake_now;
        const protocol::Message first = telemetry ? protocol::Message{protocol::Telemetry{1, 0, 10, -10}}
                                                  : protocol::Message{protocol::ControlState{1, 10, -10}};
        f.rx(first, telemetry ? 2 : 1); f.pause(0, destination);
        fake_now = start + 999ms;
        f.router.deadlines(fake_now);
        check(!f.peer(destination).closed, "zero-byte reset precondition at 999ms");
        f.pause(1, destination); // One genuinely successful byte; remainder stays blocked.
        for (const int elapsed : {1000, 1500, 1998}) {
            fake_now = start + std::chrono::milliseconds(elapsed);
            if (telemetry) f.rx(protocol::Telemetry{static_cast<std::uint32_t>(elapsed), 0, 20, -20}, 2);
            else f.rx(protocol::ControlState{static_cast<std::uint32_t>(elapsed), 20, -20});
            f.router.flush(f.peer(destination));
            f.router.deadlines(fake_now);
            check(!f.peer(destination).closed, "positive byte at999 restarts deadline through1998");
            f.healthy();
        }
        fake_now = start + 1999ms; f.router.deadlines(fake_now);
        check(f.peer(destination).closed, "positive-byte reset expires exactly at1999");
        const auto bytes = encode(first);
        expect_bytes(drain(f.endpoints.at(destination).get()), Bytes{bytes[0]});
        f.router.cleanup(); f.expect({}, destination, true);
        f.flush(telemetry ? 2 : 1); f.expect({protocol::PeerStatus{0, 3}}, telemetry ? 2 : 1);
        f.healthy();
    }
}

void independent_tx_episodes() {
    for (const bool telemetry : {false, true}) {
        for (const unsigned events : {0U, 3U}) {
            Fixture f;
            const auto destination = telemetry ? 1U : 2U;
            for (unsigned i = 0; i < events; ++i)
                check(f.router.required(f.peer(destination), protocol::PeerStatus{1, 1}), "episode event queue");
            const protocol::Message first = telemetry ? protocol::Message{protocol::Telemetry{1, 0, 10, -10}}
                                                      : protocol::Message{protocol::ControlState{1, 10, -10}};
            f.rx(first, telemetry ? 2 : 1);
            // One frame or exactly four frames: exercise the flush budget boundary too.
            f.router.flush(f.peer(destination));
            check(!f.router.has_tx_work(f.peer(destination)), "prior TX episode completely drained");
            std::vector<protocol::Message> expected(events, protocol::PeerStatus{1, 1});
            expected.push_back(first); f.expect(expected, destination);
            if (!telemetry) f.rx(protocol::ControlReceived{1}, 2);
            fake_now += 5s; // No intervening flush/deadline call to clear a stale timer.
            const auto start = fake_now;
            if (telemetry) f.rx(protocol::Telemetry{2, 0, 20, -20}, 2);
            else f.rx(protocol::ControlState{2, 20, -20});
            f.router.deadlines(fake_now); check(!f.peer(destination).closed, "new episode is not old frame age");
            // Work already pending must count even before its first selection/send attempt.
            fake_now = start + 999ms; f.pause(0, destination);
            f.router.deadlines(fake_now); check(!f.peer(destination).closed, "new pending episode alive at999");
            f.expect({}, destination); f.healthy();
            fake_now = start + 1000ms; f.router.deadlines(fake_now);
            check(f.peer(destination).closed, "pending episode deadline is not delayed by frame selection");
            f.router.cleanup(); f.expect({}, destination, true);
            f.flush(telemetry ? 2 : 1); f.expect({protocol::PeerStatus{0, 3}}, telemetry ? 2 : 1);
            f.healthy();
        }
    }
}

void receipt_clock_and_failures() {
    for (const int delta : {499, 500, 501}) {
        Fixture f;
        const auto start = fake_now;
        const protocol::ControlState control{1, 10, -10};
        f.rx(control); f.pause(1);
        fake_now = start + 700ms; f.router.deadlines(fake_now);
        check(!f.peer(2).closed && f.state().gate.stage() == server::ControlGate::Stage::PartialTx &&
              !f.state().gate.receipt_expired(fake_now), "no receipt timer at first byte");
        f.rx(protocol::Stop{2, 1}); f.flush(); f.expect({control, protocol::Stop{2, 1}});
        check(!f.state().gate.receipt_expired(fake_now + 499ms) &&
              f.state().gate.receipt_expired(fake_now + 500ms), "full-send receipt timer origin");
        fake_now += std::chrono::milliseconds(delta);
        f.rx(protocol::ControlReceived{1}, 2); // Check dispatch-time rejection even before deadlines().
        if (delta == 499) {
            check(!f.state().gate.has_outstanding_barrier(), "timely receipt clears");
            f.rx(protocol::ControlState{3, 0, 0}); f.flush(); f.expect({protocol::ControlState{3, 0, 0}});
            f.rx(protocol::ControlReceived{3}, 2); f.healthy();
        } else {
            check(f.peer(2).phase == Phase::Closing, "late readable receipt must fail");
            f.flush(); f.failed_vehicle({protocol::ErrorMessage{5, 6}});
        }
    }
    for (const int mode : {0, 1, 2, 3, 4}) {
        Fixture f;
        if (mode != 0) {
            f.rx(protocol::ControlState{1, 0, 0});
            if (mode == 1) f.pause(1); else { f.flush(); f.expect({protocol::ControlState{1, 0, 0}}); }
        }
        if (mode == 3) f.rx(protocol::ControlReceived{1}, 2); // Duplicate next.
        if (mode == 4) {
            fake_now += 499ms; f.router.deadlines(fake_now);
            check(!f.peer(2).closed, "missing receipt before deadline");
            fake_now += 1ms; f.router.deadlines(fake_now); f.failed_vehicle(); continue;
        }
        if (mode == 1) {
            const auto bytes = encode(protocol::ControlState{1, 0, 0});
            expect_bytes(drain(f.endpoints.at(2).get()), Bytes{bytes[0]});
        }
        f.rx(protocol::ControlReceived{mode == 2 ? 9U : 1U}, 2);
        check(f.peer(2).phase == Phase::Closing, "stray/early/wrong/duplicate receipt fails");
        f.flush();
        // Already-started frame still must finish before optional ERROR/close.
        if (mode == 1) {
            auto bytes = encode(protocol::ControlState{1, 0, 0}); bytes.erase(bytes.begin());
            const auto error = encode(protocol::ErrorMessage{5, 6}); bytes.insert(bytes.end(), error.begin(), error.end());
            expect_bytes(drain(f.endpoints.at(2).get()), bytes); f.failed_vehicle();
        } else f.failed_vehicle({protocol::ErrorMessage{5, 6}});
    }
}

void flood_and_queue_bounds() {
    for (const std::size_t offset : {0U, 1U, 8U, 15U}) {
        Fixture f;
        f.rx(protocol::ControlState{1, 10, -10}); f.pause(offset);
        for (std::uint32_t seq = 2; seq <= 1000; ++seq) {
            f.rx(protocol::ControlState{seq, 20, -20});
            check(f.peer(2).required.empty(), "control flood cannot grow required queue");
            if (offset != 0) check(f.state().gate.latest_pending()->control.control_seq == seq,
                                   "one newest pending control");
        }
        f.healthy(); f.flush();
        if (offset == 0) f.expect({protocol::ControlState{1000, 20, -20}});
        else {
            f.expect({protocol::ControlState{1, 10, -10}});
            f.rx(protocol::ControlReceived{1}, 2); f.flush();
            f.expect({protocol::ControlState{1000, 20, -20}});
        }
        f.rx(protocol::ControlReceived{1000}, 2);
    }
    for (const std::size_t offset : {0U, 1U, 9U}) {
        for (const bool overflow : {false, true}) {
            Fixture f;
            const protocol::VehicleStatus current{0, 4};
            f.rx(current, 2); f.pause(offset, 1);
            std::vector<protocol::Message> expected{current};
            for (unsigned i = 0; i < 16; ++i) {
                const protocol::VehicleStatus status{static_cast<std::uint8_t>(i % 2), static_cast<std::uint8_t>(i % 7)};
                f.rx(status, 2); expected.emplace_back(status);
            }
            check(!f.peer(1).closed && f.peer(1).required.size() == 16, "current excluded from queue16");
            f.healthy();
            if (overflow) {
                f.rx(protocol::VehicleStatus{0, 0}, 2);
                check(f.peer(1).closed && f.peer(1).required.size() == 16, "17th must close without growth");
                const auto bytes = encode(current);
                expect_bytes(drain(f.endpoints.at(1).get()), Bytes(bytes.begin(), bytes.begin() + offset));
                f.router.cleanup(); f.expect({}, 1, true);
                check(!f.router.registry.counterpart("v1"), "overflow identity released");
                f.flush(); f.expect({protocol::PeerStatus{0, 3}}); f.healthy();
            } else {
                f.flush(1); f.expect(expected, 1);
            }
        }
    }
}

void retiring_partial_control() {
    const protocol::ControlState old{1, 12, -12};
    for (std::size_t offset = 0; offset < encode(old).size(); ++offset) {
        for (const int delta : {499, 500, 501}) {
            Fixture f;
            f.rx(old); f.pause(offset);
            f.rx(protocol::ControlState{8, 8, -8});
            ::shutdown(f.endpoints.at(1).get(), SHUT_WR);
            f.router.receive(f.peer(1)); f.router.cleanup();
            auto& replacement = f.add("c1", 5);
            check(f.router.required(replacement, protocol::AuthResult{0}) &&
                  f.router.required(replacement, protocol::PeerStatus{0, 0}), "replacement login events");
            f.router.activate(replacement);
            f.flush(5);
            if (offset == 0) {
                f.expect({protocol::AuthResult{0}, protocol::PeerStatus{0, 0}, protocol::PeerStatus{1, 1}}, 5);
                f.rx(protocol::ControlState{1, 21, -21}, 5); f.flush();
                f.expect({protocol::PeerStatus{0, 2}, protocol::PeerStatus{1, 1}, protocol::ControlState{1, 21, -21}});
                f.rx(protocol::ControlReceived{1}, 2); continue;
            }
            f.expect({protocol::AuthResult{0}, protocol::PeerStatus{0, 0}}, 5);
            check(!f.state().active && f.state().gate.has_retiring_barrier(), "partial blocks activation");
            f.rx(protocol::ControlState{1, 21, -21}, 5); f.flush(5);
            f.expect({protocol::ErrorMessage{3, 5}}, 5);
            fake_now += 700ms; f.router.deadlines(fake_now);
            check(!f.peer(2).closed, "retiring partial has no receipt timer yet");
            f.flush(); f.expect({old, protocol::PeerStatus{0, 2}});
            fake_now += std::chrono::milliseconds(delta);
            if (delta == 499) {
                f.rx(protocol::ControlReceived{1}, 2); f.flush(); f.expect({protocol::PeerStatus{1, 1}});
                f.flush(5); f.expect({protocol::PeerStatus{1, 1}}, 5);
                f.rx(protocol::ControlState{1, 21, -21}, 5); f.flush();
                f.expect({protocol::ControlState{1, 21, -21}}); f.rx(protocol::ControlReceived{1}, 2);
            } else {
                f.router.deadlines(fake_now); f.router.cleanup(); f.expect({}, 2, true);
                f.flush(5); f.expect({protocol::PeerStatus{0, 3}}, 5);
                check(!f.state().active && !f.router.find(2), "retired expiry cannot activate");
            }
            f.healthy();
        }
    }
}

void unstop_cancellation_deadline() {
    for (const int offset : {-1, 0, 1, 8, 11, 12}) {
        for (const int result : {-1, 0, 1, 2, 3, 4}) {
            Fixture f;
            f.rx(protocol::Unstop{1});
            if (offset == 12) f.flush(); else if (offset >= 0) f.pause(static_cast<std::size_t>(offset));
            f.rx(protocol::Stop{2, 1});
            f.rx(protocol::Unstop{3}); // A causally later request cannot overtake prior STOP.
            f.flush();
            if (offset <= 0) {
                f.expect({protocol::Stop{2, 1}, protocol::Unstop{3}});
                f.rx(protocol::UnstopResult{3, 2}, 2); f.flush(1);
                f.expect({protocol::UnstopResult{3, 2}}, 1); continue;
            }
            f.expect({protocol::Unstop{1}, protocol::Stop{2, 1}});
            f.flush(1); f.expect({protocol::ErrorMessage{2, 11}}, 1);
            check(f.state().unstop && f.state().unstop->canceled, "cancellation tombstone required");
            if (result < 0) {
                fake_now += 999ms; f.router.deadlines(fake_now);
                check(!f.peer(2).closed, "canceled deadline before1000"); f.healthy();
                fake_now += 1ms; f.router.deadlines(fake_now); f.failed_vehicle();
            } else {
                f.rx(protocol::UnstopResult{1, static_cast<std::uint8_t>(result)}, 2);
                f.flush(1); f.expect({}, 1);
                check(!f.state().unstop, "late canceled result must be dropped and correlation freed"); f.healthy();
            }
        }
    }
}

void unstop_desync() {
    for (int mode = 0; mode < 6; ++mode) {
        Fixture f;
        if (mode != 0) {
            f.rx(protocol::Unstop{1});
            if (mode == 1) f.pause(1); else { f.flush(); f.expect({protocol::Unstop{1}}); }
        }
        if (mode == 3) { f.rx(protocol::UnstopResult{1, 2}, 2); f.flush(1); f.expect({protocol::UnstopResult{1, 2}}, 1); }
        if (mode == 4) f.state().unstop->vehicle = 777; // Unreachable stale-correlation defense fixture.
        if (mode == 5) f.state().unstop->controller = 777;
        f.rx(protocol::UnstopResult{mode == 2 ? 99U : 1U, 0}, 2);
        if (mode == 5) {
            f.flush(1); f.expect({}, 1); check(!f.state().unstop, "retired origin result dropped"); f.healthy(); continue;
        }
        check(f.peer(2).phase == Phase::Closing, "UNSTOP desync must fail Vehicle");
        f.flush();
        if (mode == 1) f.failed_vehicle({protocol::Unstop{1}, protocol::ErrorMessage{5, 12}});
        else f.failed_vehicle({protocol::ErrorMessage{5, 12}});
        f.flush(1); f.expect({}, 1); // No result delivered to origin on desync.
    }
}

unsigned fd_count() {
    DIR* directory = ::opendir("/proc/self/fd"); check(directory != nullptr, "proc fd inventory");
    unsigned count = 0;
    while (const auto* entry = ::readdir(directory)) if (entry->d_name[0] != '.') ++count;
    ::closedir(directory); return count;
}
void actual_fd_reuse_and_churn() {
    const unsigned baseline = fd_count();
    for (int cycle = 0; cycle < 100; ++cycle) {
        Fixture f;
        const int old_cfd = f.peer(1).socket.get(), old_vfd = f.peer(2).socket.get();
        f.rx(protocol::Unstop{1}); f.pause(1); // Outstanding old request, then origin loss.
        ::shutdown(f.endpoints.at(1).get(), SHUT_WR); f.router.receive(f.peer(1)); f.router.cleanup();
        check(!f.router.find(1) && !f.router.find(2) && !f.state().unstop, "old transaction cleanup cascades");
        f.expect({}, 1, true);
        // Retired stream has only its irrevocable first byte, not a forwarded result.
        const auto u = encode(protocol::Unstop{1});
        expect_bytes(drain(f.endpoints.at(2).get()), Bytes{u[0]});
        sends.erase(old_vfd);
        auto& c = f.add("c1", 5, old_cfd);
        check(c.socket.get() == old_cfd, "actual Controller numeric reuse");
        auto& v = f.add("v1", 6, old_vfd);
        check(v.socket.get() == old_vfd, "actual Vehicle numeric reuse");
        check(!f.router.registry.detach("c1", 1) && !f.router.registry.detach("v1", 2), "stale generation cannot release new owner");
        f.router.activate(v); f.flush(5); f.expect({protocol::PeerStatus{1, 1}}, 5);
        f.flush(6); f.expect({protocol::PeerStatus{1, 1}}, 6);
        fake_now += 10s; f.router.deadlines(fake_now); f.router.cleanup();
        check(f.router.find(5) && f.router.find(6), "old timers cannot close replacements");
        f.rx(protocol::ControlState{1, 25, -25}, 5); f.flush(6);
        f.expect({protocol::ControlState{1, 25, -25}}, 6); f.rx(protocol::ControlReceived{1}, 6);
        // A late old-session result on replacement socket is desync, never replayed.
        f.rx(protocol::UnstopResult{1, 0}, 6); f.flush(6);
        f.expect({protocol::ErrorMessage{5, 12}}, 6, false); f.router.cleanup(); f.expect({}, 6, true);
        f.flush(5); f.expect({protocol::PeerStatus{0, 3}}, 5); f.healthy();
        if (trace && cycle == 0) std::cout << "TRACE actual reused fds Controller=" << old_cfd << " Vehicle=" << old_vfd << '\n';
    }
    check(fd_count() == baseline, "100 churn cycles leak descriptors");
    std::cout << "F04 fd evidence: cycles=100 forced_reuses=200 baseline=" << baseline << " final=" << fd_count() << '\n';
}
void busy_production_poll_loop(bool slow_controller) {
    // run() owns interest construction, bounded dispatch, deadlines and cleanup.
    // Only accept/readiness/time/fault sources are scripted, not a second loop.
    const auto baseline = fd_count();
    auto credentials = config(16);
    for (auto& entry : credentials) entry.second.secret.assign(32, 0x5a); // disposable mock key, never printed
    struct Mock {
        std::string id;
        int server_fd;
        net::UniqueFd socket;
        protocol::FrameParser parser;
        unsigned auth_step = 0;
        bool online = false;
        bool eof = false;
        unsigned controls = 0, telemetry = 0, offline = 0;
        Bytes partial;
    };
    std::vector<Mock> mocks;
    mocks.reserve(65);
    for (unsigned pair = 1; pair <= 16; ++pair) {
        for (const char role : {'c', 'v'}) {
            int sockets[2];
            check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets) == 0,
                  "loop socketpair");
            accepts.push_back(sockets[0]); // transferred to production UniqueFd by wrapped accept4
            mocks.push_back(Mock{std::string(1, role) + std::to_string(pair), sockets[0],
                                 net::UniqueFd{sockets[1]}, {}, 0, false, false, 0, 0, 0, {}});
        }
    }
    // 32 additional unauthenticated sockets fill the existing 64-peer cap;
    // attempt65 must be rejected without disturbing the authenticated pairs.
    for (unsigned i = 32; i < 65; ++i) {
        int sockets[2];
        check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets) == 0,
              "loop capacity socketpair");
        accepts.push_back(sockets[0]);
        mocks.push_back(Mock{"unauth", sockets[0], net::UniqueFd{sockets[1]}, {}, 0, false, false, 0, 0, 0, {}});
    }
    sends.clear(); receives.clear(); turn_sends.clear(); turn_receives.clear();
    fake_now = Clock::time_point{10s}; stop_requested = 0; loop_running = true;
    bool armed = false, idle_interest_seen = false;
    Clock::time_point origin{};
    unsigned ticks = 0, noise_seq = 0, ready_turns = 0, max_rx_calls = 0, max_tx_calls = 0;
    nfds_t maximum_peers = 0;
    const std::size_t stalled_index = slow_controller ? 0 : 1;
    const int stalled_fd = mocks[stalled_index].server_fd, receipt_fd = mocks[3].server_fd;
    auto send_mock = [&](std::size_t index, const protocol::Message& message) {
        write_bytes(mocks.at(index).socket.get(), encode(message));
    };
    poll_script = [&](pollfd* fds, nfds_t count) {
        check(++ticks < 1700, "loop must finish in bounded poll turns");
        maximum_peers = std::max(maximum_peers, count - 1);
        for (const auto& item : turn_receives) {
            check(item.second <= 4, "production RX budget exceeded"); max_rx_calls = std::max(max_rx_calls, item.second);
        }
        for (const auto& item : turn_sends) {
            check(item.second <= 4, "production TX budget exceeded"); max_tx_calls = std::max(max_tx_calls, item.second);
        }
        turn_sends.clear(); turn_receives.clear();
        for (std::size_t index = 0; index < mocks.size(); ++index) {
            auto& mock = mocks[index];
            bool eof;
            const auto bytes = drain(mock.socket.get(), &eof);
            mock.eof = mock.eof || eof;
            if (armed && index == stalled_index) {
                mock.partial.insert(mock.partial.end(), bytes.begin(), bytes.end());
                continue; // Intentionally stalled one-byte control, not a complete frame.
            }
            const auto parsed = mock.parser.feed(bytes.data(), bytes.size(), [&](protocol::RawFrame&& raw) {
                const auto message = std::get<protocol::Message>(protocol::decode_payload(raw.message_type, raw.payload));
                if (const auto* challenge = std::get_if<protocol::AuthChallenge>(&message)) {
                    check(mock.auth_step == 0, "one challenge per accepted socket");
                    if (index >= 32) { mock.auth_step = 1; return; } // Deliberately never respond.
                    protocol::AuthResponse response;
                    check(auth::encode_client_id(mock.id, response.client_id_field), "mock canonical ID");
                    response.authenticator = *auth::compute_authenticator(credentials.at(mock.id).secret,
                                                                          challenge->nonce, response.client_id_field);
                    send_mock(index, response); mock.auth_step = 1;
                } else if (const auto* result = std::get_if<protocol::AuthResult>(&message)) {
                    if (index >= 32) {
                        check(mock.auth_step == 1 && result->result_code == 4, "busy-loop auth timeout");
                        mock.auth_step = 4; return;
                    }
                    check(mock.auth_step == 1 && result->result_code == 0, "loop authentication succeeds");
                    mock.auth_step = 2;
                } else if (const auto* status = std::get_if<protocol::PeerStatus>(&message)) {
                    if (mock.auth_step == 2) {
                        check(status->peer_state == 0 && status->reason == 0, "auth OK before initial OFFLINE");
                        mock.auth_step = 3;
                    } else if (status->peer_state == 1) {
                        check(mock.auth_step == 3 && status->reason == 1, "ONLINE before application data");
                        mock.online = true;
                    } else {
                        check(armed && (index == (slow_controller ? 1U : 0U) || index == 2) &&
                              status->reason == 3, "only faulted pair goes OFFLINE");
                        ++mock.offline;
                    }
                } else if (const auto* control = std::get_if<protocol::ControlState>(&message)) {
                    check(armed && mock.online && mock.id[0] == 'v', "only active Vehicle gets control");
                    check(control->control_seq == ++mock.controls && control->throttle == static_cast<int>(index / 2) &&
                          control->steering == -static_cast<int>(index / 2), "exact per-pair control bytes/sequence");
                    if (index != 3) {
                        send_mock(index, protocol::ControlReceived{control->control_seq});
                        send_mock(index - 1, protocol::ControlState{control->control_seq + 1,
                            static_cast<std::int16_t>(index / 2), static_cast<std::int16_t>(-static_cast<int>(index / 2))});
                    }
                } else if (const auto* telemetry = std::get_if<protocol::Telemetry>(&message)) {
                    check(index == 4 && telemetry->applied_throttle == 33 && telemetry->applied_steering == -33,
                          "busy telemetry must stay in configured pair");
                    ++mock.telemetry;
                } else check(false, "unexpected loop output type");
            });
            check(parsed.status == protocol::ParseStatus::Ok, "mock output frame integrity");
        }
        if (!armed && std::all_of(mocks.begin(), mocks.begin() + 32, [](const Mock& mock) { return mock.online; })) {
            for (nfds_t i = 1; i <= 32; ++i) check(!(fds[i].events & POLLOUT), "idle sockets omit POLLOUT");
            idle_interest_seen = true; armed = true; origin = fake_now;
            sends[stalled_fd] = Script{{1}, -EAGAIN, 0};
            if (slow_controller) send_mock(1, protocol::Telemetry{1, 0, 18, -18});
            for (std::size_t i = slow_controller ? 2 : 0; i < 32; i += 2)
                send_mock(i, protocol::ControlState{1, static_cast<std::int16_t>(i / 2),
                                                   static_cast<std::int16_t>(-static_cast<int>(i / 2))});
        }
        if (armed) {
            // 4100 valid bytes per turn: four full 1024-byte RX attempts remain
            // available continuously. Telemetry coalescing avoids an event flood.
            std::vector<protocol::Message> noise;
            for (int i = 0; i < 205; ++i) noise.emplace_back(protocol::Telemetry{++noise_seq, 0, 33, -33});
            write_bytes(mocks[5].socket.get(), joined(noise));
            const auto elapsed = fake_now - origin;
            if (elapsed >= 520ms) {
                check(::fcntl(receipt_fd, F_GETFD) == -1 && errno == EBADF && mocks[3].eof,
                      "receipt expiry cleaned during continuously readable load");
                check(mocks[2].offline == 1, "receipt failure lifecycle exactly once");
            }
            if (elapsed >= 1020ms) {
                check(::fcntl(stalled_fd, F_GETFD) == -1 && errno == EBADF && mocks[stalled_index].eof,
                      "TX expiry cleaned during continuously readable load");
                check(mocks[slow_controller ? 1 : 0].offline == 1, "TX failure lifecycle exactly once");
                if (elapsed == 1020ms)
                    expect_bytes(mocks[stalled_index].partial, Bytes{'V'});
            }
            if (elapsed >= 5050ms) {
                check(mocks[64].eof && mocks[64].auth_step == 0, "65th connection rejected without challenge");
                for (std::size_t i = 32; i < 64; ++i)
                    check(mocks[i].eof && mocks[i].auth_step == 4, "all32 auth deadlines serviced during busy RX");
            }
            if (elapsed >= 8000ms) {
                for (std::size_t i = 5; i < 32; i += 2)
                    check(mocks[i].controls >= 500 && !mocks[i].eof, "all14 healthy pairs sustain progress");
                check(mocks[4].telemetry >= 500 && idle_interest_seen, "telemetry and idle interest observable");
                stop_requested = 1;
            }
        }
        fake_now += armed ? 5ms : 1ms;
        const int ready = __real_poll(fds, count, 0); // actual readiness; no sleeps or saturation
        check(ready >= 0, "controlled poll");
        if (armed) { check(ready > 0, "load stays ready, no idle-time deadline shortcut"); ++ready_turns; }
        if (!accepts.empty()) { fds[0].revents |= POLLIN; return ready + 1; }
        return ready;
    };
    try {
        check(run("127.0.0.1", 0, credentials) == 0, "production loop exit");
    } catch (...) {
        poll_script = {}; loop_running = false; stop_requested = 0;
        for (int fd : accepts) ::close(fd);
        accepts.clear(); sends.clear(); receives.clear(); throw;
    }
    poll_script = {}; loop_running = false; stop_requested = 0; sends.clear(); receives.clear();
    check(accepts.empty() && armed && ready_turns >= 1600 && max_rx_calls == 4 && max_tx_calls <= 4 && maximum_peers == 64,
          "65 accept attempts, capacity64, actual loop bounded readiness evidence");
    unsigned minimum_controls = std::numeric_limits<unsigned>::max();
    for (std::size_t i = 5; i < 32; i += 2) minimum_controls = std::min(minimum_controls, mocks[i].controls);
    mocks.clear();
    check(fd_count() == baseline, "actual loop fd inventory returns to baseline");
    std::cout << "F04 loop evidence: slow=" << (slow_controller ? "Controller" : "Vehicle")
              << " pairs=16 busy_ready_turns=" << ready_turns
              << " healthy_pairs=14 min_controls=" << minimum_controls << " max_rx_calls=" << max_rx_calls
              << " max_tx_calls=" << max_tx_calls << " max_peers=" << maximum_peers
              << " auth_timeouts=32 capacity_rejections=1 fd_baseline=" << baseline << " fd_final=" << fd_count() << '\n';
}

void challenge_full_send_clock() {
    Fixture f;
    auto& peer = f.peer(2);
    // Transition a socket into pre-auth fixture state; no auth identity remains.
    check(f.router.registry.detach("v1", 2), "release preauth fixture identity");
    peer.owner_id.clear(); peer.pair_id.clear(); peer.phase = Phase::SendingChallenge;
    protocol::AuthChallenge challenge{};
    for (std::size_t i = 0; i < challenge.nonce.size(); ++i) challenge.nonce[i] = static_cast<std::uint8_t>(i);
    check(f.router.required(peer, challenge), "challenge queue");
    f.pause(1);
    fake_now += 700ms; f.router.deadlines(fake_now);
    check(peer.phase == Phase::SendingChallenge && !peer.closed, "partial challenge cannot start auth timeout");
    f.flush(); f.expect({challenge});
    check(peer.phase == Phase::AwaitResponse && peer.deadline == fake_now + 5000ms, "auth timer after full challenge");
    fake_now += 4999ms; f.router.deadlines(fake_now);
    check(peer.phase == Phase::AwaitResponse && !peer.closed, "auth deadline -1");
    fake_now += 1ms; f.router.deadlines(fake_now);
    check(peer.phase == Phase::Closing, "auth deadline exact");
    f.flush(); f.router.cleanup(); f.expect({protocol::AuthResult{4}}, 2, true); f.healthy();
}
} // namespace

// Wrap the executable's unresolved libstdc++ steady_clock::now reference, not
// libc wall time or a duplicated timeout implementation. ABI is GNU/Linux only.
extern "C" Clock::time_point __wrap__ZNSt6chrono3_V212steady_clock3nowEv() noexcept { return fake_now; }

namespace {
ssize_t scripted_io(bool sending, int fd, void* data, size_t length, int flags) {
    auto& scripts = sending ? sends : receives;
    if (loop_running) ++(sending ? turn_sends : turn_receives)[fd];
    const auto found = scripts.find(fd);
    if (found == scripts.end())
        return sending ? __real_send(fd, data, length, flags) : __real_recv(fd, data, length, flags);
    auto& script = found->second; ++script.calls;
    const int action = script.actions.empty() ? script.fallback : script.actions.front();
    if (!script.actions.empty()) script.actions.pop_front();
    if (trace) std::cout << "TRACE " << (sending ? "send" : "recv") << " fd=" << fd
                         << " request=" << length << " action=" << action << '\n';
    if (action < 0) { errno = -action; return -1; }
    if (action == 0) return 0;
    check(!sending || (flags & MSG_NOSIGNAL), "production send must suppress SIGPIPE");
    return sending ? __real_send(fd, data, std::min(length, static_cast<size_t>(action)), flags)
                   : __real_recv(fd, data, std::min(length, static_cast<size_t>(action)), flags);
}
} // namespace
extern "C" ssize_t __wrap_send(int fd, const void* data, size_t length, int flags) {
    return scripted_io(true, fd, const_cast<void*>(data), length, flags);
}
extern "C" ssize_t __wrap_recv(int fd, void* data, size_t length, int flags) {
    return scripted_io(false, fd, data, length, flags);
}
extern "C" int __wrap_poll(pollfd* fds, nfds_t count, int timeout) {
    if (!poll_script) return __real_poll(fds, count, timeout);
    return poll_script(fds, count);
}
extern "C" int __wrap_accept4(int fd, sockaddr* address, socklen_t* size, int flags) {
    if (!loop_running) return __real_accept4(fd, address, size, flags);
    if (accepts.empty()) { errno = EAGAIN; return -1; }
    const int result = accepts.front(); accepts.pop_front(); return result;
}

int main() {
    trace = std::getenv("F04_TRACE") != nullptr;
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"bounded EINTR, EAGAIN/EWOULDBLOCK, short/fatal/zero I/O", io_interrupts_and_errors},
        {"EOF all telemetry offsets, malformed isolation, real EPIPE/default SIGPIPE", eof_malformed_and_sigpipe},
        {"1000ms stall, 999ms positive reset, no absolute age limit", tx_stall_progress_clock},
        {"I08B Vehicle zero-byte CONTROL, no replacement", [] { zero_byte_snapshot_stall(false, false); }},
        {"I08B Vehicle zero-byte CONTROL, replacement every100ms", [] { zero_byte_snapshot_stall(false, true); }},
        {"I08B Controller zero-byte TELEMETRY, no replacement", [] { zero_byte_snapshot_stall(true, false); }},
        {"I08B Controller zero-byte TELEMETRY, replacement every100ms", [] { zero_byte_snapshot_stall(true, true); }},
        {"I08B required event/STOP selection retains stall deadline", superseding_required_event_stall},
        {"I08B zero-byte to positive byte at999 resets to1999, both roles", zero_byte_positive_reset},
        {"I08B drained TX, idle gap, new pending episode before selection", independent_tx_episodes},
        {"500ms from full TX, 499/500/501 receipt, early/stray/duplicate/mismatch/missing", receipt_clock_and_failures},
        {"1000 controls bounded, current+16 FIFO, 17th overflow isolation", flood_and_queue_bounds},
        {"retirement offsets0..15, replacement WAITING, full-send receipt499/500/501", retiring_partial_control},
        {"queued/zero/partial/full UNSTOP cancellation, all enums, canceled deadline", unstop_cancellation_deadline},
        {"UNSTOP early/wrong/duplicate/unsolicited/generation/retired-origin results", unstop_desync},
        {"actual fd reuse, retired result isolation, 100-cycle fd inventory", actual_fd_reuse_and_churn},
        {"challenge partial/full-send auth clock4999/5000", challenge_full_send_clock},
        {"actual poll loop:16 pairs, slow Vehicle, sustained readiness/deadlines/budgets/idle interest",
         [] { busy_production_poll_loop(false); }},
        {"actual poll loop:16 pairs, slow Controller, sustained readiness/deadlines/budgets/idle interest",
         [] { busy_production_poll_loop(true); }},
    };
    int failures = 0;
    for (const auto& test : tests) {
        try { test.second(); std::cout << "PASS F04: " << test.first << '\n'; }
        catch (const std::exception& error) { ++failures; std::cerr << "FAIL F04: " << test.first << ": " << error.what() << '\n'; }
    }
    return failures ? 1 : 0;
}
