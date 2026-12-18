#include "usb_session.h"
#include "src/it4062_drive/motor_outputs.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace usb = car::usb;

namespace {
constexpr car::Motors TEST_MOTORS = car::make_motors(1, 1, -1, -1);

struct FakePwm {
    std::array<int, 64> duty{};
    bool fail_write = false;
    int forced_nonzero_pin = -1;

    void gpio_low(int pin) { duty.at(static_cast<size_t>(pin)) = 0; }
    bool attach(int pin) { duty.at(static_cast<size_t>(pin)) = 0; return true; }
    bool write(int pin, int value) {
        if (fail_write) return false;
        duty.at(static_cast<size_t>(pin)) = value;
        return true;
    }
    void fallback_low(int pin) { duty.at(static_cast<size_t>(pin)) = 0; }
    int read(int pin) const { return pin == forced_nonzero_pin ? 7 : duty.at(static_cast<size_t>(pin)); }
};

struct FakeSerial {
    std::string rx_from_host;
    size_t rx_pos = 0;
    std::string tx_to_host;
    int room = 512;
    size_t max_write = 512;

    int availableForWrite() const { return room; }
    size_t write(const uint8_t* p, size_t n) {
        n = std::min(n, max_write);
        tx_to_host.append(reinterpret_cast<const char*>(p), n);
        return n;
    }
    int read() {
        if (rx_pos >= rx_from_host.size()) return -1;
        return static_cast<uint8_t>(rx_from_host[rx_pos++]);
    }
    void push_rx(const usb::Frame& frame) {
        std::array<uint8_t, usb::MAX_WIRE> wire{};
        const size_t n = usb::encode(frame, wire);
        assert(n > 0);
        rx_from_host.append(reinterpret_cast<const char*>(wire.data()), n);
    }
    std::vector<usb::Frame> take_tx() {
        std::vector<usb::Frame> frames;
        usb::Parser p;
        usb::Frame f{};
        for (char ch : tx_to_host) {
            const auto res = p.feed(static_cast<uint8_t>(ch), 0, f);
            assert(res != usb::Parser::invalid);
            if (res == usb::Parser::complete) frames.push_back(f);
        }
        tx_to_host.clear();
        return frames;
    }
};

struct LogEntry {
    std::string event;
    uint32_t request;
    unsigned detail;
};

struct FakeUsbHost {
    FakePwm pwm{};
    car::MotorOutputs<FakePwm> outputs{pwm, TEST_MOTORS};
    car::SideRamp<car::MotorOutputs<FakePwm>> ramp{outputs, TEST_MOTORS};
    car::Gate gate_{};
    car::DriveMode mode_ = car::DEFAULT_DRIVE_MODE;
    usb::Session& session;
    FakeSerial serial_port{};
    uint32_t ms = 0;
    uint32_t us = 0;
    bool plugged = true;
    bool target_pend = false;
    uint64_t next_token = 0x1122334455667788ULL;
    std::vector<LogEntry> logs;

    explicit FakeUsbHost(usb::Session& s) : session(s) {
        assert(outputs.begin());
        ramp.start(ms);
        session.init_boot(1);
        session.mark_zero_written(us);
    }

    uint32_t now_ms() const { return ms; }
    uint32_t now_us() const { return us; }
    bool is_plugged() { return plugged; }
    int read_byte() { return serial_port.read(); }
    FakeSerial& serial() { return serial_port; }
    uint64_t random_token() { return next_token++; }
    car::Gate& gate() { return gate_; }
    car::DriveMode& drive_mode() { return mode_; }
    bool target_pending() const { return target_pend; }
    bool outputs_faulted() const { return outputs.faulted(); }
    void latch_outputs_fault() { outputs.latch_fault(); }
    bool ramp_at_zero() const { return ramp.reached(0, 0); }
    bool read_all_pwm_zero() const {
        for (const auto& m : TEST_MOTORS) {
            if (pwm.read(m.forward_pin) != 0 || pwm.read(m.reverse_pin) != 0) return false;
        }
        return true;
    }

    void force_safe(uint32_t now, car::End = car::End::none) {
        target_pend = false;
        bool zeroed = ramp.stop(now);
        if (zeroed) session.mark_zero_written(us);
        if (!zeroed) gate_.fail();
    }

    void fault(uint32_t now, car::End reason = car::End::fault) {
        gate_.fail();
        force_safe(now, reason);
    }

    bool service_gate_timeout(uint32_t now) {
        if (gate_.tick(now)) {
            force_safe(now, car::End::watchdog);
            return true;
        }
        return false;
    }

    void service_ramp(uint32_t now) {
        if (gate_.fault || outputs.faulted()) return;
        const auto target = session.pulse_limit
            ? car::DriveTarget{gate_.left, gate_.right, session.pulse.mask}
            : car::drive_target(mode_, gate_.left, gate_.right);
        if (!ramp.service(now, target.left, target.right, target.mask)) {
            fault(now, car::End::pwm_fault);
            return;
        }
        if (target_pend && ramp.reached(target.left, target.right)) target_pend = false;
    }

    std::array<uint8_t, car::ACK_SIZE> apply_command(const car::Mail& mail, uint32_t now) {
        const auto& data = mail.data;
        const auto op = data[0];
        const bool was_armed = gate_.armed;
        const int old_left = gate_.left, old_right = gate_.right;
        auto status = gate_.command(data.data(), mail.size, now, mail.received);
        bool force_zero = !gate_.armed || (!gate_.left && !gate_.right);
        if (status == car::OK && op == car::DRIVE && !old_left && !old_right)
            force_zero = false;
        if (force_zero) {
            const auto reason = status != car::OK ? car::End::fault :
                op == car::STOP && was_armed ? car::End::stop : car::End::none;
            force_safe(now, reason);
        }
        if (outputs.faulted()) status = car::NOT_READY;
        if (status == car::OK && op == car::DRIVE && (gate_.left != old_left || gate_.right != old_right)) {
            target_pend = gate_.left || gate_.right;
        }
        return {op, data[1], data[2], status, uint8_t(gate_.armed)};
    }

    void log(const char* event, uint32_t request, unsigned detail, unsigned, unsigned) {
        logs.push_back({event, request, detail});
    }

    void step(uint32_t delta_ms) {
        ms += delta_ms;
        us += delta_ms * 1000;
        session.service(*this);
    }

    std::vector<usb::Frame> round_trip(const usb::Frame& req, uint32_t max_ms = 20) {
        serial_port.push_rx(req);
        for (uint32_t elapsed = 0; elapsed <= max_ms; elapsed += 2) {
            step(2);
            auto replies = serial_port.take_tx();
            if (!replies.empty()) return replies;
        }
        return {};
    }

    uint64_t startup(uint8_t mode) {
        auto r1 = round_trip({usb::hello, 0x123456789abcdef0ULL, 0});
        assert(r1.size() == 1 && r1[0].kind == usb::challenge);
        const uint64_t token = usb::read_le(r1[0].payload.data(), 8);
        assert(token != 0);
        auto r2 = round_trip({usb::config, token, 1, {mode}});
        assert(r2.size() == 1 && r2[0].kind == usb::config_ack && r2[0].payload[0] == mode);
        auto r3 = round_trip({usb::command, token, 2, {car::STOP, 1, 0, 0, 0, 0, 0}});
        assert(r3.size() == 1 && r3[0].kind == usb::ack &&
               r3[0].payload[0] == car::STOP && r3[0].payload[3] == car::OK && r3[0].payload[4] == 0);
        return token;
    }

    bool has_log(const char* event) const {
        for (const auto& entry : logs) {
            if (entry.event == event) return true;
        }
        return false;
    }
};

usb::Frame cmd_frame(uint64_t token, uint32_t req, uint8_t op, uint16_t seq, int16_t left = 0, int16_t right = 0) {
    usb::Frame f{usb::command, token, req};
    f.payload[0] = op;
    usb::write_le(f.payload.data() + 1, seq, 2);
    usb::write_le(f.payload.data() + 3, static_cast<uint16_t>(left), 2);
    usb::write_le(f.payload.data() + 5, static_cast<uint16_t>(right), 2);
    return f;
}

usb::Frame pulse_frame(uint64_t token, uint32_t req, uint8_t mask, uint32_t dur_ms, int16_t duty) {
    usb::Frame f{usb::pulse, token, req};
    f.payload[0] = mask;
    usb::write_le(f.payload.data() + 1, dur_ms, 4);
    usb::write_le(f.payload.data() + 5, static_cast<uint16_t>(duty), 2);
    return f;
}
} // namespace

void test_reply_pressure() {
    struct Port {
        int room = 0;
        size_t max_write = 0;
        std::string bytes;
        int availableForWrite() const { return room; }
        size_t write(const uint8_t* p, size_t n) {
            n = std::min(n, max_write);
            bytes.append(reinterpret_cast<const char*>(p), n);
            return n;
        }
    } port;
    usb::ReplyTx tx;
    const usb::Frame ack{usb::ack, 2, 431, {car::DRIVE, 0xaf, 1, car::OK, 1}};
    tx.start(ack, UINT32_MAX - 5);
    assert(tx.service(port, UINT32_MAX - 2) == usb::ReplyTx::blocked);
    port.room = 8;
    port.max_write = 3;
    assert(tx.service(port, 0) == usb::ReplyTx::short_write);
    port.max_write = 8;
    assert(tx.service(port, 1) == usb::ReplyTx::pending);
    port.room = 64;
    port.max_write = 64;
    assert(tx.service(port, 2) == usb::ReplyTx::sent && !tx.busy());
    usb::Frame decoded{};
    usb::Parser parser;
    for (size_t i = 0; i < port.bytes.size(); ++i)
        assert(parser.feed(port.bytes[i], 3, decoded) ==
               (i + 1 == port.bytes.size() ? usb::Parser::complete : usb::Parser::incomplete));
    assert(decoded.request == 431 && decoded.identity == 2 && decoded.payload == ack.payload);
    const auto size = port.bytes.size();
    tx.start(ack, 10);
    assert(tx.service(port, 110) == usb::ReplyTx::expired);
    assert(port.bytes.size() == size);
}

void test_usb_pulses() {
    const car::Motors motors = car::make_motors(1, 1, -1, -1);
    for (uint8_t mask = 1; mask <= 15; ++mask) {
        usb::Pulse pulse;
        const usb::Frame args{usb::pulse, 2, 3, {mask, 0x10, 0x27, 0, 0, 50, 0}};
        assert(!pulse.prepare(args, usb::Pulse::SHORT_MS));
        assert(pulse.prepare(args, usb::Pulse::EXTENDED_MS));
        assert(!pulse.prepare(args, usb::Pulse::EXTENDED_MS));
        uint8_t drive[]{car::DRIVE, 1, 0, 50, 0, 50, 0};
        assert(pulse.allows(drive));
        const auto duties = car::mapped_duties(motors, 50, 50, pulse.mask);
        for (size_t i = 0; i < duties.size(); ++i)
            assert(duties[i] == ((mask & (1U << i)) ? (i < 2 ? 50 : -50) : 0));
        const uint32_t start = UINT32_MAX - 50;
        pulse.refresh(start);
        pulse.refresh(start + 9999);
        assert(!pulse.expire(start + 9999));
        assert(pulse.expire(start + 10000) && !pulse.allows(drive));
        assert(!pulse.expire(start + 10001));
    }
    usb::Pulse pulse;
    usb::Frame args{usb::pulse, 2, 3, {1, 0, 0, 0, 0, 50, 0}};
    assert(!pulse.prepare(args, usb::Pulse::EXTENDED_MS));
    usb::write_le(args.payload.data() + 1, UINT32_MAX, 4);
    assert(!pulse.prepare(args, usb::Pulse::EXTENDED_MS));
    usb::write_le(args.payload.data() + 1, 1000, 4);
    args.payload[5] = 0;
    assert(!pulse.prepare(args, usb::Pulse::SHORT_MS));
    args.payload[5] = 1;
    args.payload[0] = 16;
    assert(!pulse.prepare(args, usb::Pulse::SHORT_MS));
    args.payload[0] = 1;
    assert(pulse.prepare(args, usb::Pulse::SHORT_MS));
    const uint8_t wrong_duty[]{car::DRIVE, 1, 0, 1, 0, 2, 0};
    assert(!pulse.allows(wrong_duty));
}

void test_session_immediate_and_repeated_bench_stop() {
    usb::Session session;
    FakeUsbHost host(session);
    const uint64_t token = host.startup('B');
    // Immediate BENCH_STOP (req 3) right after startup STOP, before any ARM or DRIVE.
    for (uint32_t req = 3; req <= 6; ++req) {
        auto r = host.round_trip({usb::bench_stop, token, req});
        assert(r.size() == 1 && r[0].kind == usb::bench_stopped && r[0].request == req);
        assert(!host.gate_.armed && !host.gate_.fault && host.gate_.expected == 1);
        assert(host.read_all_pwm_zero());
    }
}

void test_session_repeated_pulse_cycles_and_unplug_debounce() {
    usb::Session session;
    FakeUsbHost host(session);
    const uint64_t token = host.startup('E');
    uint32_t req = 3;
    uint16_t arm_seq = 2;
    for (int cycle = 0; cycle < 25; ++cycle) {
        // Inject a transient !isPlugged() glitch (< 50 ms) every 5 cycles.
        if (cycle % 5 == 2) {
            host.plugged = false;
            host.step(20);
            host.step(20);
            host.plugged = true;
            host.step(2);
            assert(session.identity == token);
            assert(host.has_log("unplug-glitch"));
        }
        auto pr = host.round_trip(pulse_frame(token, req++, 0x0f, 150, 40));
        assert(pr.size() == 1 && pr[0].kind == usb::pulse_ack);
        auto ar = host.round_trip(cmd_frame(token, req++, car::ARM, arm_seq));
        assert(ar.size() == 1 && ar[0].kind == usb::ack && ar[0].payload[3] == car::OK && ar[0].payload[4] == 1);
        auto d1 = host.round_trip(cmd_frame(token, req++, car::DRIVE, arm_seq + 1, 40, 40));
        assert(d1.size() == 1 && d1[0].kind == usb::ack && d1[0].payload[3] == car::OK);
        host.step(50);
        auto d2 = host.round_trip(cmd_frame(token, req++, car::DRIVE, arm_seq + 2, 40, 40));
        assert(d2.size() == 1 && d2[0].kind == usb::ack && d2[0].payload[3] == car::OK);
        host.step(110);  // pulse expires at 150ms; host did not send a late DRIVE
        auto bs = host.round_trip({usb::bench_stop, token, req++});
        assert(bs.size() == 1 && bs[0].kind == usb::bench_stopped);
        assert(!host.gate_.armed && !host.gate_.fault && host.gate_.expected == 1);
        assert(host.read_all_pwm_zero());
        arm_seq = 1;
    }
    assert(req > 100);

    // Sustained unplug (>= 50 ms) must retire session and cut PWM.
    host.plugged = false;
    for (int i = 0; i < 30; ++i) host.step(2);
    assert(session.identity == 0);
    assert(host.has_log("unplugged"));
    assert(host.round_trip({usb::bench_stop, token, req++}).empty());
    // Fresh HELLO recovers cleanly.
    host.plugged = true;
    host.step(2);
    const uint64_t token2 = host.startup('B');
    assert(token2 != token);
    auto bs2 = host.round_trip({usb::bench_stop, token2, 3});
    assert(bs2.size() == 1 && bs2[0].kind == usb::bench_stopped);
}

void test_session_bench_stop_overtakes_tx_and_skips_request() {
    usb::Session session;
    FakeUsbHost host(session);
    const uint64_t token = host.startup('B');

    // Simulate a rejected command whose ACK is still in usb_tx when BENCH_STOP arrives
    // (skipping 1 request ID, e.g., canceled write on host).
    auto pr = host.round_trip(pulse_frame(token, 3, 0x0f, 500, 30));
    assert(pr.size() == 1 && pr[0].kind == usb::pulse_ack);
    host.serial_port.room = 0;  // block TX so ACK stays busy in usb_tx
    host.serial_port.push_rx(cmd_frame(token, 4, car::ARM, 99));  // bad seq -> BAD_SEQ
    host.step(2);
    assert(session.tx.busy());
    // BENCH_STOP arrives with request=6 (skipping 5) while ACK(req=4) is still queued!
    host.serial_port.push_rx({usb::bench_stop, token, 6});
    host.step(2);
    assert(session.neutral_reply.kind == usb::bench_stopped);
    // Unblock TX; both ACK(req=4) and BENCH_STOPPED(req=6) must be sent before deferred retire.
    host.serial_port.room = 512;
    for (int i = 0; i < 5; ++i) host.step(2);
    auto replies = host.serial_port.take_tx();
    assert(replies.size() == 2);
    assert(replies[0].kind == usb::ack && replies[0].request == 4 && replies[0].payload[3] == car::BAD_SEQ);
    assert(replies[1].kind == usb::bench_stopped && replies[1].request == 6);
    // Deferred retirement now completes cleanly.
    assert(session.identity == 0);
    assert(host.has_log("command-rejected"));
}

void test_session_wraparound_readback_fault_and_production() {
    usb::Session session;
    FakeUsbHost host(session);
    // Place micros() right before 32-bit wraparound; settle latch must stay valid across wrap.
    host.us = UINT32_MAX - 5000;
    const uint64_t token = host.startup('B');
    host.us = 1000;  // wrapped past 2^32
    auto pr = host.round_trip(pulse_frame(token, 3, 0x01, 500, 30));
    assert(pr.size() == 1 && pr[0].kind == usb::pulse_ack);

    // LEDC readback mismatch on BENCH_STOP must latch fault and send NO BENCH_STOPPED.
    host.pwm.forced_nonzero_pin = TEST_MOTORS[3].forward_pin;
    auto bs = host.round_trip({usb::bench_stop, token, 4});
    assert(bs.empty());
    assert(host.outputs.faulted());
    assert(host.has_log("pwm-readback"));

    // Production modes X, Y, Z reject PULSE and BENCH_STOP, allow ARM -> DRIVE -> neutral -> STOP.
    for (uint8_t mode : {'X', 'Y', 'Z'}) {
        usb::Session prod;
        FakeUsbHost phost(prod);
        const uint64_t ptoken = phost.startup(mode);
        assert(phost.round_trip(cmd_frame(ptoken, 3, car::ARM, 2)).size() == 1);
        assert(phost.round_trip(cmd_frame(ptoken, 4, car::DRIVE, 3, 50, -50)).size() == 1);
        assert(phost.round_trip(cmd_frame(ptoken, 5, car::DRIVE, 4, 0, 0)).size() == 1);
        auto stop_r = phost.round_trip(cmd_frame(ptoken, 6, car::STOP, 5));
        assert(stop_r.size() == 1 && stop_r[0].kind == usb::ack && stop_r[0].payload[4] == 0);
        // PULSE in production mode is rejected.
        assert(phost.round_trip(pulse_frame(ptoken, 7, 0x0f, 100, 30)).empty());
        assert(phost.has_log("phase-rejected"));
    }
}

int main() {
    test_reply_pressure();
    test_usb_pulses();
    test_session_immediate_and_repeated_bench_stop();
    test_session_repeated_pulse_cycles_and_unplug_debounce();
    test_session_bench_stop_overtakes_tx_and_skips_request();
    test_session_wraparound_readback_fault_and_production();

    std::array<uint8_t, usb::MAX_WIRE> wire{};
    const auto hello_size = usb::encode({usb::hello, 0x0807060504030201ULL, 0}, wire);
    const std::string_view hello(reinterpret_cast<const char*>(wire.data()), hello_size);
    assert(hello == "!010102030405060708000000007ec0\n");
    const usb::Frame drive{usb::command, 0xfedcba9876543210ULL, 0x12345678,
                           {car::DRIVE, 0xff, 0xff, 90, 0, 0xa6, 0xff}};
    std::array<uint8_t, usb::MAX_WIRE> command{};
    const auto command_size = usb::encode(drive, command);

    usb::Parser parser;
    usb::Frame decoded{};
    for (size_t i = 0; i < hello_size - 1; ++i)
        assert(parser.feed(wire[i], i, decoded) == usb::Parser::incomplete);
    assert(parser.feed('\n', 40, decoded) == usb::Parser::complete);
    assert(decoded.kind == usb::hello && decoded.identity == 0x0807060504030201ULL);
    for (size_t i = 0; i < command_size - 1; ++i)
        assert(parser.feed(command[i], 40, decoded) == usb::Parser::incomplete);
    assert(parser.feed('\n', 40, decoded) == usb::Parser::complete);
    assert(decoded.kind == drive.kind && decoded.identity == drive.identity &&
           decoded.request == drive.request && decoded.payload == drive.payload);

    command[2] = 'a';  // changes the frame body but leaves the transmitted CRC
    for (size_t i = 0; i < command_size - 1; ++i)
        assert(parser.feed(command[i], 41, decoded) == usb::Parser::incomplete);
    assert(parser.feed('\n', 41, decoded) == usb::Parser::invalid);

    assert(parser.feed('!', 50, decoded) == usb::Parser::incomplete);
    for (size_t i = 0; i < 2 * usb::MAX_RAW; ++i)
        assert(parser.feed('0', 51, decoded) == usb::Parser::incomplete);
    assert(parser.feed('0', 51, decoded) == usb::Parser::invalid);

    assert(parser.feed('!', 100, decoded) == usb::Parser::incomplete);
    assert(!parser.expire(199));
    assert(parser.expire(200));
    assert(parser.feed('\n', 200, decoded) == usb::Parser::invalid);
    assert(parser.feed('!', 201, decoded) == usb::Parser::incomplete);
    assert(parser.feed('0', 201, decoded) == usb::Parser::incomplete);
    assert(parser.feed('!', 202, decoded) == usb::Parser::invalid);
    for (size_t i = 1; i < hello_size - 1; ++i)
        assert(parser.feed(wire[i], 202, decoded) == usb::Parser::incomplete);
    assert(parser.feed('\n', 202, decoded) == usb::Parser::complete);
    assert(parser.received == 202);

    car::Gate gate;
    const uint8_t arm[]{car::ARM, 1, 0, 0, 0, 0, 0};
    assert(gate.command(arm, sizeof(arm), 0, 0) == car::OK);
    auto payload = drive.payload;
    for (uint16_t seq = 2; seq <= 201; ++seq) {
        const uint32_t now = (seq - 1) * 50;
        payload = seq % 4 >= 2 ? decltype(payload){} : drive.payload;
        payload[0] = car::DRIVE;
        usb::write_le(payload.data() + 1, seq, 2);
        assert(!gate.tick(now));
        assert(gate.command(payload.data(), car::CMD_SIZE, now, now) == car::OK);
        assert(gate.armed);
    }
    assert(!gate.tick(10299));
    assert(gate.tick(10300));
    assert(!gate.armed && !gate.left && !gate.right && gate.fault);
    puts("USB framing, session state machine, and continuous refresh/lease cutoff: OK");
}
