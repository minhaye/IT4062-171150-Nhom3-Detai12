#include "bench_run.h"

#include <cassert>
#include <cstdio>

namespace {
using namespace car;
constexpr Motors CONFIG = make_motors(1, 1, -1, -1);

struct FakePwm {
    std::array<int, 8> pins{}, previous{};
    std::array<uint32_t, 8> written_at{};
    uint32_t time = 0;
    int bad_read = -1, bad_write = -1;
    bool wait_completed = true;
    static size_t index_of(int pin) {
        for (size_t i = 0; i < CONFIG.size(); ++i) {
            if (pin == CONFIG[i].forward_pin) return 2 * i;
            if (pin == CONFIG[i].reverse_pin) return 2 * i + 1;
        }
        assert(false && "unexpected GPIO pin");
        return 0;
    }
    void gpio_low(int pin) { pins.at(index_of(pin)) = previous.at(index_of(pin)) = 0; }
    bool attach(int) { return true; }
    bool write(int pin, int value) {
        if (pin == bad_write) return false;
        const auto index = index_of(pin);
        assert(!value || !pins.at(index ^ 1));
        previous.at(index) = read(pin);
        written_at.at(index) = time;
        pins.at(index) = value == 255 ? 256 : value;
        return true;
    }
    int read(int pin) {
        const auto index = index_of(pin);
        return (time == written_at.at(index) ? previous.at(index) : pins.at(index)) + (pin == bad_read);
    }
    uint32_t now() { return time; }
    uint32_t now_us() { return time * 1000; }
    void wait_us(uint32_t us) { if (wait_completed) time += (us + 999) / 1000; }
    void fallback_low(int pin) { gpio_low(pin); }
};

struct Rig {
    BenchRun run;
    BenchPwm<FakePwm> pwm{run, CONFIG};
    MotorOutputs<decltype(pwm)> outputs{pwm, CONFIG};
    SideRamp<decltype(outputs)> ramp{outputs, CONFIG};
    Gate gate;
    uint16_t seq = 1;

    explicit Rig(uint32_t now = 0) {
        pwm.time = now;
        assert(outputs.begin());
        ramp.start(now);
        gate.reset(now);
        assert(command(ARM, now) == OK);
    }

    uint8_t command(uint8_t op, uint32_t now, int duty = 0, uint8_t mask = 0,
                    uint16_t duration = 0, size_t size = BENCH_CMD_SIZE) {
        const auto wire = static_cast<uint16_t>(duty);
        const uint8_t data[BENCH_CMD_SIZE] = {op, uint8_t(seq), uint8_t(seq >> 8),
            uint8_t(wire), uint8_t(wire >> 8), mask, uint8_t(duration), uint8_t(duration >> 8)};
        ++seq;
        return run.command(gate, data, size, now, now);
    }

    bool step(uint32_t now) {
        pwm.time = now;
        if (!pwm.sample()) {
            outputs.latch_fault();
            return false;
        }
        return ramp.service(now, gate.left, gate.right, run.mask);
    }

    void stop(End reason, uint32_t now) {
        gate.stop();
        pwm.time = now;
        run.finish(reason, ramp.stop(now) && pwm.confirm_zero());
        assert((pwm.pins == std::array<int, 8>{}));
        assert(!gate.armed);
    }
};

void verify_bench_mask(uint8_t mask, int duty) {
    // Cross millis() wrap during the run.
    constexpr uint32_t start = UINT32_MAX - 125;
    Rig rig(start);
    for (uint32_t t = 0; t < 500; t += 10) {
        if (t % 50 == 0) assert(rig.command(DRIVE, start + t, duty, mask, 500) == OK);
        assert(!rig.gate.tick(start + t));
        assert(!rig.run.expired(start + t));
        assert(rig.step(start + t));
        for (size_t i = 0; i < CONFIG.size(); ++i) {
            const auto& motor = CONFIG[i];
            const bool selected = mask & (1 << i);
            const auto actual = rig.pwm.pins[2 * i] - rig.pwm.pins[2 * i + 1];
            if (!selected) assert(actual == 0);
            else if (t >= 210) assert(actual == (duty == 255 ? 256 : duty == -255 ? -256 : duty) * motor.sign);
        }
    }
    assert(rig.run.expired(start + 500));
    rig.stop(End::timeout, start + 500);
    assert(rig.command(STOP, start + 501) == OK);
    assert(rig.command(ARM, start + 502) == NOT_READY);
    assert(rig.command(DRIVE, start + 503, duty, mask, 500) == NOT_READY);
    uint8_t report[BENCH_ACK_SIZE]{};
    rig.run.append_report(report);
    for (size_t i = 0; i < CONFIG.size(); ++i) {
        const bool selected = mask & (1 << i);
        assert(report[5 + i] == (selected ? (duty < 0 ? -duty : duty) : 0));
        assert(u16(report + 9 + 2 * i) == (selected ? 392 : 0));
    }
    assert(report[17] == uint8_t(End::timeout) && report[18] == 1);
}

void test_stop_faults_and_watchdog() {
    for (auto reason : {End::stop, End::disconnect, End::watchdog, End::ack_fault}) {
        Rig rig;
        assert(rig.command(DRIVE, 100, 50, 4, 1000) == OK);
        assert(rig.step(100) && rig.pwm.pins[5] == 24);
        if (reason == End::watchdog) {
            assert(!rig.gate.tick(399));
            assert(rig.gate.tick(400));
        } else if (reason == End::stop) {
            assert(rig.command(STOP, 101) == OK);
        }
        rig.stop(reason, reason == End::watchdog ? 400 : 101);
        assert(rig.run.end == reason && rig.run.stopped);
        assert(rig.command(ARM, 401) == NOT_READY);
    }

    for (bool readback_failure : {false, true}) {
        Rig rig;
        assert(rig.command(DRIVE, 100, 255, 8, 500) == OK);
        assert(rig.step(100));
        assert(rig.pwm.sample() && rig.run.peak[3] == 0);
        if (readback_failure) rig.pwm.bad_read = CONFIG[3].reverse_pin;
        else rig.pwm.bad_write = CONFIG[3].reverse_pin;
        assert(!rig.step(110) && rig.outputs.faulted());
        rig.stop(End::pwm_fault, 110);
        assert(!rig.run.stopped);
        assert(!rig.outputs.set({0, 0, 0, 255}));
    }

    Rig early;
    assert(early.command(DRIVE, 100, 50, 1, 500) == OK && early.step(100));
    early.pwm.wait_completed = false;
    early.stop(End::stop, 110);
    assert(!early.run.stopped);

    Rig arm_only;
    assert(!arm_only.gate.tick(599) && arm_only.gate.tick(600));
    arm_only.stop(End::watchdog, 600);
    assert(arm_only.command(ARM, 601) == NOT_READY);
}

void test_invalid_and_changed_requests() {
    for (uint8_t mask : {0, 3, 6, 12, 16, 255}) {
        Rig invalid;
        assert(invalid.command(DRIVE, 100, 50, mask, 500) == BAD_FRAME && invalid.gate.fault);
    }
    for (int duty : {0, -256, 256}) {
        Rig invalid;
        assert(invalid.command(DRIVE, 100, duty, 1, 500) == BAD_FRAME && invalid.gate.fault);
    }
    for (int duration : {499, 10001}) {
        Rig invalid;
        assert(invalid.command(DRIVE, 100, 50, 1, duration) == BAD_FRAME && invalid.gate.fault);
    }
    Rig wrong_mode;
    assert(wrong_mode.command(DRIVE, 100, 50, 1, 500, CMD_SIZE) == BAD_FRAME);
    Rig changed;
    assert(changed.command(DRIVE, 100, 50, 1, 500) == OK && changed.step(100));
    assert(changed.command(DRIVE, 101, 50, 2, 500) == NOT_READY);
    changed.stop(End::fault, 101);
    Rig changed_duration;
    assert(changed_duration.command(DRIVE, 100, 50, 1, 500) == OK && changed_duration.step(100));
    assert(changed_duration.command(DRIVE, 101, 50, 1, 10000) == NOT_READY);
    changed_duration.stop(End::fault, 101);
    Rig bad_stop;
    assert(bad_stop.command(DRIVE, 100, 50, 1, 500) == OK && bad_stop.step(100));
    assert(bad_stop.command(STOP, 101, 0, 0, 0, CMD_SIZE) == BAD_FRAME && !bad_stop.gate.armed);
    bad_stop.stop(End::fault, 101);
}
void test_long_pulse_expiry() {
    constexpr uint32_t start = UINT32_MAX - 500;
    Rig rig(start);
    for (uint32_t t = 0; t < 10000; t += 10) {
        if (t % 50 == 0) assert(rig.command(DRIVE, start + t, 150, 15, 10000) == OK);
        assert(!rig.gate.tick(start + t));
        assert(!rig.run.expired(start + t));
        assert(rig.step(start + t));
    }
    assert(rig.run.expired(start + 10000));
    rig.stop(End::timeout, start + 10000);
    assert(rig.command(ARM, start + 10001) == NOT_READY);
    assert(rig.command(DRIVE, start + 10002, 150, 15, 10000) == NOT_READY);
}
} // namespace

int main() {
    for (uint8_t mask : {1, 2, 4, 8, 5, 10, 15})
        for (int duty : {1, -1, 255, -255}) verify_bench_mask(mask, duty);
    test_stop_faults_and_watchdog();
    test_invalid_and_changed_requests();
    test_long_pulse_expiry();
    std::puts("PASS BENCH isolation, signed PWM readback, fixed deadline, 10000 ms limit, STOP, watchdog and fault latch");
}
