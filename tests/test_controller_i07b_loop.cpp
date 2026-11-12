// Actual Controller main with linker-only fake clock/syscalls; no sleep/TCP.
// Compile with --wrap=poll,read,recv,send,connect,getsockopt,
// _ZNSt6chrono3_V212steady_clock3nowEv (see I07B handoff).
#define main controller_main
#include "src/controller/main.cpp"
#undef main

#include <cassert>
#include <deque>

#ifdef NDEBUG
#error Timing tests require assertions
#endif

namespace fixture {
using Clock = std::chrono::steady_clock;
using Bytes = std::vector<std::uint8_t>;
struct Event { int ms; bool input; Bytes bytes; };
std::deque<Event> events;
Clock::time_point now{};
Bytes rx;
std::vector<int> controls;
unsigned polls = 0;
bool late = false, injected = false, blocked = false;
int ms() { return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count()); }
void at(int t) { now = Clock::time_point{} + std::chrono::milliseconds(t); }
Bytes wire(const vctl::protocol::Message& m) {
    return std::get<Bytes>(vctl::protocol::encode_frame(m));
}
void input(int t, const std::string& s) { events.push_back({t, true, Bytes(s.begin(), s.end())}); }
void socket(int t, const vctl::protocol::Message& m) { events.push_back({t, false, wire(m)}); }
}

extern "C" std::chrono::steady_clock::time_point __wrap__ZNSt6chrono3_V212steady_clock3nowEv() {
    return fixture::now;
}
extern "C" int __wrap_connect(int, const sockaddr*, socklen_t) { errno = EINPROGRESS; return -1; }
extern "C" int __wrap_getsockopt(int, int, int, void* value, socklen_t*) {
    *static_cast<int*>(value) = 0; return 0;
}
extern "C" int __wrap_poll(pollfd* fds, nfds_t count, int timeout) {
    using namespace fixture;
    assert(count == 2 && ++polls < 1000 && timeout >= 0 && timeout <= 25);
    for (nfds_t i = 0; i < count; ++i) fds[i].revents = 0;
    if (fds[1].events & POLLOUT) {
        if (!blocked || controls.empty() || ms() >= 222) {
            fds[1].revents = POLLOUT; return 1;
        }
    }
    assert(!events.empty());
    const int end = ms() + timeout;
    if (events.front().ms <= end) {
        at(events.front().ms);
        const auto e = events.front(); events.pop_front(); rx = e.bytes;
        fds[e.input ? 0 : 1].revents = POLLIN;
        return 1;
    }
    assert(timeout > 0); // A no-work pass must wait, not spin on an expired tick.
    if (late && !injected && end >= 50) { at(187); injected = true; }
    else at(end);
    return 0;
}
extern "C" ssize_t __wrap_read(int fd, void* buffer, size_t capacity) {
    assert(fd == STDIN_FILENO && fixture::rx.size() <= capacity);
    const auto n = fixture::rx.size(); std::memcpy(buffer, fixture::rx.data(), n);
    fixture::rx.clear(); return static_cast<ssize_t>(n);
}
extern "C" ssize_t __wrap_recv(int, void* buffer, size_t capacity, int) {
    assert(fixture::rx.size() <= capacity);
    const auto n = fixture::rx.size(); std::memcpy(buffer, fixture::rx.data(), n);
    fixture::rx.clear(); return static_cast<ssize_t>(n);
}
extern "C" ssize_t __wrap_send(int, const void* buffer, size_t size, int) {
    const auto* data = static_cast<const std::uint8_t*>(buffer);
    assert(size >= 8);
    if (data[5] == 5) {
        if (fixture::blocked && !fixture::controls.empty() && fixture::ms() < 222) {
            errno = EAGAIN; return -1;
        }
        fixture::controls.push_back(fixture::ms());
    }
    return static_cast<ssize_t>(size);
}

int main(int argc, char** argv) {
    using namespace fixture;
    const std::string mode = argc > 1 ? argv[1] : "normal";
    late = mode == "late"; blocked = mode == "blocked";
    const bool idle = mode == "idle";
    socket(0, vctl::protocol::AuthChallenge{});
    socket(0, vctl::protocol::AuthResult{0});
    socket(0, vctl::protocol::PeerStatus{1, 1});
    if (!idle) {
        input(0, "unstop\n");
        socket(0, vctl::protocol::UnstopResult{1, 0});
        input(0, "set 40 10\n");
        if (!late) {
            socket(37, vctl::protocol::Telemetry{});
            input(137, "\n");
            socket(237, vctl::protocol::Telemetry{});
            input(337, "\n");
        }
    }
    input(401, "quit\n");
    // Publicly labeled all-zero test-only key; no actual server or auth claim.
    assert(::setenv("VCTL_PSK_HEX", std::string(64, '0').c_str(), 1) == 0);
    char prog[] = "controller-loop-fixture", id[] = "--id", name[] = "mock";
    char* args[] = {prog, id, name, nullptr};
    assert(controller_main(3, args) == 0);
    std::cout << "fixture " << mode << " control send times (fake monotonic ms):";
    for (int t : controls) std::cout << ' ' << t;
    std::cout << "; polls=" << polls << '\n';
    if (mode == "diagnose") {
        assert(controls.size() >= 2 && controls.front() == 62);
        std::cout << "BASELINE DEFECT REPRODUCED: unrelated RX at37 defers deadline50 to62\n";
    } else if (idle) {
        assert(controls.empty() && polls < 30);
    } else if (late) {
        assert((controls == std::vector<int>{187, 200, 250, 300, 350, 400}));
    } else if (blocked) {
        // This fake checks resumed writability on the next poll entry: the
        // 200->225 timeout precedes the scripted RX at237. Not a latency bound.
        assert((controls == std::vector<int>{50, 225, 250, 300, 350, 400}));
    } else {
        assert((controls == std::vector<int>{50, 100, 150, 200, 250, 300, 350, 400}));
    }
    std::cout << "I07B actual-loop deterministic " << mode << " PASS\n";
}
