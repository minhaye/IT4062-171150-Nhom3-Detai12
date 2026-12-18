#pragma once

#include "motor_outputs.h"

namespace car {
constexpr int INVALID_SELECTION = 5;

inline int parse_selection(const char* input, std::size_t size) {
    if (size == 1 && input[0] >= '0' && input[0] <= '4') return input[0] - '0';
    if (size == 2 && input[0] == '-' && input[1] >= '1' && input[1] <= '4')
        return '0' - input[1];
    return INVALID_SELECTION;
}

template<class Outputs>
class CalibrationPulse {
public:
    static constexpr std::uint32_t PULSE_MS = 500;
    static constexpr int DUTY = 64;

    explicit CalibrationPulse(Outputs& outputs) : outputs_(outputs) {}

    bool select(int motor, std::uint32_t now) {
        if (motor == 0 || motor < -4 || motor > 4 || active_) {
            stop(now);
            return motor == 0 && !outputs_.faulted();
        }
        if (outputs_.faulted() || (has_stopped_ && now - stopped_at_ < DEAD_MS)) return false;
        Duties duties{};
        duties[static_cast<std::size_t>((motor < 0 ? -motor : motor) - 1)] = motor < 0 ? -DUTY : DUTY;
        if (!outputs_.set(duties)) return false;
        active_ = true;
        started_at_ = now;
        return true;
    }

    void service(std::uint32_t now) {
        if (active_ && now - started_at_ >= PULSE_MS) stop(now);
    }

private:
    void stop(std::uint32_t now) {
        outputs_.zero();
        if (active_) {
            stopped_at_ = now;
            has_stopped_ = true;
        }
        active_ = false;
    }

    Outputs& outputs_;
    bool active_ = false, has_stopped_ = false;
    std::uint32_t started_at_ = 0, stopped_at_ = 0;
};
} // namespace car
