// F02 deterministic scheduler regression, not a Vehicle Agent/hardware test.
// Include the actual private runtime without adding a production test API.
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

#include <functional>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace {
int limited_fd = -1;
std::size_t send_allowance = 0;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<std::uint8_t> encode(const protocol::Message& message) {
    return std::get<std::vector<std::uint8_t>>(protocol::encode_frame(message));
}

server::CredentialMap config() {
    server::CredentialMap result;
    // No authentication in this state-injection fixture; no PSKs required.
    for (const auto* suffix : {"1", "2"}) {
        const std::string pair = std::string("pair_") + suffix;
        result.emplace(std::string("controller_") + suffix,
                       server::Credential{server::EndpointRole::Controller, pair, {}});
        result.emplace(std::string("vehicle_") + suffix,
                       server::Credential{server::EndpointRole::Vehicle, pair, {}});
    }
    return result;
}

struct Fixture {
    server::CredentialMap credentials = config();
    Server router{credentials};
    std::map<server::ConnectionGeneration, net::UniqueFd> readers;

    Fixture() {
        router.peers.reserve(8);
        add("controller_1", 1);
        add("vehicle_1", 2);
        add("controller_2", 3);
        add("vehicle_2", 4);
        router.flows.at("pair_1").active = true;
        router.flows.at("pair_2").active = true;
    }

    ~Fixture() { limited_fd = -1; }

    Peer& add(const std::string& id, server::ConnectionGeneration generation) {
        int sockets[2];
        check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
                           0, sockets) == 0, "socketpair failed");
        readers.emplace(generation, net::UniqueFd{sockets[1]});
        router.peers.emplace_back(sockets[0]);
        auto& peer = router.peers.back();
        peer.phase = Phase::Authenticated;
        peer.owner_id = id;
        peer.pair_id = credentials.at(id).pair_id;
        peer.generation = generation;
        check(router.registry.attach(id, generation), "registry attach failed");
        return peer;
    }

    Peer& peer(server::ConnectionGeneration generation) {
        auto* found = router.find(generation);
        check(found != nullptr, "missing fixture peer");
        return *found;
    }

    void telemetry(std::uint32_t seq, server::ConnectionGeneration vehicle = 2,
                   std::int16_t throttle = 10) {
        router.handle_vehicle(peer(vehicle), protocol::Telemetry{seq, 0, throttle, -10});
    }

    void pause_after(std::size_t bytes, server::ConnectionGeneration controller = 1) {
        auto& destination = peer(controller);
        limited_fd = destination.socket.get();
        send_allowance = bytes;
        router.flush(destination);
        check(!destination.closed, "scripted send closed Controller");
        check(!destination.tx.empty(), "expected selected telemetry");
        check(destination.tx.started() == (bytes != 0), "unexpected TX progress");
        check(destination.tx.remaining() == encode(protocol::Telemetry{}).size() - bytes,
              "unexpected partial byte count");
    }

    void retire(std::uint8_t reason = 2) {
        peer(2).disconnect_reason = reason;
        peer(2).closed = true;
        router.cleanup();
        check(!router.registry.counterpart("controller_1"), "Vehicle still owns pair");
        check(!router.flows.at("pair_1").active, "retired pair still active");
    }

    void replace() {
        auto& replacement = add("vehicle_1", 5);
        check(router.required(replacement, protocol::AuthResult{0}), "auth event enqueue");
        check(router.required(replacement, protocol::PeerStatus{0, 0}), "initial peer event");
        router.activate(replacement);
        check(router.flows.at("pair_1").active, "replacement not active");
    }

    void flush(server::ConnectionGeneration controller = 1) {
        limited_fd = -1;
        auto& destination = peer(controller);
        // Bounded draining of this small fixture, not a production send-all loop.
        for (int i = 0; i < 4 && router.has_tx_work(destination); ++i)
            router.flush(destination);
        check(!destination.closed && !router.has_tx_work(destination), "TX did not drain");
    }

    void expect(std::initializer_list<protocol::Message> messages,
                server::ConnectionGeneration controller = 1) {
        std::vector<std::uint8_t> expected;
        for (const auto& message : messages) {
            const auto bytes = encode(message);
            expected.insert(expected.end(), bytes.begin(), bytes.end());
        }
        std::vector<std::uint8_t> actual;
        std::array<std::uint8_t, 1024> buffer{};
        for (;;) {
            const auto io = net::recv_some(readers.at(controller).get(), buffer.data(), buffer.size());
            if (io.status == net::IoStatus::WouldBlock) break;
            check(io.status == net::IoStatus::Progress, "unexpected read status");
            actual.insert(actual.end(), buffer.begin(), buffer.begin() + io.bytes);
        }
        if (actual != expected) {
            std::ostringstream detail;
            detail << "outgoing byte stream differs\nexpected:";
            for (const auto byte : expected)
                detail << ' ' << std::hex << std::setfill('0') << std::setw(2) << unsigned(byte);
            detail << "\nactual:  ";
            for (const auto byte : actual)
                detail << ' ' << std::hex << std::setfill('0') << std::setw(2) << unsigned(byte);
            throw std::runtime_error(detail.str());
        }
    }
};

void zero_byte_retirement() {
    for (const auto reason : {2, 3}) {
        Fixture f;
        f.telemetry(1);
        f.pause_after(0);
        f.telemetry(2);
        f.retire(reason);
        f.flush();
        f.expect({protocol::PeerStatus{0, static_cast<std::uint8_t>(reason)}});
        check(!f.peer(1).tx_telemetry && !f.peer(1).latest_telemetry,
              "retired telemetry metadata retained");
    }
}

void pending_only_retirement() {
    Fixture f;
    f.telemetry(1);
    f.retire();
    f.flush();
    f.expect({protocol::PeerStatus{0, 2}});
}

void newest_zero_byte_snapshot() {
    Fixture f;
    f.telemetry(1);
    f.pause_after(0);
    f.telemetry(2);
    f.telemetry(3);
    f.flush();
    f.expect({protocol::Telemetry{3, 0, 10, -10}});
}

void required_events_before_unsent_snapshot() {
    for (const bool newer : {false, true}) {
        Fixture f;
        f.telemetry(1);
        f.pause_after(0);
        if (newer) f.telemetry(2);
        check(f.router.required(f.peer(1), protocol::VehicleStatus{0, 4}), "status enqueue");
        check(f.router.required(f.peer(1), protocol::UnstopResult{7, 2}), "result enqueue");
        f.flush();
        f.expect({protocol::VehicleStatus{0, 4}, protocol::UnstopResult{7, 2},
                  protocol::Telemetry{newer ? 2U : 1U, 0, 10, -10}});
    }
}

void partial_snapshot_replacement() {
    for (std::size_t offset = 1; offset < encode(protocol::Telemetry{}).size(); ++offset) {
        Fixture f;
        f.telemetry(1);
        f.pause_after(offset);
        f.telemetry(2);
        f.telemetry(3);
        check(f.router.required(f.peer(1), protocol::VehicleStatus{0, 4}), "status enqueue");
        f.flush();
        f.expect({protocol::Telemetry{1, 0, 10, -10}, protocol::VehicleStatus{0, 4},
                  protocol::Telemetry{3, 0, 10, -10}});
    }
}

void retirement_and_replacement(bool new_snapshot_before_resume) {
    // Every frame boundary, including header/payload splits and offset zero.
    for (std::size_t offset = 0; offset < encode(protocol::Telemetry{}).size(); ++offset) {
        Fixture f;
        f.telemetry(1);
        f.pause_after(offset);
        f.telemetry(2);
        f.retire();
        f.replace(); // Replace before Controller TX resumes.
        if (new_snapshot_before_resume) f.telemetry(1, 5, 20);
        f.flush();
        if (offset == 0 && new_snapshot_before_resume)
            f.expect({protocol::PeerStatus{0, 2}, protocol::PeerStatus{1, 1},
                      protocol::Telemetry{1, 0, 20, -10}});
        else if (offset == 0)
            f.expect({protocol::PeerStatus{0, 2}, protocol::PeerStatus{1, 1}});
        else if (new_snapshot_before_resume)
            f.expect({protocol::Telemetry{1, 0, 10, -10}, protocol::PeerStatus{0, 2},
                      protocol::PeerStatus{1, 1}, protocol::Telemetry{1, 0, 20, -10}});
        else
            f.expect({protocol::Telemetry{1, 0, 10, -10}, protocol::PeerStatus{0, 2},
                      protocol::PeerStatus{1, 1}});
        // New Vehicle starts seq 1; distinguish it from old seq 1 by payload.
        f.telemetry(new_snapshot_before_resume ? 2 : 1, 5, 20);
        f.flush();
        f.expect({protocol::Telemetry{new_snapshot_before_resume ? 2U : 1U, 0, 20, -10}});
    }
}

void pair_isolation() {
    Fixture f;
    f.telemetry(1, 4, 40);
    f.pause_after(0, 3);
    f.telemetry(1);
    f.pause_after(0);
    f.retire();
    f.flush();
    f.expect({protocol::PeerStatus{0, 2}});
    check(f.router.flows.at("pair_2").active, "unrelated pair deactivated");
    f.flush(3);
    f.expect({protocol::Telemetry{1, 0, 40, -10}}, 3);
}
} // namespace

// GNU ld test-only send wrapper: force exact progress followed by EAGAIN.
// Positive progress still uses a real socket; production transport is unchanged.
extern "C" ssize_t __real_send(int fd, const void* data, size_t length, int flags);
extern "C" ssize_t __wrap_send(int fd, const void* data, size_t length, int flags) {
    if (fd != limited_fd) return __real_send(fd, data, length, flags);
    if (send_allowance == 0) { errno = EAGAIN; return -1; }
    const auto sent = __real_send(fd, data, std::min(length, send_allowance), flags);
    if (sent > 0) send_allowance -= static_cast<std::size_t>(sent);
    return sent;
}

int main() {
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"zero-byte retirement (EOF/failure)", zero_byte_retirement},
        {"pending-only retirement", pending_only_retirement},
        {"newest zero-byte snapshot", newest_zero_byte_snapshot},
        {"required events before unsent telemetry", required_events_before_unsent_snapshot},
        {"partial snapshot preserved at offsets 1..19", partial_snapshot_replacement},
        {"retirement/replacement at offsets 0..19 (no fresh snapshot)",
         [] { retirement_and_replacement(false); }},
        {"retirement/replacement at offsets 0..19 (fresh snapshot queued)",
         [] { retirement_and_replacement(true); }},
        {"pair isolation", pair_isolation},
    };
    int failures = 0;
    for (const auto& test : tests) {
        try {
            test.second();
            std::cout << "PASS F02: " << test.first << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL F02: " << test.first << ": " << error.what() << '\n';
        }
    }
    return failures == 0 ? 0 : 1;
}
