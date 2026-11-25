// Base: a2b72b045a737506c09fcd02c3d6dc5b239429ad.
// Reuse original F04 helpers/assertions without modifying production or old tests.
// New receive seam models 1-2 ms elapsed inside recv after run()'s post-poll check.
#define main b02_original_f04_main
#define __wrap_recv b02_original_wrap_recv
#include "tests/test_routing_io_faults.cpp"
#undef __wrap_recv
#undef main

namespace {
int advance_fd = -1;
Clock::time_point dispatch_time{};
}
extern "C" ssize_t __wrap_recv(int fd, void* data, size_t n, int flags) {
    if (fd == advance_fd) fake_now = dispatch_time;
    return b02_original_wrap_recv(fd, data, n, flags);
}

namespace {
bool auth_dispatch_boundary(int offset) {
    auto credentials = config(1);
    credentials.at("c1").secret.assign(32, 0x6b); // disposable test value, never printed
    int fds[2];
    check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) == 0, "socketpair");
    net::UniqueFd client{fds[1]};
    const int server_fd = fds[0];
    accepts.push_back(server_fd);
    loop_running = true;
    stop_requested = 0;
    fake_now = Clock::time_point{10s};
    const auto challenge_sent = fake_now;
    protocol::FrameParser parser;
    bool responded = false;
    int auth_code = -1;
    int turns = 0;
    poll_script = [&](pollfd* pfds, nfds_t n) {
        check(++turns < 20, "bounded production loop");
        const auto bytes = drain(client.get());
        check(parser.feed(bytes.data(), bytes.size(), [&](protocol::RawFrame&& raw) {
            const auto message = std::get<protocol::Message>(protocol::decode_payload(raw.message_type, raw.payload));
            if (const auto* c = std::get_if<protocol::AuthChallenge>(&message)) {
                protocol::AuthResponse response;
                check(auth::encode_client_id("c1", response.client_id_field), "encode ID");
                response.authenticator = *auth::compute_authenticator(credentials.at("c1").secret,
                    c->nonce, response.client_id_field);
                write_bytes(client.get(), encode(response));
                // Deadline check at 4999; recv/dispatch observes offset 4999/5000/5001.
                fake_now = challenge_sent + 4999ms;
                dispatch_time = challenge_sent + std::chrono::milliseconds(offset);
                advance_fd = server_fd;
                responded = true;
            } else if (const auto* a = std::get_if<protocol::AuthResult>(&message)) {
                auth_code = a->result_code;
            }
        }).status == protocol::ParseStatus::Ok, "output framing");
        if (auth_code >= 0) { stop_requested = 1; return 0; }
        const int ready = __real_poll(pfds, n, 0);
        if (!accepts.empty()) { pfds[0].revents |= POLLIN; return ready + 1; }
        return ready;
    };
    const int rc = run("127.0.0.1", 0, credentials);
    poll_script = {};
    loop_running = false;
    stop_requested = 0;
    advance_fd = -1;
    check(rc == 0 && responded && auth_code >= 0 && accepts.empty(), "actual loop exercised");
    const int expected = offset < 5000 ? 0 : 4;
    const bool ok = auth_code == expected;
    std::cout << (ok ? "PASS" : "FAIL") << " B02-AUTH actual run() postpoll_check_ms=4999"
              << " recv_dispatch_ms=" << offset << " expected_auth_code=" << expected
              << " actual_auth_code=" << auth_code << '\n';
    return ok;
}

bool tx_dispatch_boundary(int offset) {
    Fixture f;
    const auto start = fake_now;
    f.rx(protocol::ControlState{1, 10, -10});
    f.pause(0);
    fake_now = start + 999ms;
    f.router.deadlines(fake_now);
    check(!f.peer(2).closed, "before deadline");
    fake_now = start + std::chrono::milliseconds(offset);
    // Production loop may have elapsed during an earlier peer's dispatch.
    // A positive send should not rescue an episode already expired at entry.
    sends.erase(f.peer(2).socket.get());
    f.router.flush(f.peer(2));
    f.router.deadlines(fake_now);
    const bool expected_closed = offset >= 1000;
    const bool ok = f.peer(2).closed == expected_closed;
    std::cout << (ok ? "PASS" : "FAIL") << " B02-TX postpoll_check_ms=999"
              << " flush_dispatch_ms=" << offset << " expected_closed=" << expected_closed
              << " actual_closed=" << f.peer(2).closed
              << " remaining=" << f.peer(2).tx.remaining() << '\n';
    return ok;
}

bool expect_error(const char* label, const protocol::Message& message,
                  std::uint8_t expected, bool controller, bool active = true,
                  std::uint32_t watermark = 0) {
    Fixture f;
    f.state().active = active;
    f.state().controller_watermark = watermark;
    f.rx(message, controller ? 1 : 2);
    const auto& q = f.peer(controller ? 1 : 2).required;
    check(!q.empty(), "error queued");
    const auto* e = std::get_if<protocol::ErrorMessage>(&q.back());
    check(e != nullptr, "ERROR required");
    const bool ok = e->error_code == expected;
    std::cout << (ok ? "PASS" : "FAIL") << " B02-VALIDATION " << label
              << " expected_error=" << unsigned(expected)
              << " actual_error=" << unsigned(e->error_code)
              << " active=" << active << '\n';
    return ok;
}
}

int main() {
    int failures = 0;
    try {
        for (int offset : {4999,5000,5001}) failures += !auth_dispatch_boundary(offset);
        for (int offset : {999,1000,1001}) failures += !tx_dispatch_boundary(offset);
        // Spec24 puts application range before sequence, and sequence before readiness.
        failures += !expect_error("telemetry-invalid-range-and-sequence",
            protocol::Telemetry{0,0,101,0}, 4, false);
        failures += !expect_error("telemetry-valid-sequence-invalid-range",
            protocol::Telemetry{1,0,101,0}, 4, false);
        failures += !expect_error("telemetry-invalid-sequence-valid-range",
            protocol::Telemetry{0,0,100,-100}, 5, false);
        failures += !expect_error("offline-stale-control-watermark10",
            protocol::ControlState{9,10,-10}, 5, true, false, 10);
        failures += !expect_error("offline-stale-unstop-watermark10",
            protocol::Unstop{9}, 5, true, false, 10);
        failures += !expect_error("offline-invalid-range-before-sequence",
            protocol::ControlState{0,101,0}, 4, true, false, 10);
        failures += !expect_error("wrong-role-before-range-and-sequence",
            protocol::Telemetry{0,0,101,0}, 2, true);
        failures += !expect_error("invalid-status-enumeration",
            protocol::VehicleStatus{2,7}, 7, false);
        failures += !expect_error("forbidden-controller-stop-reason",
            protocol::Stop{1,2}, 2, true);
        failures += !expect_error("unknown-controller-stop-reason",
            protocol::Stop{1,255}, 2, true);
    } catch (const std::exception& e) {
        std::cerr << "HARNESS ERROR: " << e.what() << '\n';
        return 2;
    }
    std::cout << "B02 regression failures=" << failures << '\n';
    return failures ? 1 : 0;
}
