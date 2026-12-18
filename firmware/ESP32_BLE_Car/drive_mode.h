#pragma once

#include "session_mailbox.h"

namespace car {
enum class DriveMode : char { none = 0, x = 'X', y = 'Y', z = 'Z' };
constexpr DriveMode DEFAULT_DRIVE_MODE = DriveMode::z;

inline DriveMode parse_drive_mode(int key) {
    switch (key) {
        case 'x': case 'X': return DriveMode::x;
        case 'y': case 'Y': return DriveMode::y;
        case 'z': case 'Z': return DriveMode::z;
        default: return DriveMode::none;
    }
}

struct DriveTarget {
    int left, right;
    unsigned mask;
};

inline DriveTarget drive_target(DriveMode mode, int left, int right) {
    if (mode == DriveMode::z) return {left, right, 0x0f};
    // Turn on the outside wheel only; keep all other logical commands intact.
    if (left == -right) {
        if (left < 0) left = 0;
        if (right < 0) right = 0;
    }
    return {left, right, mode == DriveMode::x ? 0x03U : 0x0cU};
}

// Call under the mailbox lock, after processing any session replacement.
template<class OutputsZero>
bool select_drive_mode(DriveMode& mode, DriveMode requested, const SessionMailbox::Batch& batch,
                       const Gate& gate, bool target_pending, OutputsZero outputs_zero) {
    if (requested == DriveMode::none || batch.owner != SessionMailbox::NONE || batch.pending ||
        gate.armed || gate.left || gate.right || target_pending || !outputs_zero())
        return false;
    mode = requested;
    return true;
}
} // namespace car
