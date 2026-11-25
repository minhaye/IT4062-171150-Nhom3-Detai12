// Additive B02 coverage using the existing F04 production-runtime fixture.
#define main b02_extended_f04_main
#define __wrap_recv b02_extended_original_recv
#include "test_routing_io_faults.cpp"
#undef __wrap_recv
#undef main

namespace {
int crossing_fd = -1;
Clock::time_point crossing_time{};
}

extern "C" ssize_t __wrap_recv(int fd, void* data, size_t n, int flags) {
    if (fd == crossing_fd) fake_now = crossing_time;
    return b02_extended_original_recv(fd, data, n, flags);
}

namespace {
void tx_actual_loop(int offset) {
    const auto descriptors = fd_count();
    auto credentials = config(1);
    for (auto& entry : credentials) entry.second.secret.assign(32, 0x49);
    struct Endpoint {
        std::string id;
        int server_fd;
        net::UniqueFd socket;
        protocol::FrameParser parser;
        bool online = false;
        bool eof = false;
    };
    std::vector<Endpoint> endpoints;
    for (const auto* id : {"c1", "v1"}) {
        int pair[2];
        check(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair) == 0,
              "loop socketpair");
        accepts.push_back(pair[0]);
        endpoints.push_back(Endpoint{id, pair[0], net::UniqueFd{pair[1]}, {}, false, false});
    }
    sends.clear(); receives.clear();
    fake_now = Clock::time_point{10s};
    loop_running = true; stop_requested = 0;
    int stage = 0, turns = 0, controls = 0, offline = 0;
    unsigned late_send_calls = 0;
    Clock::time_point origin{};
    const int vehicle_fd = endpoints[1].server_fd;
    poll_script = [&](pollfd* fds, nfds_t count) {
        check(++turns < 40, "bounded TX-crossing loop");
        if (stage == 3) late_send_calls += turn_sends[vehicle_fd];
        turn_sends.clear();
        for (auto& endpoint : endpoints) {
            bool eof;
            const auto bytes = drain(endpoint.socket.get(), &eof);
            endpoint.eof = endpoint.eof || eof;
            check(endpoint.parser.feed(bytes.data(), bytes.size(), [&](protocol::RawFrame&& raw) {
                const auto message = std::get<protocol::Message>(
                    protocol::decode_payload(raw.message_type, raw.payload));
                if (const auto* challenge = std::get_if<protocol::AuthChallenge>(&message)) {
                    protocol::AuthResponse response;
                    check(auth::encode_client_id(endpoint.id, response.client_id_field), "canonical ID");
                    response.authenticator = *auth::compute_authenticator(
                        credentials.at(endpoint.id).secret, challenge->nonce, response.client_id_field);
                    write_bytes(endpoint.socket.get(), encode(response));
                } else if (const auto* result = std::get_if<protocol::AuthResult>(&message)) {
                    check(result->result_code == 0, "loop authentication");
                } else if (const auto* status = std::get_if<protocol::PeerStatus>(&message)) {
                    if (status->peer_state == 1) endpoint.online = true;
                    else if (status->reason == 3) ++offline;
                } else if (const auto* control = std::get_if<protocol::ControlState>(&message)) {
                    check(endpoint.id == "v1" && control->control_seq == 1 &&
                          control->throttle == 10 && control->steering == -10, "exact control");
                    ++controls;
                } else {
                    const auto* error = std::get_if<protocol::ErrorMessage>(&message);
                    check(endpoint.id == "c1" && error && error->error_code == 2 &&
                          error->related_message_type == 8, "crossing trigger is rejected wrong-role telemetry");
                }
            }).status == protocol::ParseStatus::Ok, "loop output framing");
        }
        if (stage == 0 && endpoints[0].online && endpoints[1].online) {
            origin = fake_now;
            sends[vehicle_fd] = Script{{}, -EAGAIN, 0};
            write_bytes(endpoints[0].socket.get(), encode(protocol::ControlState{1, 10, -10}));
            stage = 1;
        } else if (stage == 1 && sends.at(vehicle_fd).calls > 0) {
            check(controls == 0, "pending zero-byte episode");
            // The actual loop's post-poll sweep sees 999. Earlier Controller RX
            // advances time before the later Vehicle POLLOUT dispatch.
            fake_now = origin + 999ms;
            crossing_time = origin + std::chrono::milliseconds(offset);
            crossing_fd = endpoints[0].server_fd;
            write_bytes(endpoints[0].socket.get(), encode(protocol::Telemetry{0, 0, 101, 0}));
            sends.erase(vehicle_fd);
            stage = 3;
        } else if (stage == 3 && (controls || (endpoints[1].eof && offline))) {
            if (offset < 1000) {
                check(controls == 1 && !endpoints[1].eof && late_send_calls == 1,
                      "999ms actual-loop progress remains allowed");
            } else {
                check(controls == 0 && endpoints[1].eof && offline == 1 && late_send_calls == 0,
                      "expired actual-loop TX closes before any send");
                check(::fcntl(vehicle_fd, F_GETFD) == -1 && errno == EBADF, "retired fd closed");
            }
            stop_requested = 1;
            return 0;
        }
        const int ready = __real_poll(fds, count, 0);
        if (!accepts.empty()) { fds[0].revents |= POLLIN; return ready + 1; }
        return ready;
    };
    try {
        check(run("127.0.0.1", 0, credentials) == 0 && stage == 3, "actual loop completed");
    } catch (...) {
        poll_script = {}; crossing_fd = -1; loop_running = false; stop_requested = 0;
        for (int fd : accepts) ::close(fd);
        accepts.clear(); sends.clear(); receives.clear();
        throw;
    }
    poll_script = {}; crossing_fd = -1; loop_running = false; stop_requested = 0;
    sends.clear(); receives.clear(); endpoints.clear();
    check(fd_count() == descriptors, "loop descriptor recovery");
    std::cout << "PASS B02 actual-loop TX: outer=999 dispatch=" << offset
              << " controls=" << controls << " late_send_calls=" << late_send_calls << '\n';
}

void telemetry_validation() {
    Fixture f;
    for (const auto& telemetry : {protocol::Telemetry{0, 0, 101, 0},
                                  protocol::Telemetry{1, 0, 0, -101}}) {
        f.rx(telemetry, 2); f.flush(2); f.expect({protocol::ErrorMessage{4, 8}}, 2);
        check(f.state().telemetry_watermark == 0, "invalid range cannot consume first telemetry");
        f.flush(1); f.expect({}, 1);
    }
    f.rx(protocol::Telemetry{0, 0, 100, -100}, 2);
    f.flush(2); f.expect({protocol::ErrorMessage{5, 8}}, 2);
    f.rx(protocol::Telemetry{1, 0, 100, -100}, 2);
    f.flush(1); f.expect({protocol::Telemetry{1, 0, 100, -100}}, 1);
    f.rx(protocol::Telemetry{2, 0, -100, 100}, 2);
    f.flush(1); f.expect({protocol::Telemetry{2, 0, -100, 100}}, 1);
    f.rx(protocol::Telemetry{9, 0, 101, 0}, 2);
    f.flush(2); f.expect({protocol::ErrorMessage{4, 8}}, 2);
    check(f.state().telemetry_watermark == 2, "invalid higher sequence cannot mutate watermark");
    f.flush(1); f.expect({}, 1);
    f.rx(protocol::Telemetry{3, 0, 0, 0}, 2);
    f.flush(1); f.expect({protocol::Telemetry{3, 0, 0, 0}}, 1);
}

void offline_session_validation() {
    for (const bool established : {false, true}) {
        Fixture f;
        if (established) {
            for (const unsigned seq : {1U, 10U}) {
                f.rx(protocol::ControlState{seq, 10, -10}); f.flush();
                f.expect({protocol::ControlState{seq, 10, -10}});
                f.rx(protocol::ControlReceived{seq}, 2);
            }
        }
        ::shutdown(f.endpoints.at(2).get(), SHUT_WR);
        f.router.receive(f.peer(2)); f.router.cleanup();
        f.flush(1); f.expect({protocol::PeerStatus{0, 2}}, 1);
        const auto watermark = established ? 10U : 0U;
        auto reject = [&](const protocol::Message& message, std::uint8_t code) {
            f.rx(message); f.flush(1);
            f.expect({protocol::ErrorMessage{code,
                static_cast<std::uint8_t>(protocol::message_type(message))}}, 1);
            check(f.state().controller_watermark == watermark &&
                  f.state().gate.stage() == server::ControlGate::Stage::Idle && !f.state().unstop,
                  "offline rejection cannot consume, queue or arm");
        };
        for (const unsigned seq : {0U, 1U, 9U, 10U, 11U, 99U}) {
            const bool valid = seq && (watermark ? seq > watermark : seq == 1);
            reject(protocol::ControlState{seq, 10, -10}, valid ? 3 : 5);
            reject(protocol::Unstop{seq}, valid ? 3 : 5);
        }
        for (const unsigned seq : {1U, 9U, 10U, 11U}) {
            for (const std::uint8_t reason : {1, 3})
                reject(protocol::Stop{seq, reason}, (watermark || seq == 1) ? 3 : 5);
        }
        reject(protocol::ControlState{0, 101, 0}, 4);
        reject(protocol::Telemetry{0, 0, 101, 0}, 2);
        reject(protocol::Stop{0, 1}, 5); // Retain the existing WAITING policy.
        reject(protocol::Stop{9, 2}, 2);
        // Trustworthy framing with a wrong exact payload size precedes role/state.
        auto malformed = encode(protocol::ControlState{1, 0, 0});
        malformed[7] = 7; malformed.pop_back();
        write_bytes(f.endpoints.at(1).get(), malformed); f.router.receive(f.peer(1));
        f.flush(1); f.expect({protocol::ErrorMessage{7, 5}}, 1);
        auto& vehicle = f.add("v1", 5);
        f.router.activate(vehicle);
        f.flush(5); f.expect({protocol::PeerStatus{1, 1}}, 5);
        f.flush(1); f.expect({protocol::PeerStatus{1, 1}}, 1);
        f.flush(5); f.expect({}, 5); // No offline command replay.
        if (established) {
            f.rx(protocol::Stop{9, 1}); f.flush(5); f.expect({protocol::Stop{9, 1}}, 5);
            check(f.state().controller_watermark == 10, "authorized stale STOP cannot rewind");
        }
        const auto next = established ? 11U : 1U;
        f.rx(protocol::ControlState{next, 20, -20}); f.flush(5);
        f.expect({protocol::ControlState{next, 20, -20}}, 5);
        f.rx(protocol::ControlReceived{next}, 5);
        ::shutdown(f.endpoints.at(1).get(), SHUT_WR);
        f.router.receive(f.peer(1)); f.router.cleanup();
        f.flush(5); f.expect({protocol::PeerStatus{0, 2}}, 5);
        check(f.state().controller_watermark == 0, "Controller retirement resets watermark");
        auto& controller = f.add("c1", 6);
        f.router.activate(controller);
        f.flush(6); f.expect({protocol::PeerStatus{1, 1}}, 6);
        f.flush(5); f.expect({protocol::PeerStatus{1, 1}}, 5);
        f.rx(protocol::ControlState{2, 0, 0}, 6);
        f.flush(6); f.expect({protocol::ErrorMessage{5, 5}}, 6);
        f.rx(protocol::ControlState{1, 0, 0}, 6); f.flush(5);
        f.expect({protocol::ControlState{1, 0, 0}}, 5);
        f.rx(protocol::ControlReceived{1}, 5);
        f.healthy();
    }
}

void auth_timeout_delivery() {
    Fixture f;
    auto& peer = f.peer(2);
    check(f.router.registry.detach("v1", 2), "release fixture identity");
    peer.owner_id.clear(); peer.pair_id.clear(); peer.phase = Phase::AwaitResponse;
    peer.deadline = fake_now;
    protocol::AuthResponse response{};
    f.rx(response, 2);
    check(peer.phase == Phase::Closing && peer.owner_id.empty(), "timeout before identity acquisition");
    f.rx(response, 2); // Closing phase must ignore pipelined follow-on auth.
    f.flush(2); f.router.cleanup();
    f.expect({protocol::AuthResult{4}}, 2, true);
}

void offline_before_cleanup() {
    Fixture f;
    f.rx(protocol::Stop{1, 1}); f.rx(protocol::Stop{10, 1});
    f.flush(); f.expect({protocol::Stop{1, 1}, protocol::Stop{10, 1}});
    // A destination can retire during dispatch before the next outer cleanup.
    f.peer(2).closed = true;
    f.rx(protocol::ControlState{9, 0, 0});
    f.rx(protocol::Unstop{9});
    f.rx(protocol::ControlState{0, 101, 0});
    f.rx(protocol::Telemetry{0, 0, 101, 0});
    f.flush(1);
    f.expect({protocol::ErrorMessage{5, 5}, protocol::ErrorMessage{5, 11},
              protocol::ErrorMessage{4, 5}, protocol::ErrorMessage{2, 8}}, 1);
    check(!f.state().active && f.state().controller_watermark == 10, "pending cleanup preserves session");
    f.router.cleanup();
    f.flush(1); f.expect({protocol::PeerStatus{0, 3}}, 1);
}
} // namespace

int main() {
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"actual-loop TX dispatch999", [] { tx_actual_loop(999); }},
        {"actual-loop TX dispatch1000", [] { tx_actual_loop(1000); }},
        {"actual-loop TX dispatch1001", [] { tx_actual_loop(1001); }},
        {"telemetry invalid non-routing/watermarks and valid endpoints", telemetry_validation},
        {"offline first/stale/gapped commands, STOP, reconnect, generation reset", offline_session_validation},
        {"ordered AUTH_TIMEOUT and retirement, no pipelined auth retry", auth_timeout_delivery},
        {"offline precedence before deferred cleanup", offline_before_cleanup},
        {"positive byte999 restarts1999, both roles", zero_byte_positive_reset},
        {"partial challenge/full-send timer origin unchanged", challenge_full_send_clock},
    };
    int failures = 0;
    for (const auto& test : tests) {
        try { test.second(); std::cout << "PASS B02 extension: " << test.first << '\n'; }
        catch (const std::exception& e) {
            ++failures; std::cerr << "FAIL B02 extension: " << test.first << ": " << e.what() << '\n';
        }
    }
    return failures ? 1 : 0;
}
