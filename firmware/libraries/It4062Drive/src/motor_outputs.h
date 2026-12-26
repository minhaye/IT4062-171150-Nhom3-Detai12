#pragma once

#include <array>
#include <cstdint>

#define IT4062_PINMAP_LEGACY_DEFAULT 0
#define IT4062_PINMAP_DEVKITC_ALT    1
#define IT4062_PINMAP_PHYSICAL_FINAL 2

#ifndef IT4062_PINMAP
#ifdef IT4062_ALT_PINMAP
#if IT4062_ALT_PINMAP == 1
#define IT4062_PINMAP IT4062_PINMAP_DEVKITC_ALT
#elif IT4062_ALT_PINMAP == 0
#define IT4062_PINMAP IT4062_PINMAP_LEGACY_DEFAULT
#else
#error "IT4062_ALT_PINMAP must be 0 or 1"
#endif
#else
#define IT4062_PINMAP IT4062_PINMAP_PHYSICAL_FINAL
#endif
#else
#ifdef IT4062_ALT_PINMAP
#if (IT4062_ALT_PINMAP == 1 && IT4062_PINMAP != IT4062_PINMAP_DEVKITC_ALT) || \
    (IT4062_ALT_PINMAP == 0 && IT4062_PINMAP != IT4062_PINMAP_LEGACY_DEFAULT)
#error "Conflicting IT4062_PINMAP and IT4062_ALT_PINMAP"
#endif
#if IT4062_ALT_PINMAP != 0 && IT4062_ALT_PINMAP != 1
#error "IT4062_ALT_PINMAP must be 0 or 1"
#endif
#endif
#endif

#if IT4062_PINMAP != IT4062_PINMAP_LEGACY_DEFAULT && \
    IT4062_PINMAP != IT4062_PINMAP_DEVKITC_ALT && \
    IT4062_PINMAP != IT4062_PINMAP_PHYSICAL_FINAL
#error "IT4062_PINMAP must be 0 (legacy), 1 (devkitc alt), or 2 (physical final)"
#endif

// Centralized motor direction signs (+1 or -1). Change here and regenerate
// bundled sketch headers with `python3 firmware/sync_drive_headers.py`, or
// override via -DIT4062_DIR_M1=... at compile time.
#ifndef IT4062_DIR_M1
#define IT4062_DIR_M1 +1
#endif
#ifndef IT4062_DIR_M2
#define IT4062_DIR_M2 +1
#endif
#ifndef IT4062_DIR_M3
#define IT4062_DIR_M3 +1
#endif
#ifndef IT4062_DIR_M4
#define IT4062_DIR_M4 +1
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
using Gains = std::array<std::uint8_t, 4>;

constexpr std::uint8_t MIN_GAIN_PERCENT = 50;
constexpr std::uint8_t MAX_GAIN_PERCENT = 100;
constexpr Gains NEUTRAL_GAINS{{100, 100, 100, 100}};

constexpr bool valid_gain(int gain) {
    return gain >= MIN_GAIN_PERCENT && gain <= MAX_GAIN_PERCENT;
}

constexpr bool valid_gains(const Gains& gains) {
    return valid_gain(gains[0]) && valid_gain(gains[1]) &&
           valid_gain(gains[2]) && valid_gain(gains[3]);
}

constexpr int scale_calibrated_duty(int duty, std::uint8_t gain_percent) {
    if (duty == 0) return 0;
    const int clamped_gain = gain_percent < MIN_GAIN_PERCENT ? MIN_GAIN_PERCENT :
        (gain_percent > MAX_GAIN_PERCENT ? MAX_GAIN_PERCENT : gain_percent);
    const int mag = duty < 0 ? -duty : duty;
    const int scaled = (mag * clamped_gain + 50) / 100;
    const int bounded = scaled > MAX_DUTY ? MAX_DUTY : scaled;
    return duty < 0 ? -bounded : bounded;
}

#if IT4062_PINMAP == IT4062_PINMAP_PHYSICAL_FINAL
// Confirmed final physical vehicle ESP32-S3-N16R8 wiring:
//   M1 (front-left,  DRV8833 #1 OUT1/OUT2): IN1=GPIO4,  IN2=GPIO5
//   M2 (front-right, DRV8833 #1 OUT3/OUT4): IN3=GPIO6,  IN4=GPIO7
//   M3 (rear-left,   DRV8833 #2 OUT1/OUT2): IN1=GPIO12, IN2=GPIO11
//   M4 (rear-right,  DRV8833 #2 OUT3/OUT4): IN3=GPIO10, IN4=GPIO9
constexpr int PIN_M1_FWD = 4,  PIN_M1_REV = 5;
constexpr int PIN_M2_FWD = 6,  PIN_M2_REV = 7;
constexpr int PIN_M3_FWD = 12, PIN_M3_REV = 11;
constexpr int PIN_M4_FWD = 10, PIN_M4_REV = 9;
#elif IT4062_PINMAP == IT4062_PINMAP_DEVKITC_ALT
// Alternative ESP32-S3 DevKitC mapping (board variant with RGB LED on GPIO38).
constexpr int PIN_M1_FWD = 4,  PIN_M1_REV = 5;
constexpr int PIN_M2_FWD = 13, PIN_M2_REV = 14;
constexpr int PIN_M3_FWD = 1,  PIN_M3_REV = 2;
constexpr int PIN_M4_FWD = 48, PIN_M4_REV = 47;
#else
// Historical default ESP32-S3 mapping.
constexpr int PIN_M1_FWD = 4,  PIN_M1_REV = 5;
constexpr int PIN_M2_FWD = 6,  PIN_M2_REV = 7;
constexpr int PIN_M3_FWD = 8,  PIN_M3_REV = 9;
constexpr int PIN_M4_FWD = 10, PIN_M4_REV = 11;
#endif

constexpr bool valid_sign(int sign) { return sign == 1 || sign == -1; }

constexpr int DIR_M1 = IT4062_DIR_M1;
constexpr int DIR_M2 = IT4062_DIR_M2;
constexpr int DIR_M3 = IT4062_DIR_M3;
constexpr int DIR_M4 = IT4062_DIR_M4;
static_assert(valid_sign(DIR_M1) && valid_sign(DIR_M2) &&
              valid_sign(DIR_M3) && valid_sign(DIR_M4),
              "Motor direction signs must be +1 or -1");

constexpr Motors make_motors(int dir_m1, int dir_m2, int dir_m3, int dir_m4) {
    return Motors{{
        {PIN_M1_FWD, PIN_M1_REV, true,  dir_m1}, // M1 left, DRV8833 #1 A
        {PIN_M2_FWD, PIN_M2_REV, false, dir_m2}, // M2 right, DRV8833 #1 B
        {PIN_M3_FWD, PIN_M3_REV, true,  dir_m3}, // M3 left, DRV8833 #2 A
        {PIN_M4_FWD, PIN_M4_REV, false, dir_m4}  // M4 right, DRV8833 #2 B
    }};
}

constexpr Motors make_default_motors() {
    return make_motors(DIR_M1, DIR_M2, DIR_M3, DIR_M4);
}

constexpr Duties mapped_duties(const Motors& motors, int left, int right, unsigned mask = 15,
                             const Gains& gains = NEUTRAL_GAINS) {
    Duties duties{};
    for (std::size_t i = 0; i < motors.size(); ++i) {
        if (mask & (1U << i)) {
            const int raw = (motors[i].left ? left : right) * motors[i].sign;
            duties[i] = scale_calibrated_duty(raw, gains[i]);
        }
    }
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
        current_duties_ = Duties{};
        return outputs_.zero();
    }

    bool service(std::uint32_t now, int left, int right, unsigned mask = 15,
                 const Gains& gains = NEUTRAL_GAINS) {
        if (!(left || right)) return !(left_ || right_) || stop(now);
        const bool reversing = left_ * left < 0 || right_ * right < 0 ||
            (!left_ && last_left_ * left < 0 && now - left_zero_at_ < DEAD_MS) ||
            (!right_ && last_right_ * right < 0 && now - right_zero_at_ < DEAD_MS);
        if (reversing) return !(left_ || right_) || stop(now);
        if (!(left_ || right_) && now - neutral_at_ < DEAD_MS) return true;
        if (now - last_step_ < STEP_MS) return true;
        const int next_left = approach(left_, left);
        const int next_right = approach(right_, right);
        const Duties target_duties = mapped_duties(motors_, next_left, next_right, mask, gains);
        Duties next_duties{};
        for (std::size_t i = 0; i < motors_.size(); ++i) {
            next_duties[i] = approach(current_duties_[i], target_duties[i]);
        }
        if (next_left == left_ && next_right == right_ && next_duties == current_duties_) return true;
        last_step_ = now;
        if (!outputs_.set(next_duties)) return false;
        current_duties_ = next_duties;
        record(next_left, now, left_, last_left_, left_zero_at_);
        record(next_right, now, right_, last_right_, right_zero_at_);
        return true;
    }

    bool reached(int left, int right) const { return left_ == left && right_ == right; }

    bool reached(int left, int right, unsigned mask, const Gains& gains) const {
        return left_ == left && right_ == right &&
               current_duties_ == mapped_duties(motors_, left, right, mask, gains);
    }

    const Duties& current_duties() const { return current_duties_; }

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
    Duties current_duties_{};
    int left_ = 0, right_ = 0, last_left_ = 0, last_right_ = 0;
    std::uint32_t left_zero_at_ = 0, right_zero_at_ = 0;
    std::uint32_t neutral_at_ = 0, last_step_ = 0;
};
} // namespace car
