#pragma once

#include <algorithm>
#include <array>
#include "control_gate.h"
#include "src/it4062_drive/motor_outputs.h"

namespace car {
constexpr size_t BENCH_CMD_SIZE = 8, BENCH_ACK_SIZE = 19;
constexpr uint16_t BENCH_MIN_MS = 500, BENCH_MAX_MS = 10000;

enum class End : uint8_t { none, stop, timeout, watchdog, disconnect, fault, ack_fault, pwm_fault };

constexpr bool bench_mask(uint8_t mask) {
    return mask == 1 || mask == 2 || mask == 4 || mask == 8 ||
           mask == 5 || mask == 10 || mask == 15;
}

// A single immutable pulse per BLE connection. DRIVE refreshes the Gate lease
// but never extends the first DRIVE's deadline. A terminal run requires reconnect.
struct BenchRun {
    uint8_t mask = 0;
    int duty = 0;
    uint16_t duration = 0;
    uint32_t started = 0;
    End end = End::none;
    bool stopped = false;
    std::array<uint8_t, 4> peak{};
    std::array<uint16_t, 4> nonzero_ms{};
    std::array<uint32_t, 4> on_since{};
    std::array<int, 8> pins{};

    uint8_t command(Gate& gate, const uint8_t* p, size_t size, uint32_t now, uint32_t received) {
        if (size != BENCH_CMD_SIZE) {
            gate.fail();
            return BAD_FRAME;
        }
        const uint8_t op = p[0];
        const int requested = signed16(p + 3);
        const uint8_t selection = p[5];
        const uint16_t limit = u16(p + 6);
        if (op == DRIVE ? (!bench_mask(selection) || !requested || requested < -255 ||
                           requested > 255 || limit < BENCH_MIN_MS || limit > BENCH_MAX_MS)
                        : (requested || selection || limit)) {
            gate.fail();
            return BAD_FRAME;
        }
        if ((end != End::none && op != STOP) ||
            (op == DRIVE && mask && (selection != mask || requested != duty || limit != duration))) {
            gate.fail();
            return NOT_READY;
        }

        const uint16_t encoded = static_cast<uint16_t>(requested);
        const uint8_t lo = uint8_t(encoded), hi = uint8_t(encoded >> 8);
        const uint8_t mapped[CMD_SIZE] = {op, p[1], p[2],
            uint8_t(selection & 5 ? lo : 0), uint8_t(selection & 5 ? hi : 0),
            uint8_t(selection & 10 ? lo : 0), uint8_t(selection & 10 ? hi : 0)};
        const auto status = gate.command(mapped, sizeof(mapped), now, received);
        if (status == OK && op == DRIVE && !mask) {
            mask = selection;
            duty = requested;
            duration = limit;
            started = received;
            stopped = false;
        }
        return status;
    }

    bool finish(End reason, bool zeroed) {
        stopped = zeroed;
        if (end != End::none || reason == End::none) return false;
        end = reason;
        return true;
    }

    bool expired(uint32_t now) const { return mask && end == End::none && now - started >= duration; }

    void observe(size_t pin, int readback, uint32_t now) {
        const size_t motor = pin / 2;
        const bool was_on = pins[pin] || pins[pin ^ 1];
        pins[pin] = readback;
        const int applied = std::max(pins[pin], pins[pin ^ 1]);
        if (applied && !was_on) on_since[motor] = now;
        if (!applied && was_on) nonzero_ms[motor] += uint16_t(now - on_since[motor]);
        if (applied > peak[motor]) peak[motor] = uint8_t(applied);
    }

    bool reached(const Duties& targets) const {
        for (size_t i = 0; i < targets.size(); ++i)
            if (pins[2 * i] - pins[2 * i + 1] != targets[i]) return false;
        return true;
    }

    void append_report(uint8_t* reply) const {
        for (size_t i = 0; i < peak.size(); ++i) {
            reply[5 + i] = peak[i];
            reply[9 + 2 * i] = uint8_t(nonzero_ms[i]);
            reply[10 + 2 * i] = uint8_t(nonzero_ms[i] >> 8);
        }
        reply[17] = uint8_t(end);
        reply[18] = stopped;
    }
};

template<class Pwm>
class BenchPwm : public Pwm {
public:
    BenchPwm(BenchRun& run, Motors motors) : run_(run), motors_(motors) {}

    bool write(int pin, int duty) {
        if (!Pwm::write(pin, duty)) return false;
        const size_t index = pin_index(pin);
        if (index == expected_.size()) return false;
        if (expected_[index] != duty) {
            expected_[index] = duty;
            changed_at_ = Pwm::now_us();
            settling_ = true;
        }
        return true;
    }

    bool sample() {
        if (settling_ && Pwm::now_us() - changed_at_ < SETTLE_US) return true;
        settling_ = false;
        bool matches = true;
        const auto now = Pwm::now();
        for (size_t i = 0; i < motors_.size(); ++i) {
            matches = sample_pin(2 * i, motors_[i].forward_pin, now) && matches;
            matches = sample_pin(2 * i + 1, motors_[i].reverse_pin, now) && matches;
        }
        return matches;
    }

    bool confirm_zero() {
        // The zero writes are already issued. Before reporting STOP, allow the
        // peripheral to latch them. During a DRIVE, sample() never waits.
        if (settling_) {
            const auto elapsed = Pwm::now_us() - changed_at_;
            if (elapsed < SETTLE_US) Pwm::wait_us(SETTLE_US - elapsed);
        }
        return sample() && !settling_;
    }

    void fallback_low(int pin) {
        Pwm::fallback_low(pin);
        const auto index = pin_index(pin);
        if (index == expected_.size()) return;
        expected_[index] = 0;
        // Close the observed interval. STOP remains unverified when the
        // peripheral failed and the GPIO fallback had to take over.
        run_.observe(index, 0, Pwm::now());
    }

private:
    // LEDC applies a duty update on the next PWM cycle. Use two cycles so
    // a write followed immediately by ledcRead() cannot cause a false fault.
    static constexpr uint32_t SETTLE_US = 2000000 / PWM_FREQ;

    size_t pin_index(int pin) const {
        for (size_t i = 0; i < motors_.size(); ++i) {
            if (pin == motors_[i].forward_pin) return 2 * i;
            if (pin == motors_[i].reverse_pin) return 2 * i + 1;
        }
        return expected_.size();
    }

    bool sample_pin(size_t index, int pin, uint32_t now) {
        const int raw = Pwm::read(pin);
        // ESP32 LEDC represents full-on as 2^PWM_RES.
        const int readback = raw == MAX_DUTY + 1 ? MAX_DUTY : raw;
        run_.observe(index, std::max(0, std::min(readback, MAX_DUTY)), now);
        return readback == expected_[index];
    }

    BenchRun& run_;
    Motors motors_;
    std::array<int, 8> expected_{};
    uint32_t changed_at_ = 0;
    bool settling_ = false;
};
} // namespace car
