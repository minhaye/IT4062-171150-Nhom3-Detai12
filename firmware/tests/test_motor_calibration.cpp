#include "calibration_mailbox.h"
#include "drive_mode.h"

#include <array>
#include <cassert>
#include <cstdio>

namespace {
using namespace car;

constexpr Motors PHYS_MOTORS = make_default_motors();

struct MockPwm {
    std::array<int, 8> state{};
    int fail_write = -1;

    static size_t index_of(int pin) {
        for (size_t i = 0; i < PHYS_MOTORS.size(); ++i) {
            if (pin == PHYS_MOTORS[i].forward_pin) return 2 * i;
            if (pin == PHYS_MOTORS[i].reverse_pin) return 2 * i + 1;
        }
        assert(false && "unexpected pin");
        return 0;
    }

    void gpio_low(int pin) { state.at(index_of(pin)) = 0; }
    bool attach(int pin) { gpio_low(pin); return true; }
    bool write(int pin, int duty) {
        if (pin == fail_write) return false;
        const size_t idx = index_of(pin);
        assert(!duty || !state.at(idx ^ 1));
        state.at(idx) = duty;
        return true;
    }
    void fallback_low(int pin) { gpio_low(pin); }
};

std::array<uint8_t, CAL_CMD_SIZE> make_cal_cmd(uint8_t op, uint16_t seq, Gains gains, uint32_t rev) {
    std::array<uint8_t, CAL_CMD_SIZE> pkt{};
    pkt[0] = CAL_REQ_MAGIC;
    pkt[1] = op;
    cal_put16(pkt.data() + 2, seq);
    for (size_t i = 0; i < 4; ++i) pkt[4 + i] = gains[i];
    cal_put32(pkt.data() + 8, rev);
    return pkt;
}

void test_neutral_and_independent_scaling() {
    // Neutral 100% profile preserves exact baseline behavior.
    assert(scale_calibrated_duty(0, 50) == 0);
    assert(scale_calibrated_duty(0, 100) == 0);
    for (int d = -255; d <= 255; ++d) {
        assert(scale_calibrated_duty(d, 100) == d);
        assert(scale_calibrated_duty(d, 75) == -scale_calibrated_duty(-d, 75));
        const int scaled = scale_calibrated_duty(d, 50);
        assert(scaled >= -255 && scaled <= 255);
    }

    const Gains gains{{100, 90, 80, 50}};
    // Forward
    assert((mapped_duties(PHYS_MOTORS, 200, 200, 0x0f, gains) == Duties{200, 180, 160, 100}));
    // Reverse
    assert((mapped_duties(PHYS_MOTORS, -200, -200, 0x0f, gains) == Duties{-200, -180, -160, -100}));
    // Left turn (-left, +right)
    assert((mapped_duties(PHYS_MOTORS, -200, 200, 0x0f, gains) == Duties{-200, 180, -160, 100}));
    // Right turn (+left, -right)
    assert((mapped_duties(PHYS_MOTORS, 200, -200, 0x0f, gains) == Duties{200, -180, 160, -100}));
    // Zero input ALWAYS gives zero output regardless of gains.
    assert((mapped_duties(PHYS_MOTORS, 0, 0, 0x0f, gains) == Duties{0, 0, 0, 0}));
}

void test_live_gain_ramp_deadtime_and_stop() {
    MockPwm pwm;
    MotorOutputs<MockPwm> outputs(pwm, PHYS_MOTORS);
    SideRamp<decltype(outputs)> ramp(outputs, PHYS_MOTORS);
    Gate gate;
    assert(outputs.begin());
    ramp.start(0);
    gate.reset(0);

    const uint8_t arm[CMD_SIZE] = {ARM, 1};
    const uint8_t drive[CMD_SIZE] = {DRIVE, 2, 0, 200, 0, 200, 0};
    assert(gate.command(arm, CMD_SIZE, 1, 1) == OK);
    assert(gate.command(drive, CMD_SIZE, 2, 2) == OK);

    Gains gains{{100, 100, 100, 100}};
    // Dead-time before DEAD_MS (100 ms) must keep outputs zero.
    assert(ramp.service(50, gate.left, gate.right, 0x0f, gains));
    assert((pwm.state == std::array<int, 8>{}));

    // Ramp up with 100% gains.
    uint32_t now = 100;
    for (; now <= 250; now += STEP_MS) {
        assert(ramp.service(now, gate.left, gate.right, 0x0f, gains));
    }
    assert(ramp.reached(200, 200, 0x0f, gains));
    assert((ramp.current_duties() == Duties{200, 200, 200, 200}));

    // Live gain reduction on M2 to 50% (target 100) must ramp smoothly via RAMP_STEP=24, not raw jump!
    gains[1] = 50;
    now += STEP_MS;
    assert(ramp.service(now, gate.left, gate.right, 0x0f, gains));
    assert(ramp.current_duties()[1] == 200 - RAMP_STEP);
    assert(ramp.current_duties()[0] == 200);
    for (int i = 0; i < 6; ++i) {
        now += STEP_MS;
        assert(ramp.service(now, gate.left, gate.right, 0x0f, gains));
    }
    assert(ramp.reached(200, 200, 0x0f, gains));
    assert((ramp.current_duties() == Duties{200, 100, 200, 200}));

    // STOP immediately zeroes outputs even if calibration gains are non-100.
    const uint8_t stop[CMD_SIZE] = {STOP, 3};
    assert(gate.command(stop, CMD_SIZE, now + 5, now + 5) == OK);
    assert(!gate.armed);
    assert(ramp.stop(now + 5));
    assert((pwm.state == std::array<int, 8>{}));
    assert((ramp.current_duties() == Duties{0, 0, 0, 0}));
}

void test_calibration_state_validation_and_safety() {
    CalibrationState cal;
    assert((cal.gains == Gains{100, 100, 100, 100}));
    assert(cal.revision == 1u);

    std::array<uint8_t, CAL_ACK_SIZE> reply{};
    // GET succeeds when ready.
    auto get_cmd = make_cal_cmd(CAL_OP_GET, 1, {0, 0, 0, 0}, 0);
    assert(cal.handle(get_cmd.data(), get_cmd.size(), PHYS_MOTORS, true, reply) == CAL_OK);
    assert(reply[0] == CAL_ACK_MAGIC && reply[1] == CAL_OP_GET && reply[5] == 0);
    assert(u16(reply.data() + 14) == calibration_profile_crc(cal.gains, PHYS_MOTORS, 1));

    // Valid SET updates gains and revision.
    auto set_cmd = make_cal_cmd(CAL_OP_SET, 2, {100, 92, 96, 88}, 2);
    assert(cal.handle(set_cmd.data(), set_cmd.size(), PHYS_MOTORS, true, reply) == CAL_OK);
    assert(reply[5] == 1 && (cal.gains == Gains{100, 92, 96, 88}) && cal.revision == 2u);

    // Out-of-range gain (<50 or >100) and rev=0 are rejected and retain last confirmed profile.
    for (Gains bad : {Gains{49, 92, 96, 88}, Gains{100, 101, 96, 88}, Gains{0, 0, 0, 0}}) {
        auto cmd = make_cal_cmd(CAL_OP_SET, 3, bad, 3);
        assert(cal.handle(cmd.data(), cmd.size(), PHYS_MOTORS, true, reply) == CAL_OUT_OF_RANGE);
        assert(reply[5] == 0 && (cal.gains == Gains{100, 92, 96, 88}) && cal.revision == 2u);
    }
    auto rev0 = make_cal_cmd(CAL_OP_SET, 3, {90, 90, 90, 90}, 0);
    assert(cal.handle(rev0.data(), rev0.size(), PHYS_MOTORS, true, reply) == CAL_OUT_OF_RANGE);

    // Duplicate or stale sequence rejected.
    auto dup = make_cal_cmd(CAL_OP_SET, 2, {90, 90, 90, 90}, 3);
    assert(cal.handle(dup.data(), dup.size(), PHYS_MOTORS, true, reply) == CAL_BAD_SEQ);
    assert((cal.gains == Gains{100, 92, 96, 88}));

    // Bad frame length / magic rejected.
    assert(cal.handle(set_cmd.data(), CAL_CMD_SIZE - 1, PHYS_MOTORS, true, reply) == CAL_BAD_FRAME);
    auto bad_magic = set_cmd;
    bad_magic[0] = 0xAA;
    assert(cal.handle(bad_magic.data(), bad_magic.size(), PHYS_MOTORS, true, reply) == CAL_BAD_FRAME);

    // Not ready (faulted) rejected, retains confirmed profile.
    auto next_set = make_cal_cmd(CAL_OP_SET, 3, {80, 80, 80, 80}, 3);
    assert(cal.handle(next_set.data(), next_set.size(), PHYS_MOTORS, false, reply) == CAL_NOT_READY);
    assert((cal.gains == Gains{100, 92, 96, 88}));

    // Calibration never refreshes Gate watchdog/lease and never arms Gate.
    Gate gate;
    gate.reset(10);
    assert(!gate.armed);
    assert(cal.handle(next_set.data(), next_set.size(), PHYS_MOTORS, true, reply) == CAL_OK);
    assert(!gate.armed && gate.left == 0 && gate.right == 0 && gate.expected == 1);

    // Watchdog timeout still expires on time even after calibration updates.
    const uint8_t arm[CMD_SIZE] = {ARM, 1};
    assert(gate.command(arm, CMD_SIZE, 100, 100) == OK);
    auto cal_during_arm = make_cal_cmd(CAL_OP_SET, 4, {85, 85, 85, 85}, 4);
    assert(cal.handle(cal_during_arm.data(), cal_during_arm.size(), PHYS_MOTORS, true, reply) == CAL_OK);
    assert(!gate.tick(699));
    assert(gate.tick(700) && !gate.armed && gate.fault);

    // Disconnect/reset clears session sequence only, retains active gains, and starts Gate SAFE.
    cal.reset_session();
    gate.reset(701);
    assert(!gate.armed && !gate.fault && (cal.gains == Gains{85, 85, 85, 85}));
    auto after_reconnect = make_cal_cmd(CAL_OP_GET, 1, {0, 0, 0, 0}, 0);
    assert(cal.handle(after_reconnect.data(), after_reconnect.size(), PHYS_MOTORS, true, reply) == CAL_OK);

    // CalibrationMailbox is isolated from SessionMailbox.
    CalibrationMailbox cal_box;
    cal_box.sync(7, 1);
    cal_box.subscribe(7, true);
    CalMail mail{};
    mail.size = CAL_CMD_SIZE;
    mail.data[0] = CAL_REQ_MAGIC;
    cal_box.receive(7, mail);
    const auto taken = cal_box.take(7, 1);
    assert(taken.pending && taken.subscribed);
    assert(!cal_box.take(7, 1).pending);
    cal_box.sync(8, 2);
    assert(!cal_box.take(7, 1).pending);
}

void test_pinmap_compatibility() {
#if IT4062_PINMAP == IT4062_PINMAP_PHYSICAL_FINAL
    assert(PHYS_MOTORS[0].forward_pin == 4 && PHYS_MOTORS[0].reverse_pin == 5);
    assert(PHYS_MOTORS[1].forward_pin == 6 && PHYS_MOTORS[1].reverse_pin == 7);
    assert(PHYS_MOTORS[2].forward_pin == 12 && PHYS_MOTORS[2].reverse_pin == 11);
    assert(PHYS_MOTORS[3].forward_pin == 10 && PHYS_MOTORS[3].reverse_pin == 9);
#endif
}

} // namespace

int main() {
    test_neutral_and_independent_scaling();
    test_live_gain_ramp_deadtime_and_stop();
    test_calibration_state_validation_and_safety();
    test_pinmap_compatibility();
    std::printf("PASS firmware motor calibration (pinmap=%d)\n", IT4062_PINMAP);
    return 0;
}
