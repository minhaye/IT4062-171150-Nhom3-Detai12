// Deterministic fake Server/syscall/clock tests linked to actual Agent networking.
// Wrappers exist ONLY in this test executable. No production test switches.
#include "vehicle/agent_network.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <deque>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

extern "C" int __real_connect(int, const sockaddr*, socklen_t);
extern "C" int __real_getsockopt(int, int, int, void*, socklen_t*);
extern "C" int __real_poll(pollfd*, nfds_t, int);
extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" ssize_t __real_recv(int, void*, size_t, int);

namespace {
using namespace vctl;
using namespace vctl::vehicle;
using namespace std::chrono_literals;
using Bytes = std::vector<std::uint8_t>;
AgentNetwork::Clock::time_point now{10s};
int agent_fd = -1;
bool pending_connect = false;
bool immediate_connect = false, real_send = false;
int connect_error = 0, so_error = 0, getso_error = 0, poll_error = 0;
unsigned sends = 0, receives = 0, polls = 0, so_checks = 0;
short last_interest = 0;
int last_timeout = -1;
std::optional<short> ready;
std::deque<int> send_script, recv_script;
std::deque<std::uint8_t> injected_rx;
Bytes captured_tx;
std::function<void()> poll_action, recv_action;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void reset_seams() {
    now = AgentNetwork::Clock::time_point{10s}; agent_fd = -1;
    pending_connect = false;
    immediate_connect = real_send = false;
    connect_error = so_error = getso_error = poll_error = 0;
    sends = receives = polls = so_checks = 0;
    ready.reset(); send_script.clear(); recv_script.clear();
    injected_rx.clear();
    captured_tx.clear();
    poll_action = {}; recv_action = {};
}
std::string test_psk() {
    // Public, deterministic, test-only bytes 0..31. Never deployed credentials.
    const char* digits = "0123456789abcdef";
    std::string result;
    for (unsigned i = 0; i < 32; ++i) {
        result += digits[i >> 4]; result += digits[i & 15];
    }
    return result;
}
void environment() { check(::setenv("VCTL_PSK_HEX", test_psk().c_str(), 1) == 0, "setenv"); }
Bytes encode(const protocol::Message& message) {
    return std::get<Bytes>(protocol::encode_frame(message));
}
Bytes join(const std::vector<protocol::Message>& messages) {
    Bytes result;
    for (const auto& message : messages) {
        auto bytes = encode(message); result.insert(result.end(), bytes.begin(), bytes.end());
    }
    return result;
}
protocol::AuthChallenge challenge(unsigned offset = 0) {
    protocol::AuthChallenge value;
    for (unsigned i = 0; i < 32; ++i) value.nonce[i] = static_cast<std::uint8_t>(i + offset);
    return value;
}
struct Recorder : NetworkObserver {
    std::vector<NetworkEvent> events;
    Recorder() { events.reserve(2048); }
    void observe(const NetworkEvent& event) noexcept override { events.push_back(event); }
    unsigned count(NetworkEventKind kind) const {
        return static_cast<unsigned>(std::count_if(events.begin(), events.end(),
            [kind](const auto& event) { return event.kind == kind; }));
    }
};
struct Fixture {
    net::UniqueFd listener, peer;
    Recorder observer;
    NetworkConfig config;
    std::unique_ptr<AgentNetwork> network;
    explicit Fixture(const std::string& id = "vehicle_01") {
        reset_seams(); environment();
        listener.reset(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
        check(bool(listener), "fixture socket");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        check(::bind(listener.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
              ::listen(listener.get(), 4) == 0, "fixture bind/listen");
        socklen_t length = sizeof(address);
        check(::getsockname(listener.get(), reinterpret_cast<sockaddr*>(&address), &length) == 0,
              "fixture getsockname");
        config.port = ntohs(address.sin_port); config.client_id = id;
        network = std::make_unique<AgentNetwork>(config, observer);
        check(network->prepare(), "prepare valid config");
    }
    ~Fixture() { network.reset(); reset_seams(); }
    void start() {
        check(network->connect(), "nonblocking connect");
        pollfd accept_ready{listener.get(), POLLIN, 0};
        check(__real_poll(&accept_ready, 1, 1000) == 1, "fixture accept readiness");
        peer.reset(::accept4(listener.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
        check(bool(peer), "fixture accept4");
        ready = POLLOUT;
        network->poll_once(0);
        ready.reset();
        check(network->phase() == NetworkPhase::WaitChallenge, "TCP established phase");
        check((::fcntl(agent_fd, F_GETFL) & O_NONBLOCK) &&
              (::fcntl(agent_fd, F_GETFD) & FD_CLOEXEC), "nonblocking CLOEXEC socket");
        int value = 0; socklen_t length = sizeof(value);
        for (const auto& item : std::vector<std::pair<int, int>>{{SO_KEEPALIVE, 1},
                 {TCP_KEEPIDLE, 5}, {TCP_KEEPINTVL, 2}, {TCP_KEEPCNT, 3}}) {
            const int level = item.first == SO_KEEPALIVE ? SOL_SOCKET : IPPROTO_TCP;
            check(__real_getsockopt(agent_fd, level, item.first, &value, &length) == 0 &&
                  value == item.second, "keepalive baseline");
        }
    }
    void input(const Bytes& bytes) {
        // Exact fake recv chunk boundaries, independent of TCP scheduling/Nagle.
        // Real TCP/HMAC is separately exercised by test_vehicle_network_real.py.
        injected_rx.insert(injected_rx.end(), bytes.begin(), bytes.end());
        recv_script = {static_cast<int>(bytes.size()), -EAGAIN};
        ready = POLLIN; network->poll_once(0); ready.reset(); recv_script.clear();
    }
    void input(const protocol::Message& message) { input(encode(message)); }
    void flush() { ready = POLLOUT; network->poll_once(0); ready.reset(); }
    Bytes drain() {
        Bytes result = std::move(captured_tx);
        captured_tx.clear();
        std::array<std::uint8_t, 4096> buffer{};
        for (unsigned i = 0; i < 16; ++i) {
            const auto count = __real_recv(peer.get(), buffer.data(), buffer.size(), MSG_DONTWAIT);
            if (count == 0 || (count < 0 && errno == EAGAIN)) return result;
            check(count > 0, "fixture drain");
            result.insert(result.end(), buffer.begin(), buffer.begin() + count);
        }
        throw std::runtime_error("fixture drain budget");
    }
    Bytes response() {
        input(protocol::Message{challenge()}); flush();
        const auto result = drain(); check(result.size() == 72, "exact AUTH_RESPONSE frame");
        return result;
    }
    void auth() {
        start(); response(); input(protocol::AuthResult{0});
        check(network->authenticated() && network->phase() == NetworkPhase::AuthenticatedWaiting,
              "auth OK means waiting, not peer readiness");
    }
    void failed(NetworkFailure expected) {
        check(network->phase() == NetworkPhase::Disconnected && network->failure() == expected,
              "expected closed failure classification");
        check(!network->authenticated(), "retired auth");
        check(::fcntl(agent_fd, F_GETFD) == -1 && errno == EBADF, "RAII closed retired fd");
        const auto before = polls; network->poll_once(100);
        check(polls == before, "disconnected client must not poll stale fd");
    }
};

void config_validation() {
    for (const std::string& value : std::vector<std::string>{"", "0", std::string(63, 'a'), std::string(65, 'a'),
                                  std::string(64, 'g'), std::string(64, ' ')}) {
        reset_seams(); ::setenv("VCTL_PSK_HEX", value.c_str(), 1);
        Recorder recorder; NetworkConfig config; config.client_id = "vehicle_01";
        AgentNetwork network(config, recorder);
        check(!network.prepare() && !network.connect() && agent_fd == -1,
              "invalid PSK must fail before socket connect");
    }
    reset_seams(); ::unsetenv("VCTL_PSK_HEX");
    Recorder recorder; NetworkConfig config; config.client_id = "v";
    AgentNetwork missing(config, recorder); check(!missing.prepare(), "missing PSK");
    environment();
    for (const std::string& id : std::vector<std::string>{"", "wrong id", "a/b", "a@b", std::string(33, 'a'),
                                std::string("a\0b", 3), std::string(1, '\xff')}) {
        config.client_id = id; AgentNetwork invalid(config, recorder);
        check(!invalid.prepare(), "noncanonical ID rejected");
    }
    for (unsigned kind = 0; kind < 5; ++kind) {
        config = NetworkConfig{}; config.client_id = "v";
        if (kind == 0) config.port = 0;
        if (kind == 1) config.connect_timeout = 0ms;
        if (kind == 2) config.auth_timeout = -1ms;
        if (kind == 3) config.host = "";
        if (kind == 4) config.host = std::string("local\0host", 10);
        AgentNetwork invalid(config, recorder); check(!invalid.prepare(), "invalid endpoint/timers");
    }
    std::string upper = test_psk();
    std::transform(upper.begin(), upper.end(), upper.begin(), [](char c) {
        return c >= 'a' && c <= 'f' ? char(c - 'a' + 'A') : c;
    });
    ::setenv("VCTL_PSK_HEX", upper.c_str(), 1);
    config = NetworkConfig{}; config.client_id = "AZaz09_- .";
    AgentNetwork bad(config, recorder); check(!bad.prepare(), "space invalid");
    config.client_id = "AZaz09_-.";
    AgentNetwork good(config, recorder); check(good.prepare(), "uppercase hex accepted");
    config.host = "invalid numeric address%";
    AgentNetwork unresolved(config, recorder); check(!unresolved.prepare(), "DNS failure");
}

void canonical_hmac_and_splits() {
    // Independent Python hashlib/hmac known-answer for test-only key bytes 0..31,
    // nonce bytes 0..31, ID vehicle_01 padded to 32 bytes. Do not print MAC/PSK.
    const std::array<std::uint8_t, 32> expected{{
        0xef,0x4f,0xcf,0xe3,0x69,0xcf,0x78,0xa4,0xf6,0x18,0x49,0xb9,0x58,0xb4,0x68,0xa3,
        0x02,0x7b,0xe7,0x9b,0x2b,0x78,0x36,0xd2,0x12,0xd8,0x05,0x58,0xda,0xf0,0xe5,0x11}};
    for (std::size_t split = 1; split < 40; ++split) {
        Fixture f; f.start();
        const auto bytes = encode(challenge());
        f.input(Bytes(bytes.begin(), bytes.begin() + split));
        check(f.observer.count(NetworkEventKind::Challenge) == 0, "no partial challenge dispatch");
        f.input(Bytes(bytes.begin() + split, bytes.end()));
        f.flush(); const auto response = f.drain();
        check(response.size() == 72 && response[5] == 2 && response[7] == 64,
              "canonical response framing");
        const std::string id = "vehicle_01";
        check(std::equal(id.begin(), id.end(), response.begin() + 8), "ID ASCII bytes");
        check(std::all_of(response.begin() + 8 + id.size(), response.begin() + 40,
                          [](auto b) { return b == 0; }), "ID canonical zero padding");
        check(std::equal(expected.begin(), expected.end(), response.begin() + 40), "known HMAC");
        f.input(join({protocol::AuthResult{0}, protocol::PeerStatus{0, 0},
                      protocol::PeerStatus{1, 1}, protocol::PeerStatus{1, 1},
                      protocol::PeerStatus{0, 2}, protocol::PeerStatus{1, 1}}));
        check(f.network->phase() == NetworkPhase::PeerOnline, "coalesced lifecycle frames");
        std::vector<std::uint64_t> boundaries;
        for (const auto& event : f.observer.events)
            if (event.kind == NetworkEventKind::PeerStatus) boundaries.push_back(event.peer_lifecycle);
        check(boundaries == std::vector<std::uint64_t>({0, 1, 1, 1, 2}),
              "repeated ONLINE must not reset peer lifecycle");
        check(f.drain().empty(), "auth and ONLINE must not fabricate application TX");
    }
    Fixture max(std::string(32, 'Z')); max.start(); const auto response = max.response();
    check(std::all_of(response.begin() + 8, response.begin() + 40,
                      [](auto b) { return b == 'Z'; }), "32-byte ID without NUL");
    // AUTH_RESULT and PEER_STATUS at every combined split (including partial next header).
    const auto combined = join({protocol::AuthResult{0}, protocol::PeerStatus{0, 0}});
    for (std::size_t split = 1; split < combined.size(); ++split) {
        Fixture f; f.start(); f.response();
        f.input(Bytes(combined.begin(), combined.begin() + split));
        f.input(Bytes(combined.begin() + split, combined.end()));
        check(f.network->authenticated() && f.observer.count(NetworkEventKind::PeerStatus) == 1,
              "split result/peer stream");
    }
}

void ordering_and_rejection() {
    for (std::uint8_t code = 1; code <= 4; ++code) {
        Fixture f; f.start(); f.response(); f.input(protocol::AuthResult{code});
        f.failed(NetworkFailure::AuthRejected);
        check(f.observer.events.back().code == code, "auth rejection retained without credentials");
    }
    for (const auto& message : std::vector<protocol::Message>{protocol::AuthResult{0},
             protocol::PeerStatus{1, 1}, protocol::ControlState{1, 1, 1}}) {
        Fixture f; f.start(); f.input(message); f.failed(NetworkFailure::Protocol);
    }
    { Fixture f; f.start(); f.input(join({challenge(), protocol::AuthResult{0}}));
      f.failed(NetworkFailure::Protocol); check(f.drain().empty(), "early OK cannot bypass response TX"); }
    { Fixture f; f.start(); f.response(); f.input(protocol::AuthResult{5}); f.failed(NetworkFailure::Protocol); }
    { Fixture f; f.start(); f.response(); f.input(challenge()); f.failed(NetworkFailure::Protocol); }
    for (const auto& message : std::vector<protocol::Message>{protocol::PeerStatus{2, 0},
             protocol::PeerStatus{1, 5}, protocol::AuthResult{0}, challenge(),
             protocol::AuthResponse{}, protocol::Telemetry{}, protocol::VehicleStatus{},
             protocol::ControlReceived{}, protocol::UnstopResult{}, protocol::ErrorMessage{0, 0},
             protocol::ErrorMessage{8, 255}, protocol::ErrorMessage{5, 255}}) {
        Fixture f; f.auth(); f.input(message); f.failed(NetworkFailure::Protocol);
    }
    for (const bool preauth : {false, true}) {
        for (const auto& message : std::vector<protocol::Message>{protocol::ControlState{1, 1, 1},
                 protocol::Stop{1, 1}, protocol::Stop{0, 2}, protocol::Unstop{1}}) {
            Fixture f;
            if (preauth) f.start(); else f.auth();
            f.input(join({message, protocol::PeerStatus{1, 1}}));
            f.failed(preauth ? NetworkFailure::Protocol : NetworkFailure::UnsupportedApplication);
            check(f.drain().empty() && f.observer.count(NetworkEventKind::PeerStatus) == 0,
                  "unsupported traffic closes before later coalesced dispatch, no fabricated TX");
        }
    }
}

void framing_eof_and_fatal_io() {
    for (unsigned kind = 0; kind < 7; ++kind) {
        Fixture f; f.start(); auto bytes = encode(challenge());
        if (kind == 0) bytes[0] = 'X';
        if (kind == 1) bytes[4] = 1;
        if (kind == 2) bytes[4] = 2;
        if (kind == 3) { bytes[6] = 1; bytes[7] = 1; }
        if (kind == 4) bytes[5] = 255;
        if (kind == 5) { bytes[7] = 31; bytes.resize(39); }
        if (kind == 6) { bytes[7] = 33; bytes.push_back(0); }
        f.input(bytes); f.failed(kind < 4 ? NetworkFailure::Framing : NetworkFailure::Protocol);
    }
    for (std::size_t split = 0; split < 40; ++split) {
        Fixture f; f.start(); auto bytes = encode(challenge()); bytes.resize(split);
        if (!bytes.empty()) f.input(bytes);
        check(::shutdown(f.peer.get(), SHUT_WR) == 0, "fixture half-close");
        ready = POLLIN; f.network->poll_once(0); ready.reset();
        f.failed(split == 0 ? NetworkFailure::Eof : NetworkFailure::TruncatedEof);
    }
    for (int error : {ECONNRESET, EIO}) {
        Fixture f; f.start(); recv_script = {-error}; ready = POLLIN; f.network->poll_once(0);
        f.failed(NetworkFailure::Socket);
    }
    for (int error : {EPIPE, ECONNRESET, EIO, 0}) {
        Fixture f; f.start(); f.input(challenge()); send_script = {error == 0 ? 0 : -error};
        f.flush(); f.failed(NetworkFailure::Socket);
    }
    for (short event : {POLLERR, POLLHUP, POLLNVAL}) {
        Fixture f; f.auth();
        const auto bytes = encode(protocol::PeerStatus{1, 1});
        check(__real_send(f.peer.get(), bytes.data(), bytes.size(), MSG_NOSIGNAL) > 0, "buffered peer");
        ready = static_cast<short>(event | POLLIN); f.network->poll_once(0);
        f.failed(NetworkFailure::Socket);
        check(f.observer.count(NetworkEventKind::PeerStatus) == 0, "loss before buffered dispatch");
    }
    { Fixture f; f.start(); f.input(challenge());
      struct sigaction action{}, old{}; action.sa_handler = SIG_DFL; sigemptyset(&action.sa_mask);
      check(::sigaction(SIGPIPE, &action, &old) == 0, "default SIGPIPE");
      check(::shutdown(agent_fd, SHUT_WR) == 0, "force real EPIPE");
      real_send = true;
      f.flush(); check(::sigaction(SIGPIPE, &old, nullptr) == 0, "restore SIGPIPE");
      f.failed(NetworkFailure::Socket); }
}

void partial_io_and_budgets() {
    Fixture f; f.start();
    for (int error : {EAGAIN, EINTR}) {
        receives = 0; recv_script = {-error, -error, -error, -error}; ready = POLLIN;
        f.network->poll_once(0); ready.reset(); recv_script.clear();
        check(receives == (error == EINTR ? 4U : 1U), "bounded transient recv attempts");
        check(f.network->phase() == NetworkPhase::WaitChallenge, "transient recv preserves session");
    }
    f.input(challenge()); sends = 0;
    send_script = {1, -EINTR, 2, -EAGAIN}; f.flush();
    check(sends == 4, "4 TX calls max"); const auto prefix = f.drain();
    check(prefix.size() == 3 && f.observer.count(NetworkEventKind::ResponseSent) == 0,
          "partial AUTH_RESPONSE retained");
    send_script = {-EINTR, -EINTR, -EINTR, -EINTR}; sends = 0; f.flush();
    check(sends == 4 && f.drain().empty(), "EINTR bounded without progress");
    send_script.clear(); f.flush(); const auto rest = f.drain();
    check(rest.size() == 69 && f.observer.count(NetworkEventKind::ResponseSent) == 1,
          "response completes exactly once after partial TX");
    Bytes actual = prefix; actual.insert(actual.end(), rest.begin(), rest.end());
    protocol::FrameParser parser;
    unsigned frames = 0;
    check(parser.feed(actual.data(), actual.size(), [&](protocol::RawFrame&& frame) {
        check(frame.message_type == 2 && frame.payload.size() == 64, "partial stream no splice"); ++frames;
    }).status == protocol::ParseStatus::Ok && frames == 1, "complete partial stream");
    f.input(protocol::AuthResult{0});
    ready = 0; f.network->poll_once(321);
    check(last_interest == POLLIN && last_timeout == 321, "idle no writable spin"); ready.reset();
    Bytes flood;
    for (unsigned i = 0; i < 500; ++i) {
        const auto item = encode(protocol::PeerStatus{0, 0}); flood.insert(flood.end(), item.begin(), item.end());
    }
    injected_rx.insert(injected_rx.end(), flood.begin(), flood.end());
    receives = 0; ready = POLLIN; f.network->poll_once(0); ready.reset();
    check(receives == 4 && f.observer.count(NetworkEventKind::PeerStatus) <= 409,
          "flood bounded by four 1024-byte recv calls");
}

void deadlines_and_connect_failures() {
    { Fixture f; immediate_connect = true;
      check(f.network->connect() && f.network->phase() == NetworkPhase::WaitChallenge,
            "immediate successful connect path"); }
    for (int elapsed : {4999, 5000, 5001}) {
        Fixture f; pending_connect = true; check(f.network->connect(), "forced EINPROGRESS");
        const auto start = now;
        ready = 0;
        // Verify nearest deadline without sleeping; poll wrapper advances no time.
        f.network->poll_once(20000); check(last_timeout == 5000, "connect poll deadline");
        now = start + std::chrono::milliseconds(elapsed); f.network->poll_once(0);
        if (elapsed < 5000) check(f.network->phase() == NetworkPhase::Connecting, "connect deadline -1");
        else f.failed(NetworkFailure::ConnectTimeout);
    }
    for (int elapsed : {6999, 7000, 7001}) {
        Fixture f; f.start(); const auto start = now;
        now = start + std::chrono::milliseconds(elapsed);
        ready = 0; f.network->poll_once(0);
        if (elapsed < 7000) check(f.network->phase() == NetworkPhase::WaitChallenge, "auth deadline -1");
        else f.failed(NetworkFailure::AuthTimeout);
    }
    for (bool late : {false, true}) {
        Fixture f; f.start(); f.response();
        now += late ? 7000ms : 6999ms;
        f.input(protocol::AuthResult{0});
        if (late) f.failed(NetworkFailure::AuthTimeout);
        else check(f.network->authenticated(), "timely auth OK");
    }
    { Fixture f; pending_connect = true; f.network->connect(); ready = POLLOUT;
      so_error = ECONNREFUSED; f.network->poll_once(0);
      check(so_checks == 1, "SO_ERROR must be checked"); f.failed(NetworkFailure::Connect); }
    { Fixture f; pending_connect = true; f.network->connect(); ready = POLLOUT;
      getso_error = EIO; f.network->poll_once(0); f.failed(NetworkFailure::Connect); }
    { Fixture f; connect_error = ECONNREFUSED; check(!f.network->connect(), "immediate connect failure");
      f.failed(NetworkFailure::Connect); }
    { Fixture f; pending_connect = true; f.network->connect();
      poll_action = [] { now += 5000ms; }; ready = POLLOUT;
      f.network->poll_once(20000); check(so_checks == 0, "late readiness cannot rescue connect");
      f.failed(NetworkFailure::ConnectTimeout); }
    { Fixture f; pending_connect = true; f.network->connect();
      now += 4000ms; pending_connect = false; ready = POLLOUT;
      f.network->poll_once(0);
      // SO_ERROR=0 is injected for this unconnected test socket; auth origin is
      // successful readiness at t+4000, NOT the original connect start.
      now += 6999ms; ready = 0; f.network->poll_once(20000);
      check(f.network->phase() == NetworkPhase::WaitChallenge && last_timeout == 1,
            "auth deadline starts at established TCP, nearest 1ms remaining");
      now += 1ms; f.network->poll_once(0); f.failed(NetworkFailure::AuthTimeout); }
    { Fixture f; f.start(); poll_error = EINTR; f.network->poll_once(100);
      check(f.network->phase() == NetworkPhase::WaitChallenge, "poll EINTR preserves session");
      poll_action = [] { now += 7000ms; }; f.network->poll_once(100);
      f.failed(NetworkFailure::AuthTimeout); }
    { Fixture f; f.start(); poll_error = EIO; f.network->poll_once(0); f.failed(NetworkFailure::Poll); }
    // Deadline checked between callbacks from one coalesced chunk, not just before recv.
    { Fixture f; f.start(); f.response();
      recv_action = [] { now += 7000ms; };
      f.input(join({protocol::AuthResult{0}, protocol::PeerStatus{1, 1}}));
      f.failed(NetworkFailure::AuthTimeout);
      check(f.observer.count(NetworkEventKind::Authenticated) == 0, "late chunk never authenticates"); }
    for (bool progress : {false, true}) {
        Fixture f; f.start(); f.input(challenge());
        send_script = {1, -EAGAIN}; f.flush(); const auto start = now;
        now = start + 999ms; send_script = {-EAGAIN}; f.flush();
        check(f.network->phase() == NetworkPhase::WaitAuthResult, "stall deadline -1");
        if (progress) { send_script = {1, -EAGAIN}; f.flush(); }
        now = start + 1000ms; send_script = {-EAGAIN}; f.flush();
        if (!progress) f.failed(NetworkFailure::TxStall);
        else {
            check(f.network->phase() == NetworkPhase::WaitAuthResult, "progress resets not absolute age");
            now = start + 1999ms; f.network->poll_once(0); f.failed(NetworkFailure::TxStall);
        }
    }
}

unsigned fd_count() {
    DIR* directory = ::opendir("/proc/self/fd"); check(directory != nullptr, "fd inventory");
    unsigned count = 0;
    while (auto* entry = ::readdir(directory)) if (entry->d_name[0] != '.') ++count;
    ::closedir(directory); return count;
}
void cleanup_reconnect_resources() {
    const auto baseline = fd_count();
    for (unsigned round = 0; round < 64; ++round) {
        Fixture f; f.start();
        // Retire with unsent/partial AUTH_RESPONSE and buffered next RX header.
        auto bytes = encode(challenge());
        bytes.insert(bytes.end(), {'V', 'C', 'T'});
        f.input(bytes); send_script = {1, -EAGAIN}; f.flush();
        check(f.drain().size() == 1, "partial old TX prefix");
        const auto old = f.network->incarnation();
        const auto retired_fd = agent_fd;
        f.network->disconnect(); f.failed(NetworkFailure::Requested); f.peer.reset();
        send_script.clear(); f.start();
        check(f.network->incarnation() == old + 1, "fresh connection incarnation");
        // An idle new connection must not flush the old remaining 71 bytes.
        f.flush(); check(f.drain().empty(), "no stale TX replay");
        check(agent_fd == retired_fd, "fixture exercises actual fd number reuse");
        f.input(challenge(round + 1)); f.flush();
        const auto response = f.drain(); check(response.size() == 72, "new RX parser has no stale prefix");
        f.input(join({protocol::AuthResult{0}, protocol::PeerStatus{1, 1}}));
        check(f.observer.events.back().connection == old + 1 &&
              f.observer.events.back().peer_lifecycle == 1, "new scoped peer lifecycle");
    }
    check(fd_count() == baseline, "no FD growth after 128 connections/destruction");
    std::cout << "RESOURCE /proc/self/fd baseline=" << baseline << " after=" << fd_count()
              << " cycles=64 connections=128 (real fd reuse)\n";
}
} // namespace

extern "C" AgentNetwork::Clock::time_point fake_clock_now()
    asm("__wrap__ZNSt6chrono3_V212steady_clock3nowEv");
extern "C" AgentNetwork::Clock::time_point fake_clock_now() { return now; }
extern "C" int __wrap_connect(int fd, const sockaddr* address, socklen_t length) {
    agent_fd = fd;
    if (connect_error) { errno = connect_error; return -1; }
    if (pending_connect) { errno = EINPROGRESS; return -1; }
    const auto result = __real_connect(fd, address, length);
    return immediate_connect ? 0 : result;
}
extern "C" int __wrap_getsockopt(int fd, int level, int option, void* value, socklen_t* length) {
    if (fd == agent_fd && level == SOL_SOCKET && option == SO_ERROR) {
        ++so_checks;
        if (getso_error) { errno = getso_error; return -1; }
        if (so_error) { *static_cast<int*>(value) = so_error; return 0; }
    }
    return __real_getsockopt(fd, level, option, value, length);
}
extern "C" int __wrap_poll(pollfd* fds, nfds_t count, int timeout) {
    if (count == 0 && fds == nullptr) {
        ++polls; last_timeout = timeout;
        if (poll_action) poll_action();
        if (poll_error) { errno = poll_error; return -1; }
        return 0; // runtime disconnected/shutdown waits, no real-time sleep
    }
    ++polls; check(count == 1 && fds[0].fd == agent_fd, "Agent poll ownership");
    last_interest = fds[0].events; last_timeout = timeout;
    if (poll_action) poll_action();
    if (poll_error) { errno = poll_error; return -1; }
    if (ready) { fds[0].revents = *ready; return *ready ? 1 : 0; }
    return __real_poll(fds, count, 0);
}
extern "C" ssize_t __wrap_send(int fd, const void* buffer, size_t length, int flags) {
    if (fd == agent_fd) {
        ++sends; check((flags & MSG_NOSIGNAL) && (flags & MSG_DONTWAIT), "SIGPIPE-safe nonblocking send");
        if (!send_script.empty()) {
            const int action = send_script.front(); send_script.pop_front();
            if (action < 0) { errno = -action; return -1; }
            if (action == 0) return 0;
            length = std::min(length, static_cast<std::size_t>(action));
        }
        if (!real_send) {
            const auto* bytes = static_cast<const std::uint8_t*>(buffer);
            captured_tx.insert(captured_tx.end(), bytes, bytes + length);
            return static_cast<ssize_t>(length);
        }
    }
    return __real_send(fd, buffer, length, flags);
}
extern "C" ssize_t __wrap_recv(int fd, void* buffer, size_t capacity, int flags) {
    if (fd == agent_fd) {
        ++receives; check(capacity <= 1024 && (flags & MSG_DONTWAIT), "bounded nonblocking RX");
        if (recv_action) { const auto action = std::move(recv_action); recv_action = {}; action(); }
        if (!recv_script.empty()) {
            const int action = recv_script.front(); recv_script.pop_front();
            if (action < 0) { errno = -action; return -1; }
            if (action == 0) return 0;
            capacity = std::min(capacity, static_cast<std::size_t>(action));
        }
        if (!injected_rx.empty()) {
            const auto count = std::min(capacity, injected_rx.size());
            auto* out = static_cast<std::uint8_t*>(buffer);
            for (std::size_t i = 0; i < count; ++i) {
                out[i] = injected_rx.front(); injected_rx.pop_front();
            }
            return static_cast<ssize_t>(count);
        }
    }
    return __real_recv(fd, buffer, capacity, flags);
}

int main() {
    try {
        for (const auto& test : std::vector<std::pair<const char*, std::function<void()>>>{
                 {"config/PSK/ID validation before connect", config_validation},
                 {"canonical HMAC, all splits, coalescing and peer boundaries", canonical_hmac_and_splits},
                 {"auth rejection/order/enums and fail-closed application boundary", ordering_and_rejection},
                 {"malformed framing, EOF, fatal I/O, default SIGPIPE", framing_eof_and_fatal_io},
                 {"partial TX, EAGAIN/EINTR, bounded RX/TX, idle poll", partial_io_and_budgets},
                 {"fake-clock connect/auth/stall deadlines, SO_ERROR and poll failures", deadlines_and_connect_failures},
                 {"session retirement, fd reuse, no stale RX/TX, FD inventory", cleanup_reconnect_resources}}) {
            test.second(); std::cout << "PASS I-03A deterministic: " << test.first << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL I-03A deterministic: " << error.what() << '\n'; return 1;
    }
}
