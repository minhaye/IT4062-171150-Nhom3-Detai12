// PhysicalBackend against a scripted fake bridge over REAL loopback TCP (no Bluetooth, no vehicle).
// This is the backend/interface level (P02, P03, P05, P06, P07 and the backend half of P08/P09). It does not
// run the real Agent; see test_physical_agent.cpp for AgentApplication integration.
#include "backends/physical_backend.hpp"

#include <arpa/inet.h>
#include <array>
#include <cstdlib>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "fake_physical_bridge.hpp"
using namespace vctl::backend;
using namespace std::chrono_literals;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { ++failures; std::cerr << "FAIL: " << what << "\n"; }
}
#define CHECK(cond) check((cond), #cond)


using fakebridge::FakeBridge;

struct Fx {
    FakeBridge bridge;
    PhysicalConfig cfg;
    std::unique_ptr<PhysicalBackend> b;
    std::vector<Event> ev;

    explicit Fx(std::function<void(PhysicalConfig&)> tweak = {}, bool listen = true) {
        cfg.port = bridge.port; cfg.reconnect_delay = 50ms; cfg.connect_timeout = 1000ms;
        if (tweak) tweak(cfg);
        if (listen) bridge.open();
        b = std::make_unique<PhysicalBackend>(cfg);
    }
    bool run(std::chrono::milliseconds max, const std::function<bool()>& done) {
        const auto end = Clock::now() + max;
        while (true) {
            const auto now = Clock::now();
            bridge.service(now);
            b->service(now);
            while (auto e = b->take_event()) ev.push_back(*e);
            if (done && done()) return true;
            if (now >= end) return false;
            std::this_thread::sleep_for(500us);
        }
    }
    template <class T> int count() const {
        int n = 0; for (const auto& e : ev) n += std::holds_alternative<T>(e); return n;
    }
    template <class T> std::vector<T> all() const {
        std::vector<T> out; for (const auto& e : ev) if (const auto* p = std::get_if<T>(&e)) out.push_back(*p); return out;
    }
    bool begin() { b->initialize(Clock::now()); b->request_safe({1, SafeCause::Startup}, Clock::now()); return true; }
    bool boot() { begin(); return run(3000ms, [&] { return count<Ready>() >= 1; }); }
    int ops(std::uint8_t op, int session = 0) const {
        int n = 0; for (const auto& r : bridge.log) n += r.op == op && (session == 0 || r.session == session); return n;
    }
    void submit(std::uint32_t seq, std::int16_t t, std::int16_t s, std::uint64_t epoch = 7) {
        CHECK(b->submit_control({seq, t, s, epoch}, Clock::now()) == SubmitResult::Queued);
    }
    bool log_has(std::uint8_t op) const { return ops(op) > 0; }
};

const Snapshot& neutral_ok(const Snapshot& s, std::uint64_t fence) {
    CHECK(s.ready && !s.faulted && s.applied_known && !s.safe_pending && !s.active_control &&
          s.throttle == 0 && s.steering == 0 && s.last_safe_request_id == fence);
    return s;
}

void test_mixing() {
    const auto m = [](int t, int s) { return PhysicalBackend::mix(t, s); };
    CHECK(m(70, 0).left == 178 && m(70, 0).right == 178);        // forward
    CHECK(m(-70, 0).left == -178 && m(-70, 0).right == -178);    // reverse
    CHECK(m(0, -70).left == -178 && m(0, -70).right == 178);     // left
    CHECK(m(0, 70).left == 178 && m(0, 70).right == -178);       // right
    CHECK(m(0, 0).left == 0 && m(0, 0).right == 0);
    CHECK(m(100, 0).left == 255 && m(30, 0).left == 76);         // 76.5 ties toward zero
    CHECK(m(50, 0).left == 127 && m(-50, 0).left == -127);       // 127.5 ties toward zero, symmetric
    CHECK(m(1, 0).left == 3);                                    // 2.55 rounds to nearest
    CHECK(m(100, 100).left == 255 && m(100, 100).right == 0);    // saturation: L=200->100, R=0
    CHECK(m(-100, 100).left == 0 && m(-100, 100).right == -255);
    bool ok = true;
    for (int t = -100; t <= 100; ++t) for (int s = -100; s <= 100; ++s) {
        const auto a = m(t, s), n = m(-t, -s);
        ok = ok && a.left >= -255 && a.left <= 255 && a.right >= -255 && a.right <= 255 &&
             n.left == -a.left && n.right == -a.right;
    }
    CHECK(ok);
    std::cout << "PASS P02 mixing: signs, saturation, symmetric rounding, full range\n";
}

void test_startup_and_basic() {
    Fx f;
    CHECK(f.b->snapshot().applied_known == false && !f.b->snapshot().ready);   // zero defaults are not truth
    CHECK(f.boot());
    CHECK(f.count<SafeApplied>() == 1 && f.all<SafeApplied>()[0].request_id == 1 && f.count<Ready>() == 1);
    CHECK(f.count<Fault>() == 0 && !f.b->bridge_is_mock());
    neutral_ok(f.b->snapshot(), 1);
    CHECK(f.ops(3) == 1 && f.bridge.log.size() == 1);            // only the confirming STOP: no ARM/DRIVE at startup
    CHECK(!f.b->next_deadline());                                 // quiescent, no idle polling
    f.submit(5, 70, 0, 3);
    CHECK(f.run(2000ms, [&] { return f.count<Accepted>() == 1; }));
    const auto a = f.all<Accepted>()[0];
    CHECK(a.token.sequence == 5 && a.token.epoch == 3 && a.throttle == 70 && a.steering == 0);
    const auto s = f.b->snapshot();
    CHECK(s.ready && s.applied_known && !s.safe_pending && s.active_control && s.active_control->sequence == 5 &&
          s.active_control->epoch == 3 && s.throttle == 70 && s.steering == 0);
    CHECK(f.ops(1) == 1 && f.ops(2) == 1);                       // first command after SAFE: ARM then DRIVE
    CHECK(f.bridge.log[1].op == 1 && f.bridge.log[1].left == 0 && f.bridge.log[1].right == 0);   // ARM never moves
    CHECK(f.bridge.log[2].op == 2 && f.bridge.log[2].left == 178 && f.bridge.log[2].right == 178);
    f.submit(6, 0, -70, 3);
    CHECK(f.run(2000ms, [&] { return f.count<Accepted>() == 2; }));
    CHECK(f.ops(1) == 1 && f.ops(2) == 2);                       // already armed: no second ARM
    CHECK(f.bridge.log[3].left == -178 && f.bridge.log[3].right == 178);
    for (std::size_t i = 0; i < f.bridge.log.size(); ++i) CHECK(f.bridge.log[i].id == i + 1);   // ids 1.. strictly
    CHECK(f.count<Fault>() == 0);
    std::cout << "PASS P07 startup SAFE+Ready, exact Accepted token/axes, ARM only first, exact duties, ids\n";
}

void test_validation() {
    Fx f;
    CHECK(f.b->submit_control({1, 10, 0, 1}, Clock::now()) == SubmitResult::NotReady);   // before initialize
    CHECK(f.boot());
    CHECK(f.b->submit_control({0, 10, 0, 1}, Clock::now()) == SubmitResult::InvalidCommand);
    CHECK(f.b->submit_control({1, 10, 0, 0}, Clock::now()) == SubmitResult::InvalidCommand);
    CHECK(f.b->submit_control({1, 101, 0, 1}, Clock::now()) == SubmitResult::InvalidCommand);
    CHECK(f.b->submit_control({1, 0, -101, 1}, Clock::now()) == SubmitResult::InvalidCommand);
    f.b->request_safe({2, SafeCause::Stop}, Clock::now());
    CHECK(f.b->submit_control({1, 10, 0, 1}, Clock::now()) == SubmitResult::NotReady);   // SAFE pending
    CHECK(f.ops(2) == 0);
    std::cout << "PASS P07 submit validation and NotReady while SAFE pending\n";
}

void test_ack_delays() {
    for (int delay : {70, 90, 140, 160}) {
        Fx f([](PhysicalConfig&) {});
        f.bridge.delay = std::chrono::milliseconds(delay);
        CHECK(f.boot());
        f.submit(1, 70, 0);
        const auto t0 = Clock::now();
        CHECK(f.run(3000ms, [&] { return f.count<Accepted>() == 1; }));
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        CHECK(took >= 2 * delay - 5 && took < 2 * delay + 150);   // ARM + DRIVE are serial, no pipelining
        CHECK(f.count<Fault>() == 0);
    }
    std::cout << "PASS P05 serial ARM+DRIVE accepted for ACK delays 70/90/140/160 ms (no fault)\n";
    Fx slow_arm([](PhysicalConfig&) {});
    CHECK(slow_arm.boot());
    slow_arm.bridge.delay = 280ms;
    slow_arm.submit(1, 70, 0);
    CHECK(slow_arm.run(1500ms, [&] { return slow_arm.count<Fault>() == 1; }));
    CHECK(slow_arm.all<Fault>()[0].code == FaultCode::AcceptanceTimeout);
    CHECK(slow_arm.ops(1) == 1 && slow_arm.ops(2) == 0 && slow_arm.count<Accepted>() == 0);
    slow_arm.b->request_safe({2, SafeCause::BackendFault}, Clock::now());
    CHECK(slow_arm.run(1500ms, [&] { return slow_arm.count<Recovered>() == 1; }));
    CHECK(slow_arm.ops(2) == 0 && slow_arm.b->snapshot().last_safe_request_id == 2);
    std::cout << "PASS P05 slow ARM cannot issue aged DRIVE, even with a successful ARM ACK\n";
}

void test_timeout_then_recovery_no_replay() {
    int pipe_fds[2]{-1, -1};
    const int saved_err = ::dup(STDERR_FILENO);
    CHECK(::pipe(pipe_fds) == 0 && saved_err >= 0);
    if (pipe_fds[1] >= 0) ::dup2(pipe_fds[1], STDERR_FILENO);
    vctl::DiagnosticOutput diag(true);
    if (saved_err >= 0) { ::dup2(saved_err, STDERR_FILENO); ::close(saved_err); }
    if (pipe_fds[1] >= 0) ::close(pipe_fds[1]);

    Fx f([&](PhysicalConfig& c) { c.exchange_timeout = 200ms; c.diagnostics = &diag; });
    CHECK(f.boot());
    f.bridge.silent_drive = true;
    f.submit(9, 40, 0);
    CHECK(f.run(2000ms, [&] { return f.count<Fault>() == 1; }));
    CHECK(f.all<Fault>()[0].code == FaultCode::AcceptanceTimeout && f.count<Accepted>() == 0);
    std::string diag_text;
    if (pipe_fds[0] >= 0) {
        char buf[1024]{};
        const int fl = ::fcntl(pipe_fds[0], F_GETFL, 0);
        if (fl >= 0) ::fcntl(pipe_fds[0], F_SETFL, fl | O_NONBLOCK);
        const ssize_t n = ::read(pipe_fds[0], buf, sizeof(buf) - 1);
        if (n > 0) diag_text.assign(buf, static_cast<std::size_t>(n));
        ::close(pipe_fds[0]);
    }
    CHECK(diag_text.find("[physical] runtime exchange timeout op=2 id=") != std::string::npos);
    CHECK(diag_text.find("elapsed_ms=") != std::string::npos);
    CHECK(diag_text.find("tx_rem=0 rx_len=0 poll_in=0 poll_err=0") != std::string::npos);
    auto s = f.b->snapshot();
    CHECK(s.faulted && !s.ready && !s.applied_known && !s.active_control && s.throttle == 0);
    CHECK(f.run(500ms, [&] { return f.bridge.eof_seen; }));      // link closed; bridge will best-effort STOP
    f.bridge.silent_drive = false;
    f.b->request_safe({2, SafeCause::BackendFault}, Clock::now());
    CHECK(f.run(3000ms, [&] { return f.count<Recovered>() == 1; }));
    CHECK(f.count<Fault>() == 1 && f.all<SafeApplied>().back().request_id == 2);
    neutral_ok(f.b->snapshot(), 2);
    CHECK(f.bridge.sessions == 2 && f.ops(1, 2) == 0 && f.ops(2, 2) == 0 && f.ops(3, 2) == 1);   // no ARM, no replay
    f.run(300ms, nullptr);
    CHECK(f.ops(2, 2) == 0);
    std::cout << "PASS P05/P09 lost ACK -> AcceptanceTimeout fault, reconnect, real STOP fence, Recovered, no replay\n";
}

void test_safe_during_inflight() {
    {   // SAFE while DRIVE is on the wire: no Accepted may ever follow, STOP only after the reply
        Fx f; f.bridge.delay = 100ms;
        CHECK(f.boot());
        f.submit(3, 60, 0);
        CHECK(f.run(2000ms, [&] { return f.log_has(2); }));
        const auto drive_at = f.bridge.log.back().at;
        f.b->request_safe({2, SafeCause::Stop}, Clock::now());
        auto s = f.b->snapshot();
        CHECK(s.safe_pending && !s.applied_known && !s.active_control && s.throttle == 0 && s.steering == 0);
        CHECK(f.run(3000ms, [&] { return f.count<SafeApplied>() == 2; }));
        CHECK(f.count<Accepted>() == 0 && f.count<Fault>() == 0);
        CHECK(f.bridge.log.back().op == 3 && f.bridge.log.back().at - drive_at >= 95ms);   // single outstanding
        neutral_ok(f.b->snapshot(), 2);
        f.run(300ms, nullptr);
        CHECK(f.count<Accepted>() == 0 && f.ops(2) == 1);
    }
    {   // SAFE while ARM is on the wire: DRIVE is never sent
        Fx f; f.bridge.delay = 100ms;
        CHECK(f.boot());
        f.submit(3, 60, 0);
        CHECK(f.run(2000ms, [&] { return f.log_has(1); }));
        f.b->request_safe({2, SafeCause::Stop}, Clock::now());
        CHECK(f.run(3000ms, [&] { return f.count<SafeApplied>() == 2; }));
        CHECK(f.ops(2) == 0 && f.count<Accepted>() == 0 && f.bridge.log.back().op == 3);
        neutral_ok(f.b->snapshot(), 2);
    }
    {   // repeated fences: only the latest can confirm; an obsolete id is ignored
        Fx f; f.bridge.delay = 80ms;
        CHECK(f.boot());
        f.b->request_safe({2, SafeCause::Stop}, Clock::now());
        CHECK(f.run(1000ms, [&] { return f.ops(3) == 2; }));
        f.b->request_safe({3, SafeCause::Stop}, Clock::now());
        f.b->request_safe({2, SafeCause::Stop}, Clock::now());     // obsolete duplicate
        CHECK(f.run(3000ms, [&] { return f.count<SafeApplied>() >= 2; }));
        f.run(400ms, nullptr);
        const auto safes = f.all<SafeApplied>();
        CHECK(safes.size() == 2 && safes[0].request_id == 1 && safes[1].request_id == 3);
        neutral_ok(f.b->snapshot(), 3);
    }
    std::cout << "PASS P06 STOP/SAFE during ARM or DRIVE: no stale Accepted/DRIVE, latest fence only\n";
}

void test_latest_only() {
    Fx f; f.bridge.delay = 60ms;
    CHECK(f.boot());
    f.submit(10, 20, 0); f.submit(11, 30, 0);                       // A superseded before ARM completes
    CHECK(f.run(3000ms, [&] { return f.count<Accepted>() == 1; }));
    CHECK(f.all<Accepted>()[0].token.sequence == 11 && f.bridge.log.back().left == 76);   // 30 -> 76.5, tie toward zero
    f.submit(12, 40, 0);
    CHECK(f.run(2000ms, [&] { return f.ops(2) == 2; }));            // DRIVE(12) on the wire
    f.submit(13, 50, 0); f.submit(14, 60, 0);                       // 13 superseded while 12 is in flight
    CHECK(f.run(3000ms, [&] { return f.count<Accepted>() == 3; }));
    const auto acc = f.all<Accepted>();
    CHECK(acc[1].token.sequence == 12 && acc[2].token.sequence == 14 && acc[2].throttle == 60);
    CHECK(f.ops(2) == 3 && f.count<Fault>() == 0);
    std::cout << "PASS P08 latest-only: superseded unsent commands never reach the device or emit Accepted\n";
}

void test_bad_replies() {
    struct Case { const char* name; std::function<void(FakeBridge&)> arm; FaultCode code; };
    const std::vector<Case> cases = {
        {"wrong id", [](FakeBridge& b) { b.wrong_id = true; }, FaultCode::InconsistentAcceptance},
        {"duplicate reply", [](FakeBridge& b) { b.duplicate = true; }, FaultCode::InconsistentAcceptance},
        {"flipped armed", [](FakeBridge& b) { b.flip_armed = true; }, FaultCode::InconsistentAcceptance},
        {"OK with error", [](FakeBridge& b) { b.inconsistent_ok = true; }, FaultCode::InconsistentAcceptance},
        {"bad magic", [](FakeBridge& b) { b.bad_magic = true; }, FaultCode::DeviceFault},
        {"device error", [](FakeBridge& b) { b.reply_not_ok = true; }, FaultCode::DeviceFault},
    };
    for (const auto& c : cases) {
        Fx f;
        CHECK(f.boot());
        c.arm(f.bridge);
        f.submit(1, 70, 0);
        CHECK(f.run(2000ms, [&] { return f.count<Fault>() >= 1; }));
        if (f.count<Fault>()) CHECK(f.all<Fault>()[0].code == c.code);
        CHECK(f.count<Accepted>() == 0);
        const auto s = f.b->snapshot();
        CHECK(s.faulted && !s.ready && !s.applied_known && !s.active_control);
        if (failures) std::cerr << "  case: " << c.name << "\n";
    }
    {   // unsolicited idle-watchdog STATUS means device state is lost
        Fx f; CHECK(f.boot());
        f.bridge.send_status(8, false, true);
        CHECK(f.run(1000ms, [&] { return f.count<Fault>() == 1; }));
        CHECK(f.all<Fault>()[0].code == FaultCode::DeviceFault);
    }
    std::cout << "PASS P05 wrong/duplicate/rejected/malformed replies and watchdog status -> Fault, never Accepted\n";
}

void test_split_frames() {
    Fx f; f.bridge.split = true;                                    // one byte per service call, incl. STATUS
    CHECK(f.boot());
    f.submit(1, 70, 0);
    CHECK(f.run(5000ms, [&] { return f.count<Accepted>() == 1; }));
    CHECK(f.count<Fault>() == 0);
    std::cout << "PASS P03 frames split byte-by-byte are reassembled (STATUS and replies)\n";
}

void test_link_loss_and_reconnect() {
    Fx f;
    CHECK(f.boot());
    f.submit(1, 70, 0);
    CHECK(f.run(2000ms, [&] { return f.count<Accepted>() == 1; }));
    f.bridge.close_conn();
    CHECK(f.run(2000ms, [&] { return f.count<Fault>() == 1; }));
    CHECK(f.all<Fault>()[0].code == FaultCode::LinkLost);
    auto s = f.b->snapshot();
    CHECK(s.faulted && !s.ready && !s.applied_known && !s.active_control && s.throttle == 0);
    CHECK(f.b->submit_control({2, 10, 0, 7}, Clock::now()) == SubmitResult::Faulted);
    CHECK(f.run(2000ms, [&] { return f.bridge.sessions == 2; }));   // reconnects by itself
    f.run(300ms, nullptr);
    CHECK(f.ops(1, 2) == 0 && f.ops(2, 2) == 0 && f.ops(3, 2) == 0); // reconnect alone: no ARM, no replay, no STOP
    f.b->request_safe({2, SafeCause::TransportLost}, Clock::now());
    CHECK(f.run(3000ms, [&] { return f.count<Recovered>() == 1; }));
    neutral_ok(f.b->snapshot(), 2);
    f.submit(20, 10, 0);
    CHECK(f.run(3000ms, [&] { return f.count<Accepted>() == 2; }));
    CHECK(f.ops(3, 2) == 1 && f.ops(1, 2) == 1 && f.ops(2, 2) == 1);   // STOP fence, then a fresh ARM + the new DRIVE
    CHECK(f.bridge.log[f.bridge.log.size() - 1].left == 25);            // only the NEW command (10 -> 25.5, tie toward zero)
    CHECK(f.bridge.log[f.bridge.log.size() - 3].id == 1);               // ids restart per connection
    std::cout << "PASS P09 link loss -> LinkLost fault, reconnect without ARM/replay, fence, fresh ARM+DRIVE\n";
}

void test_bridge_not_up_yet() {
    Fx f([](PhysicalConfig&) {}, false);
    f.begin();
    CHECK(!f.run(400ms, nullptr));
    CHECK(f.ev.empty() && !f.b->snapshot().ready && !f.b->snapshot().faulted);   // silent retry before first ready
    f.bridge.open();
    CHECK(f.run(3000ms, [&] { return f.count<Ready>() == 1; }));
    CHECK(f.count<Fault>() == 0 && f.count<SafeApplied>() == 1);
    neutral_ok(f.b->snapshot(), 1);

    Fx g([](PhysicalConfig& c) { c.startup_timeout = 150ms; }, false);   // startup deadline, no initial STOP confirmation
    g.begin();
    g.run(500ms, nullptr);
    CHECK(g.count<Fault>() == 1 && g.all<Fault>()[0].code == FaultCode::SafeTimeout);
    g.bridge.open();
    CHECK(g.run(3000ms, [&] { return g.count<Recovered>() == 1; }));
    CHECK(g.count<Fault>() == 1 && g.count<SafeApplied>() == 1 && g.count<Ready>() == 0);
    neutral_ok(g.b->snapshot(), 1);
    CHECK(g.ops(1) == 0 && g.ops(2) == 0);
    std::cout << "PASS P09 bridge started late: silent retry, startup deadline fault, SafeApplied then Recovered\n";
}

void test_startup_status_late() {
    Fx f([](PhysicalConfig& c) {
        c.connect_timeout = 40ms;
        c.startup_timeout = 150ms;
    });
    f.bridge.delay = 300ms;
    f.begin();
    CHECK(!f.run(80ms, [&] { return f.count<Fault>() != 0; }));
    CHECK(f.bridge.connected() && f.bridge.log.empty() && !f.b->snapshot().applied_known);
    CHECK(f.run(150ms, [&] { return f.count<Fault>() == 1; }));
    CHECK(f.all<Fault>()[0].code == FaultCode::SafeTimeout);
    CHECK(f.count<SafeApplied>() == 0 && f.count<Ready>() == 0 && !f.b->snapshot().applied_known);
    f.bridge.delay = 0ms;
    f.b->request_safe({2, SafeCause::BackendFault}, Clock::now());
    CHECK(f.run(500ms, [&] { return f.count<Recovered>() == 1; }));
    neutral_ok(f.b->snapshot(), 2);
    CHECK(f.ops(3) == 1 && f.ops(1) == 0 && f.ops(2) == 0);
}

void test_startup_stop_late() {
    Fx f([](PhysicalConfig& c) { c.exchange_timeout = 60ms; });
    f.begin();
    f.bridge.service(Clock::now());   // initial STATUS immediately, then late STOP ACK
    CHECK(f.bridge.connected());
    f.bridge.delay = 180ms;
    CHECK(f.run(300ms, [&] { return f.count<Fault>() == 1; }));
    CHECK(f.all<Fault>()[0].code == FaultCode::SafeTimeout);
    CHECK(f.count<SafeApplied>() == 0 && f.count<Ready>() == 0 && !f.b->snapshot().applied_known);
    CHECK(f.ops(3) == 1 && f.ops(1) == 0 && f.ops(2) == 0);
    f.bridge.delay = 0ms;
    f.b->request_safe({2, SafeCause::BackendFault}, Clock::now());
    CHECK(f.run(500ms, [&] { return f.count<Recovered>() == 1; }));
    neutral_ok(f.b->snapshot(), 2);
    CHECK(f.ops(3) == 2 && f.ops(1) == 0 && f.ops(2) == 0);
}

void test_bad_config_and_shutdown() {
    {
        Fx f([](PhysicalConfig& c) { c.host = "localhost"; });
        f.begin();
        CHECK(f.run(300ms, [&] { return f.count<Fault>() == 1; }));
        CHECK(f.all<Fault>()[0].code == FaultCode::Initialization);
        CHECK(f.b->submit_control({1, 10, 0, 1}, Clock::now()) == SubmitResult::Faulted);
        CHECK(f.bridge.sessions == 0);
    }
    {
        Fx f; CHECK(f.boot());
        f.b->shutdown(Clock::now());
        CHECK(!f.b->take_event() && !f.b->next_deadline() && !f.b->snapshot().ready);
        f.run(300ms, [&] { return f.bridge.eof_seen; });
        CHECK(f.bridge.eof_seen && f.bridge.log.back().op == 3);     // best-effort STOP, then EOF
        f.b->request_safe({9, SafeCause::Stop}, Clock::now());
        CHECK(f.b->submit_control({1, 10, 0, 1}, Clock::now()) == SubmitResult::NotReady);
    }
    std::cout << "PASS P07 invalid config -> Initialization fault; shutdown sends best-effort STOP and closes\n";
}

void test_deadline_hint() {
    Fx f; f.bridge.delay = 50ms;
    CHECK(f.boot());
    f.submit(1, 10, 0);
    f.b->service(Clock::now());                                     // ARM issued
    const auto d = f.b->next_deadline();
    CHECK(d && *d <= Clock::now() + 10ms);                          // short poll interval only while in flight
    std::cout << "PASS P08 next_deadline polls shortly only while an exchange is outstanding\n";
}
} // namespace

int main() {
    test_mixing();
    test_startup_and_basic();
    test_validation();
    test_ack_delays();
    test_timeout_then_recovery_no_replay();
    test_safe_during_inflight();
    test_latest_only();
    test_bad_replies();
    test_split_frames();
    test_link_loss_and_reconnect();
    test_bridge_not_up_yet();
    test_startup_status_late();
    test_startup_stop_late();
    test_bad_config_and_shutdown();
    test_deadline_hint();
    if (failures) { std::cerr << "test_physical_backend: " << failures << " FAILED\n"; return 1; }
    std::cout << "test_physical_backend: ALL PASSED (fake bridge over loopback TCP; no BLE, no vehicle)\n";
    return 0;
}
