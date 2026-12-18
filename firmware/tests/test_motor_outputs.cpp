#include "calibration_pulse.h"
#include "drive_mode.h"

#include <algorithm>
#include <cassert>
#include <cstdio>

namespace {
using namespace car;
constexpr Motors CONFIG{{{4, 5, true, 1}, {6, 7, false, -1}, {8, 9, true, -1}, {10, 11, false, 1}}};
constexpr Motors CALIBRATED{{{4, 5, true, 1}, {6, 7, false, 1},
                             {8, 9, true, -1}, {10, 11, false, -1}}};

struct Pwm {
    std::array<int, 8> state{}, attachments{}, writes{}, fallbacks{};
    int fail_attach = 0, fail_write = 0;

    void gpio_low(int pin) { state.at(pin - 4) = 0; }
    bool attach(int pin) {
        ++attachments.at(pin - 4);
        return pin != fail_attach;
    }
    bool write(int pin, int duty) {
        const auto index = static_cast<std::size_t>(pin - 4);
        ++writes.at(index);
        assert(duty >= 0 && duty <= MAX_DUTY);
        if (pin == fail_attach || pin == fail_write) return false;
        assert(!duty || !state.at(index ^ 1));
        state.at(index) = duty;
        return true;
    }
    void fallback_low(int pin) {
        ++fallbacks.at(pin - 4);
        gpio_low(pin);
    }
};

void test_mapping_and_faults() {
    Pwm pwm;
    MotorOutputs<Pwm> outputs(pwm, CONFIG);
    assert(outputs.begin());
    for (int sign = -1; sign <= 1; sign += 2) {
        for (std::size_t i = 0; i < CONFIG.size(); ++i) {
            auto config = CONFIG;
            config[i].sign = sign;
            const auto duties = mapped_duties(config, -255, 255);
            assert(duties[i] == (config[i].left ? -255 : 255) * sign);
        }
    }
    assert(outputs.set(mapped_duties(CONFIG, 255, -127)));
    assert((pwm.state == std::array<int, 8>{255, 0, 127, 0, 0, 255, 0, 127}));
    const auto before = pwm.writes;
    pwm.fail_write = 4;
    assert(!outputs.zero() && outputs.faulted());
    for (std::size_t i = 0; i < pwm.state.size(); ++i) {
        assert(pwm.writes[i] == before[i] + 1);
        assert(pwm.fallbacks[i] > 0 && pwm.state[i] == 0);
    }
    assert(!outputs.set({1, 1, 1, 1}));

    for (int pin = 4; pin <= 11; ++pin) {
        Pwm partial;
        partial.fail_attach = pin;
        MotorOutputs<Pwm> failed(partial, CONFIG);
        assert(!failed.begin() && failed.faulted());
        for (std::size_t i = 0; i < partial.state.size(); ++i)
            assert(partial.attachments[i] == 1 && partial.writes[i] == 1 && partial.state[i] == 0);
    }

    Pwm mid_write;
    MotorOutputs<Pwm> third(mid_write, CONFIG);
    assert(third.begin());
    mid_write.fail_write = 9;
    assert(!third.set(mapped_duties(CONFIG, 70, 70)));
    assert(third.faulted() && (mid_write.state == std::array<int, 8>{}));

    Pwm out_of_range;
    MotorOutputs<Pwm> fourth(out_of_range, CONFIG);
    assert(fourth.begin() && !fourth.set({0, 0, 0, 256}) && fourth.faulted());
}

void test_ramp() {
    Pwm pwm;
    MotorOutputs<Pwm> outputs(pwm, CONFIG);
    SideRamp<decltype(outputs)> ramp(outputs, CONFIG);
    assert(outputs.begin());
    ramp.start(UINT32_MAX - 50);
    assert(ramp.service(48, 255, 70) && (pwm.state == std::array<int, 8>{}));
    assert(ramp.service(49, 255, 70) && pwm.state[0] == 24 && pwm.state[3] == 24);
    assert(ramp.service(58, 255, 70) && pwm.state[0] == 24);
    assert(ramp.service(59, 255, 70) && pwm.state[0] == 48);
    assert(ramp.service(60, -255, 70) && (pwm.state == std::array<int, 8>{}));
    assert(ramp.service(159, -255, 70) && (pwm.state == std::array<int, 8>{}));
    assert(ramp.service(160, -255, 70) && pwm.state[1] == 24 && pwm.state[3] == 24);
    assert(ramp.service(170, 0, 70) && !pwm.state[1] && pwm.state[3] == 48);
    assert(ramp.service(171, 255, 70) && (pwm.state == std::array<int, 8>{}));
    assert(ramp.service(270, 255, 70) && (pwm.state == std::array<int, 8>{}));
    assert(ramp.service(271, 255, 70) && pwm.state[0] == 24);
    assert(ramp.stop(272) && (pwm.state == std::array<int, 8>{}));
}

void test_full_ble_duty_and_drive_lease() {
    Pwm pwm;
    MotorOutputs<Pwm> outputs(pwm, CALIBRATED);
    SideRamp<decltype(outputs)> ramp(outputs, CALIBRATED);
    Gate gate;
    assert(outputs.begin());
    ramp.start(0);
    gate.reset(0);
    const std::uint8_t stop[CMD_SIZE] = {STOP, 1};
    const std::uint8_t arm[CMD_SIZE] = {ARM, 2};
    const std::uint8_t drive[CMD_SIZE] = {DRIVE, 3, 0, 255, 0, 255, 0};
    assert(gate.command(stop, CMD_SIZE, 1, 1) == OK);
    assert(gate.command(arm, CMD_SIZE, 20, 20) == OK);
    assert(gate.command(drive, CMD_SIZE, 30, 30) == OK);
    for (std::uint32_t now = 30; now < 330; now += STEP_MS) {
        assert(!gate.tick(now));
        const auto target = drive_target(DEFAULT_DRIVE_MODE, gate.left, gate.right);
        assert(ramp.service(now, target.left, target.right, target.mask));
        if (now < DEAD_MS) assert((pwm.state == std::array<int, 8>{}));
        if (now >= 200) assert((pwm.state == std::array<int, 8>{255, 0, 255, 0, 0, 255, 0, 255}));
    }
    assert(gate.tick(330) && !gate.armed && gate.fault);
    assert(ramp.stop(330) && (pwm.state == std::array<int, 8>{}));
}

void test_drive_modes_and_stop() {
    struct Motion {
        int left, right;
        Duties x, y, z;
    };
    const Motion cases[] = {
        {48, 48, {48, 48, 0, 0}, {0, 0, -48, -48}, {48, 48, -48, -48}},
        {-48, -48, {-48, -48, 0, 0}, {0, 0, 48, 48}, {-48, -48, 48, 48}},
        {-48, 48, {0, 48, 0, 0}, {0, 0, 0, -48}, {-48, 48, 48, -48}},
        {48, -48, {48, 0, 0, 0}, {0, 0, -48, 0}, {48, -48, -48, 48}},
        {-48, 24, {-48, 24, 0, 0}, {0, 0, 48, -24}, {-48, 24, 48, -24}},
        {0, -48, {0, -48, 0, 0}, {0, 0, 0, 48}, {0, -48, 0, 48}},
    };
    assert(DEFAULT_DRIVE_MODE == DriveMode::z);
    for (const auto& motion : cases) {
        struct Selection { DriveMode mode; unsigned mask; Duties expected; };
        const Selection selections[] = {
            {DriveMode::x, 0x03, motion.x}, {DriveMode::y, 0x0c, motion.y},
            {DEFAULT_DRIVE_MODE, 0x0f, motion.z},
        };
        for (const auto& selection : selections) {
            Pwm pwm;
            MotorOutputs<Pwm> outputs(pwm, CALIBRATED);
            SideRamp<decltype(outputs)> ramp(outputs, CALIBRATED);
            assert(outputs.begin());
            ramp.start(0);
            Gate gate;
            const uint8_t arm[CMD_SIZE] = {ARM, 1};
            const uint8_t stop[CMD_SIZE] = {STOP, 3};
            const auto left = static_cast<uint16_t>(motion.left);
            const auto right = static_cast<uint16_t>(motion.right);
            const uint8_t drive[CMD_SIZE] = {DRIVE, 2, 0,
                uint8_t(left), uint8_t(left >> 8), uint8_t(right), uint8_t(right >> 8)};
            assert(gate.command(arm, CMD_SIZE, 1, 1) == OK);
            assert(gate.command(drive, CMD_SIZE, 2, 2) == OK);
            const auto target = drive_target(selection.mode, gate.left, gate.right);
            assert(target.mask == selection.mask);
            assert(mapped_duties(CALIBRATED, target.left, target.right, target.mask) == selection.expected);
            for (uint32_t now = DEAD_MS; now <= DEAD_MS + STEP_MS; now += STEP_MS) {
                assert(ramp.service(now, target.left, target.right, target.mask));
                for (std::size_t i = 0; i < CALIBRATED.size(); ++i) {
                    if (!(selection.mask & (1U << i)))
                        assert(pwm.state[2 * i] == 0 && pwm.state[2 * i + 1] == 0);
                }
            }
            assert(ramp.reached(target.left, target.right));
            for (std::size_t i = 0; i < CALIBRATED.size(); ++i) {
                const int duty = selection.expected[i];
                assert(pwm.state[2 * i] == std::max(0, duty));
                assert(pwm.state[2 * i + 1] == std::max(0, -duty));
            }
            const auto writes = pwm.writes;
            assert(gate.command(stop, CMD_SIZE, 120, 120) == OK && !gate.armed);
            assert(ramp.stop(120) && (pwm.state == std::array<int, 8>{}));
            for (std::size_t i = 0; i < writes.size(); ++i) assert(pwm.writes[i] == writes[i] + 1);
        }
    }
}

void test_drive_mode_selection() {
    assert(parse_drive_mode('x') == DriveMode::x && parse_drive_mode('X') == DriveMode::x);
    assert(parse_drive_mode('y') == DriveMode::y && parse_drive_mode('Y') == DriveMode::y);
    assert(parse_drive_mode('z') == DriveMode::z && parse_drive_mode('Z') == DriveMode::z);
    assert(parse_drive_mode(-1) == DriveMode::none && parse_drive_mode('\n') == DriveMode::none);

    SessionMailbox box;
    Gate gate;
    Pwm pwm;
    MotorOutputs<Pwm> outputs(pwm, CALIBRATED);
    SideRamp<decltype(outputs)> ramp(outputs, CALIBRATED);
    assert(outputs.begin());
    ramp.start(0);
    auto mode = DEFAULT_DRIVE_MODE;
    const auto zero = [&] {
        return !outputs.faulted() && ramp.reached(0, 0) && pwm.state == std::array<int, 8>{};
    };
    const auto select = [&](DriveMode requested, bool target_pending = false) {
        return select_drive_mode(mode, requested, box.take(), gate, target_pending, zero);
    };

    assert(!select(DriveMode::x, true) && mode == DriveMode::z);
    pwm.state[7] = 1;
    assert(!select(DriveMode::x) && mode == DriveMode::z);
    pwm.state[7] = 0;
    const uint8_t arm[CMD_SIZE] = {ARM, 1};
    const uint8_t drive[CMD_SIZE] = {DRIVE, 2, 0, 48, 0, 48, 0};
    assert(gate.command(arm, CMD_SIZE, 1, 1) == OK);
    assert(!select(DriveMode::x) && gate.armed && mode == DriveMode::z);
    gate.stop();
    assert(select(DriveMode::x) && mode == DriveMode::x);
    assert(!gate.armed && !gate.left && !gate.right && gate.expected == 2 && zero());
    assert(gate.command(drive, CMD_SIZE, 2, 2) == NOT_READY && gate.fault && zero());
    assert(select(DriveMode::y) && mode == DriveMode::y && gate.fault);

    assert(box.connect(7));
    const auto connected = box.take();
    gate.reset(3);
    assert(!select(DriveMode::z) && !gate.armed && mode == DriveMode::y);
    assert(gate.command(arm, CMD_SIZE, 4, 4) == OK);
    assert(gate.command(drive, CMD_SIZE, 5, 5) == OK);
    const auto target = drive_target(mode, gate.left, gate.right);
    assert(ramp.service(100, target.left, target.right, target.mask) && !zero());
    assert(!select(DriveMode::z));

    box.disconnect(7);
    assert(!box.current(connected));
    assert(!select(DriveMode::z) && gate.armed);
    gate.reset(101);
    assert(!select(DriveMode::z) && !zero());
    assert(ramp.stop(101) && select(DriveMode::z));
    assert(mode == DriveMode::z && zero() && !gate.armed && gate.expected == 1);
    outputs.latch_fault();
    assert(!select(DriveMode::x) && mode == DriveMode::z && outputs.faulted());
}

void test_session_and_calibration() {
    SessionMailbox box;
    assert(box.connect(7) && !box.connect(8));
    Mail mail;
    mail.data[0] = DRIVE;
    box.receive(8, mail);
    assert(!box.take().pending);
    box.receive(7, mail);
    box.receive(7, mail);
    const auto old = box.take();
    assert(old.pending && old.overflow);
    box.receive(7, mail);
    box.disconnect(7);
    assert(box.connect(7) && !box.current(old));
    const auto fresh = box.take();
    assert(fresh.generation != old.generation && !fresh.pending && !fresh.overflow && !fresh.subscribed);
    box.subscribe(7, true);
    assert(box.take().subscribed);
    Mail oversize_stop;
    oversize_stop.data[0] = STOP;
    oversize_stop.size = CMD_SIZE + 1;
    box.receive(7, oversize_stop);
    const auto bad = box.take();
    Gate gate;
    gate.armed = true;
    gate.left = gate.right = 70;
    assert(gate.command(bad.mail.data.data(), bad.mail.size, 0, 0) == BAD_FRAME);
    assert(!gate.armed && !gate.left && !gate.right && gate.fault);
    box.failed_ack();
    assert(!box.current(fresh) && box.take().overflow);
    box.subscribe(7, false);
    const auto unsubscribed = box.take();
    assert(unsubscribed.overflow && !unsubscribed.subscribed);

    Pwm pwm;
    MotorOutputs<Pwm> outputs(pwm, CONFIG);
    assert(outputs.begin());
    CalibrationPulse<decltype(outputs)> pulse(outputs);
    assert(parse_selection("0", 1) == 0 && parse_selection("-4", 2) == -4);
    assert(parse_selection(" 1", 2) == INVALID_SELECTION && parse_selection("+3", 2) == INVALID_SELECTION);
    assert(parse_selection("-0", 2) == INVALID_SELECTION && parse_selection("11", 2) == INVALID_SELECTION);
    assert(parse_selection("", 0) == INVALID_SELECTION && parse_selection("1x", 2) == INVALID_SELECTION);
    assert(pulse.select(4, UINT32_MAX - 200) && pwm.state[6] == 64);
    pulse.service(298);
    assert(pwm.state[6] == 64);
    pulse.service(299);
    assert((pwm.state == std::array<int, 8>{}));
    assert(!pulse.select(-4, 398));
    assert(pulse.select(-4, 399) && pwm.state[7] == 64);
    assert(std::count(pwm.state.begin(), pwm.state.end(), 0) == 7);
    assert(!pulse.select(2, 400) && (pwm.state == std::array<int, 8>{}));
    assert(pulse.select(2, 500) && pwm.state[2] == 64);
    assert(pulse.select(0, 501) && (pwm.state == std::array<int, 8>{}));
}
} // namespace

int main() {
    test_mapping_and_faults();
    test_ramp();
    test_full_ble_duty_and_drive_lease();
    test_drive_modes_and_stop();
    test_drive_mode_selection();
    test_session_and_calibration();
    std::puts("PASS firmware mapping, selectable 2WD/4WD, eight outputs, PWM faults, ramp/dwell, mailbox, calibration");
}
