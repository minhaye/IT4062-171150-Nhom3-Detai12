#pragma once

#include <array>
#include <cstdint>

#ifndef IT4062_ALT_PINMAP
#define IT4062_ALT_PINMAP 0
#endif
#if IT4062_ALT_PINMAP != 0 && IT4062_ALT_PINMAP != 1
#error "IT4062_ALT_PINMAP must be 0 or 1"
#endif

namespace car {
constexpr int PWM_FREQ = 1000, PWM_RES = 8, MAX_DUTY = 255;
constexpr std::uint32_t STEP_MS = 10, DEAD_MS = 100;
constexpr int RAMP_STEP = 24;

struct Motor {
    int forward_pin;
    int reverse_pin;
    bool left;
    int sign;
};
using Motors = std::array<Motor, 4>;
using Duties = std::array<int, 4>;

#if IT4062_ALT_PINMAP
// Alternative ESP32-S3 DevKitC mapping (board variant with RGB LED on GPIO38).
constexpr int PIN_M1_FWD = 4,  PIN_M1_REV = 5;
constexpr int PIN_M2_FWD = 13, PIN_M2_REV = 14;
constexpr int PIN_M3_FWD = 1,  PIN_M3_REV = 2;
constexpr int PIN_M4_FWD = 48, PIN_M4_REV = 47;
#else
// Default ESP32-S3 mapping.
constexpr int PIN_M1_FWD = 4,  PIN_M1_REV = 5;
constexpr int PIN_M2_FWD = 6,  PIN_M2_REV = 7;
constexpr int PIN_M3_FWD = 8,  PIN_M3_REV = 9;
constexpr int PIN_M4_FWD = 10, PIN_M4_REV = 11;
#endif

constexpr Motors make_motors(int dir_m1, int dir_m2, int dir_m3, int dir_m4) {
    return Motors{{
        {PIN_M1_FWD, PIN_M1_REV, true,  dir_m1}, // M1 left, DRV8833 #1 A
        {PIN_M2_FWD, PIN_M2_REV, false, dir_m2}, // M2 right, DRV8833 #1 B
        {PIN_M3_FWD, PIN_M3_REV, true,  dir_m3}, // M3 left, DRV8833 #2 A
        {PIN_M4_FWD, PIN_M4_REV, false, dir_m4}  // M4 right, DRV8833 #2 B
    }};
}

constexpr bool valid_sign(int sign) { return sign == 1 || sign == -1; }

constexpr Duties mapped_duties(const Motors& motors, int left, int right, unsigned mask = 15) {
    Duties duties{};
    for (std::size_t i = 0; i < motors.size(); ++i)
        if (mask & (1U << i)) duties[i] = (motors[i].left ? left : right) * motors[i].sign;
    return duties;
}

// The adapter owns the GPIOs. A failed peripheral operation always latches a
// fault, even when the best-effort GPIO fallback drives all pins LOW.
template<class Pwm>
class MotorOutputs {
public:
    MotorOutputs(Pwm& pwm, Motors motors) : pwm_(pwm), motors_(motors) {}

    bool begin() {
        for (const auto& motor : motors_) {
            pwm_.gpio_low(motor.forward_pin);
            pwm_.gpio_low(motor.reverse_pin);
        }
        bool attached_all = true;
        for (const auto& motor : motors_) {
            const bool forward = pwm_.attach(motor.forward_pin);
            const bool reverse = pwm_.attach(motor.reverse_pin);
            attached_all = attached_all && forward && reverse;
        }
        const bool zeroed = zero();
        if (!attached_all && !faulted_) latch_fault();
        return attached_all && zeroed;
    }

    bool zero() {
        bool all_zero = true;
        for (const auto& motor : motors_) {
            const bool forward = pwm_.write(motor.forward_pin, 0);
            const bool reverse = pwm_.write(motor.reverse_pin, 0);
            all_zero = all_zero && forward && reverse;
        }
        if (!all_zero) latch_fault();
        return all_zero && !faulted_;
    }

    bool set(const Duties& duties) {
        if (faulted_) return false;
        for (int duty : duties) {
            if (duty < -MAX_DUTY || duty > MAX_DUTY) {
                latch_fault();
                return false;
            }
        }
        for (std::size_t i = 0; i < motors_.size(); ++i) {
            const auto& motor = motors_[i];
            const int duty = duties[i];
            // Clear the opposing input before writing active duty.
            const int inactive = duty < 0 ? motor.forward_pin : motor.reverse_pin;
            const int active = duty < 0 ? motor.reverse_pin : motor.forward_pin;
            if (!pwm_.write(inactive, 0) || !pwm_.write(active, duty < 0 ? -duty : duty)) {
                latch_fault();
                return false;
            }
        }
        return true;
    }

    bool faulted() const { return faulted_; }

    void latch_fault() {
        faulted_ = true;
        for (const auto& motor : motors_) {
            pwm_.fallback_low(motor.forward_pin);
            pwm_.fallback_low(motor.reverse_pin);
        }
    }

private:
    Pwm& pwm_;
    Motors motors_;
    bool faulted_ = false;
};

template<class Outputs>
class SideRamp {
public:
    SideRamp(Outputs& outputs, Motors motors) : outputs_(outputs), motors_(motors) {}

    bool stop(std::uint32_t now) {
        if (left_ || right_) neutral_at_ = now;
        record(0, now, left_, last_left_, left_zero_at_);
        record(0, now, right_, last_right_, right_zero_at_);
        return outputs_.zero();
    }

    bool service(std::uint32_t now, int left, int right, unsigned mask = 15) {
        if (!(left || right)) return !(left_ || right_) || stop(now);
        const bool reversing = left_ * left < 0 || right_ * right < 0 ||
            (!left_ && last_left_ * left < 0 && now - left_zero_at_ < DEAD_MS) ||
            (!right_ && last_right_ * right < 0 && now - right_zero_at_ < DEAD_MS);
        if (reversing) return !(left_ || right_) || stop(now);
        if (!(left_ || right_) && now - neutral_at_ < DEAD_MS) return true;
        if (now - last_step_ < STEP_MS) return true;
        const int next_left = approach(left_, left);
        const int next_right = approach(right_, right);
        if (next_left == left_ && next_right == right_) return true;
        last_step_ = now;
        if (!outputs_.set(mapped_duties(motors_, next_left, next_right, mask))) return false;
        record(next_left, now, left_, last_left_, left_zero_at_);
        record(next_right, now, right_, last_right_, right_zero_at_);
        return true;
    }

    bool reached(int left, int right) const { return left_ == left && right_ == right; }

    void start(std::uint32_t now) { neutral_at_ = last_step_ = now; }

private:
    static void record(int next, std::uint32_t now, int& current, int& last, std::uint32_t& zero_at) {
        if (next) last = next;
        else if (current) zero_at = now;
        current = next;
    }

    static int approach(int current, int target) {
        if (target - current > RAMP_STEP) return current + RAMP_STEP;
        if (current - target > RAMP_STEP) return current - RAMP_STEP;
        return target;
    }

    Outputs& outputs_;
    Motors motors_;
    int left_ = 0, right_ = 0, last_left_ = 0, last_right_ = 0;
    std::uint32_t left_zero_at_ = 0, right_zero_at_ = 0;
    std::uint32_t neutral_at_ = 0, last_step_ = 0;
};
} // namespace car
