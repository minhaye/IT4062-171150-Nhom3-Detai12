// F03: actual private Server RX/validation/scheduler, not a parallel sequence model.
// Authenticated identities are injected; public TCP authentication is tested separately.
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
#include <limits>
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
    for (const auto* suffix : {"1", "2"}) {
        const std::string pair = std::string("pair_") + suffix;
        // No PSKs needed for this authenticated-state fixture.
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
    std::map<server::ConnectionGeneration, net::UniqueFd> endpoints;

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
        endpoints.emplace(generation, net::UniqueFd{sockets[1]});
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
        if (!found) throw std::runtime_error("missing fixture peer generation " + std::to_string(generation));
        return *found;
    }

    PairFlow& state() { return router.flows.at("pair_1"); }

    void receive(const protocol::Message& message, server::ConnectionGeneration from = 1) {
        const auto bytes = encode(message);
        const auto io = net::send_some(endpoints.at(from).get(), bytes.data(), bytes.size());
        check(io.status == net::IoStatus::Progress && io.bytes == bytes.size(),
              "fixture input send failed");
        router.receive(peer(from)); // Real recv, FrameParser, decode and role dispatch.
    }

    void flush(server::ConnectionGeneration to = 2) {
        limited_fd = -1;
        auto& destination = peer(to);
        for (int i = 0; i < 4 && router.has_tx_work(destination); ++i)
            router.flush(destination);
        check(!destination.closed && !router.has_tx_work(destination), "TX did not drain");
    }

    void pause_after(std::size_t bytes) {
        limited_fd = peer(2).socket.get();
        send_allowance = bytes;
        router.flush(peer(2));
        check(!peer(2).closed && !peer(2).tx.empty(), "expected blocked current frame");
        check(peer(2).tx.started() == (bytes != 0), "unexpected TX progress");
    }

    void expect(std::initializer_list<protocol::Message> messages,
                server::ConnectionGeneration to = 2) {
        std::vector<std::uint8_t> expected;
        for (const auto& message : messages) {
            const auto bytes = encode(message);
            expected.insert(expected.end(), bytes.begin(), bytes.end());
        }
        std::vector<std::uint8_t> actual;
        std::array<std::uint8_t, 1024> buffer{};
        for (;;) {
            const auto io = net::recv_some(endpoints.at(to).get(), buffer.data(), buffer.size());
            if (io.status == net::IoStatus::WouldBlock) break;
            check(io.status == net::IoStatus::Progress, "unexpected read status");
            actual.insert(actual.end(), buffer.begin(), buffer.begin() + io.bytes);
        }
        if (actual != expected) {
            std::ostringstream detail;
            detail << "outgoing byte stream differs\nexpected:";
            for (auto byte : expected)
                detail << ' ' << std::hex << std::setfill('0') << std::setw(2) << unsigned(byte);
            detail << "\nactual:  ";
            for (auto byte : actual)
                detail << ' ' << std::hex << std::setfill('0') << std::setw(2) << unsigned(byte);
            throw std::runtime_error(detail.str());
        }
    }

    void reject(const protocol::Message& message, std::uint8_t code = 5) {
        receive(message);
        // Check both destinations before expecting any state-dependent next command.
        flush();
        expect({});
        flush(1);
        expect({protocol::ErrorMessage{code,
            static_cast<std::uint8_t>(protocol::message_type(message))}}, 1);
    }
};

void invalid_first_stop() {
    for (const std::uint32_t sequence : {99U, 2U, std::numeric_limits<std::uint32_t>::max()}) {
        for (const std::uint8_t reason : {1, 3}) {
            Fixture f;
            // Agreed invalid-first policy: error, no forwarding, no watermark mutation.
            f.reject(protocol::Stop{sequence, reason});
            check(f.state().controller_watermark == 0, "invalid-first STOP consumed sequence");
            check(f.state().gate.stage() == server::ControlGate::Stage::Idle,
                  "invalid-first STOP changed gate");
            f.receive(protocol::ControlState{1, 20, -15});
            f.flush();
            f.expect({protocol::ControlState{1, 20, -15}});
            f.receive(protocol::ControlReceived{1}, 2);
            check(!f.state().gate.has_outstanding_barrier(), "first control receipt rejected");
            f.receive(protocol::Stop{2, reason});
            f.flush();
            f.expect({protocol::Stop{2, reason}});
        }
    }
}

void first_commands() {
    const protocol::Message commands[] = {protocol::ControlState{1, 0, 0},
        protocol::Stop{1, 1}, protocol::Stop{1, 3}, protocol::Unstop{1}};
    for (const auto& command : commands) {
        Fixture f;
        f.receive(command);
        f.flush();
        f.expect({command});
        check(f.state().controller_watermark == 1, "first command did not set shared watermark");
        f.flush(1);
        f.expect({}, 1);
    }
    for (const protocol::Message& command : {protocol::Message{protocol::ControlState{99, 0, 0}},
                                           protocol::Message{protocol::Unstop{99}}}) {
        Fixture f;
        f.reject(command);
        check(f.state().controller_watermark == 0, "invalid-first ordinary command accepted");
    }
}

void stale_stop_watermark_and_receipt() {
    for (const std::uint8_t reason : {1, 3}) {
        Fixture f;
        f.receive(protocol::ControlState{1, 10, -10});
        f.flush();
        f.expect({protocol::ControlState{1, 10, -10}});
        f.receive(protocol::ControlState{10, 20, 20}); // Pending, watermark already 10.
        for (const std::uint32_t sequence : {10U, 2U, 1U}) {
            f.receive(protocol::Stop{sequence, reason});
            f.flush(); // Must not wait for CONTROL_RECEIVED(1).
            f.expect({protocol::Stop{sequence, reason}});
            check(f.state().controller_watermark == 10, "stale STOP rewound watermark");
            check(f.state().gate.has_outstanding_barrier(), "STOP cleared receipt barrier");
            check(!f.state().gate.latest_pending(), "STOP retained unsent normal control");
        }
        for (const std::uint32_t sequence : {9U, 10U}) {
            f.reject(protocol::ControlState{sequence, 0, 0});
            f.reject(protocol::Unstop{sequence});
        }
        f.receive(protocol::ControlState{11, 30, 0});
        f.flush();
        f.expect({}); // Old receipt barrier still blocks post-STOP control.
        f.receive(protocol::ControlReceived{1}, 2);
        f.flush();
        f.expect({protocol::ControlState{11, 30, 0}});
        f.receive(protocol::ControlReceived{11}, 2);
        check(f.state().gate.stage() == server::ControlGate::Stage::Idle, "receipt not retired");
    }
}

void invalid_controller_stop() {
    const protocol::Stop invalid[] = {{0, 1}, {0, 3}, {0, 2}, {2, 2}, {2, 0}, {2, 4}, {2, 255}};
    for (const bool established : {false, true}) {
        for (const auto& stop : invalid) {
            Fixture f;
            if (established) {
                f.receive(protocol::Unstop{1});
                f.flush();
                f.expect({protocol::Unstop{1}});
            }
            // Preserve existing NOT_ALLOWED policy (F06 error-code cleanup is out of scope).
            f.reject(stop, 2);
            check(f.state().controller_watermark == (established ? 1U : 0U),
                  "invalid STOP changed watermark");
            if (established) {
                check(f.state().unstop && !f.state().unstop->canceled,
                      "invalid STOP canceled legitimate UNSTOP");
                f.receive(protocol::UnstopResult{1, 2}, 2);
                f.flush(1);
                f.expect({protocol::UnstopResult{1, 2}}, 1);
            }
        }
    }
}

void partial_control_and_stop() {
    const protocol::ControlState control{1, 10, -10};
    for (std::size_t offset = 0; offset < encode(control).size(); ++offset) {
        Fixture f;
        f.receive(control);
        f.pause_after(offset);
        f.receive(protocol::ControlState{8, 20, 0});
        f.receive(protocol::Stop{8, 1}); // Duplicate sequence, still safety-effective.
        f.flush();
        if (offset == 0) f.expect({protocol::Stop{8, 1}});
        else f.expect({control, protocol::Stop{8, 1}});
        check(f.state().gate.has_outstanding_barrier() == (offset != 0),
              "STOP changed partial/full-send barrier ownership");
        check(!f.state().gate.latest_pending(), "STOP retained pending control");
        f.receive(protocol::ControlState{9, 0, 0});
        f.flush();
        if (offset != 0) {
            f.expect({});
            f.receive(protocol::ControlReceived{1}, 2);
            f.flush();
        }
        f.expect({protocol::ControlState{9, 0, 0}});
        f.receive(protocol::ControlReceived{9}, 2);
    }
}

void stale_stop_cancels_unstop() {
    const protocol::Unstop unstop{10};
    for (std::size_t offset = 0; offset <= encode(unstop).size(); ++offset) {
        Fixture f;
        f.receive(protocol::Stop{1, 1});
        f.flush();
        f.expect({protocol::Stop{1, 1}});
        f.receive(unstop);
        if (offset == encode(unstop).size()) f.flush();
        else f.pause_after(offset);
        f.receive(protocol::Stop{5, 3}); // Regressive but authorized STOP.
        f.flush();
        if (offset == 0) f.expect({protocol::Stop{5, 3}});
        else f.expect({unstop, protocol::Stop{5, 3}});
        check(f.state().controller_watermark == 10, "canceling STOP rewound watermark");
        if (offset != 0) {
            check(f.state().unstop && f.state().unstop->canceled, "missing canceled correlation");
            f.receive(protocol::UnstopResult{10, 0}, 2);
            f.flush(1);
            f.expect({}, 1); // Late OK must not reach Controller.
        }
        check(!f.state().unstop, "canceled transaction not retired");
        f.reject(protocol::Unstop{10});
        f.receive(protocol::Unstop{11});
        f.flush();
        f.expect({protocol::Unstop{11}});
        f.receive(protocol::UnstopResult{11, 2}, 2);
        f.flush(1);
        f.expect({protocol::UnstopResult{11, 2}}, 1);
    }
}

void lifecycle_and_pair_isolation() {
    Fixture f;
    check(f.router.required(f.peer(2), protocol::PeerStatus{1, 1}), "lifecycle enqueue");
    f.receive(protocol::Stop{1, 1});
    f.receive(protocol::ControlState{2, 0, 0});
    f.flush();
    f.expect({protocol::PeerStatus{1, 1}, protocol::Stop{1, 1}, protocol::ControlState{2, 0, 0}});
    f.receive(protocol::ControlReceived{2}, 2);
    f.receive(protocol::Stop{1, 3}, 3);
    f.flush(4);
    f.expect({protocol::Stop{1, 3}}, 4);
    f.flush();
    f.expect({}); // Controller 2 cannot target pair 1 (no target ID on wire).
    f.receive(protocol::Stop{3, 1}, 4); // Vehicle cannot issue Controller STOP.
    f.flush(4);
    f.expect({protocol::ErrorMessage{2, 7}}, 4);
    f.flush(3);
    f.expect({}, 3);
    check(f.state().controller_watermark == 2, "foreign STOP changed pair 1 watermark");
}

void vehicle_only_reconnect() {
    Fixture f;
    f.receive(protocol::Stop{1, 1});
    f.receive(protocol::Stop{99, 3});
    f.flush();
    f.expect({protocol::Stop{1, 1}, protocol::Stop{99, 3}});
    f.peer(2).disconnect_reason = 2;
    f.peer(2).closed = true;
    f.router.cleanup();
    f.flush(1);
    f.expect({protocol::PeerStatus{0, 2}}, 1);
    check(f.state().controller_watermark == 99, "Vehicle retirement reset Controller sequence");
    auto& replacement = f.add("vehicle_1", 5);
    f.router.activate(replacement);
    f.flush(5);
    f.expect({protocol::PeerStatus{1, 1}}, 5);
    f.flush(1);
    f.expect({protocol::PeerStatus{1, 1}}, 1);
    check(!f.router.find(2) && f.router.counterpart(f.peer(1))->generation == 5,
          "retired Vehicle still owns route");
    f.receive(protocol::ControlState{98, 0, 0});
    f.receive(protocol::Unstop{99});
    f.flush(1);
    f.expect({protocol::ErrorMessage{5, 5}, protocol::ErrorMessage{5, 11}}, 1);
    f.flush(5);
    f.expect({}, 5);
    f.receive(protocol::Stop{1, 1});
    f.receive(protocol::ControlState{100, 0, 0});
    f.flush(5);
    f.expect({protocol::Stop{1, 1}, protocol::ControlState{100, 0, 0}}, 5);
    f.receive(protocol::ControlReceived{100}, 5);
    check(f.state().controller_watermark == 100, "continued command not accepted");
}

void no_wrap() {
    Fixture f;
    f.receive(protocol::Stop{1, 1});
    f.receive(protocol::Stop{std::numeric_limits<std::uint32_t>::max(), 3});
    f.receive(protocol::Stop{1, 1});
    f.flush();
    f.expect({protocol::Stop{1, 1}, protocol::Stop{std::numeric_limits<std::uint32_t>::max(), 3},
              protocol::Stop{1, 1}});
    for (const std::uint32_t sequence : {0U, 1U, std::numeric_limits<std::uint32_t>::max()}) {
        f.reject(protocol::ControlState{sequence, 0, 0});
        f.reject(protocol::Unstop{sequence});
    }
    check(f.state().controller_watermark == std::numeric_limits<std::uint32_t>::max(),
          "command sequence wrapped or stale STOP rewound it");
}
} // namespace

// Test-only deterministic partial send/EAGAIN, matching the established F02 harness.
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
        {"invalid-first STOP(2/99/UINT32_MAX) rejected; CONTROL(1) remains valid", invalid_first_stop},
        {"first shared command CONTROL/STOP/UNSTOP(1)", first_commands},
        {"stale STOP safety, watermark, ordinary rejection and outstanding receipt", stale_stop_watermark_and_receipt},
        {"invalid Controller STOP sequence/reasons cannot cancel UNSTOP", invalid_controller_stop},
        {"STOP at CONTROL byte offsets 0..15", partial_control_and_stop},
        {"stale STOP cancels UNSTOP at offsets 0..12; late OK dropped", stale_stop_cancels_unstop},
        {"mandatory lifecycle/STOP/control ordering and pair isolation", lifecycle_and_pair_isolation},
        {"Vehicle-only reconnect preserves sequence and changes route generation", vehicle_only_reconnect},
        {"UINT32_MAX, stale STOP and no wrap", no_wrap},
    };
    int failures = 0;
    for (const auto& test : tests) {
        try {
            test.second();
            std::cout << "PASS F03: " << test.first << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL F03: " << test.first << ": " << error.what() << '\n';
        }
    }
    return failures == 0 ? 0 : 1;
}
