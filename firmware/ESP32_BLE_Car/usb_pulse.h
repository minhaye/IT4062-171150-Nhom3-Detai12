#pragma once

#include "usb_frames.h"

namespace car::usb {
struct Pulse {
    static constexpr uint32_t SHORT_MS = 1000, EXTENDED_MS = 10000;
    uint8_t mask = 0;
    int duty = 0;
    uint32_t duration = 0, started = 0;
    bool moving = false, finished = false;

    bool prepare(const Frame& frame, uint32_t limit) {
        const auto next_mask = frame.payload[0];
        const auto ms = read_le(frame.payload.data() + 1, 4);
        const int next_duty = signed16(frame.payload.data() + 5);
        if (mask || !next_mask || next_mask > 15 || !ms || ms > limit ||
            !next_duty || next_duty < -255 || next_duty > 255) return false;
        mask = next_mask;
        duration = uint32_t(ms);
        duty = next_duty;
        return true;
    }

    bool allows(const uint8_t* command) const {
        if (command[0] == ARM) return mask && !finished;
        if (command[0] != DRIVE) return true;
        return mask && !finished && signed16(command + 3) == duty && signed16(command + 5) == duty;
    }

    void refresh(uint32_t now) {
        if (moving) return;
        moving = true;
        started = now;
    }

    bool expire(uint32_t now) {
        if (!moving || finished || now - started < duration) return false;
        finished = true;
        return true;
    }
};
} // namespace car::usb
