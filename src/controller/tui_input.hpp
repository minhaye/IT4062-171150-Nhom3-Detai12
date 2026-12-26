#pragma once

// tui_input.hpp — pure, I/O-free logic of the Controller terminal UI (--tui).
//
// An ordinary Linux/SSH terminal reports key PRESSES (and OS auto-repeat) but never key release or focus. So
// "holding an arrow" is modelled as a bounded lease that only a FRESH arrow event can renew: when events stop
// the request returns to neutral by itself, and the Controller's operator-idle timer then ends in STOP. Nothing
// latches a direction, publishing/telemetry never counts as human activity, and the lease is never lengthened
// to hide key-repeat gaps (OS repeat delay may make motion pulse; --input-lease-ms tunes it within 100..1000).

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vctl::controller::tui {

using Clock = std::chrono::steady_clock;

enum class Key : std::uint8_t {
    Up, Down, Left, Right,
    DriveUp, DriveDown, DriveLeft, DriveRight,
    ToggleCalibration,
    Unstop, Stop, PowerUp, PowerDown, Quit
};

enum class UiMode : std::uint8_t { Drive, Calibration };

inline bool is_arrow(Key key) noexcept {
    return key == Key::Up || key == Key::Down || key == Key::Left || key == Key::Right;
}

inline bool is_wasd(Key key) noexcept {
    return key == Key::DriveUp || key == Key::DriveDown ||
           key == Key::DriveLeft || key == Key::DriveRight;
}

inline bool is_drive_key(Key key, bool calibration_mode) noexcept {
    return is_wasd(key) || (!calibration_mode && is_arrow(key));
}

// Byte stream -> keys. Only a COMPLETE, recognised sequence yields an arrow; fragments, unknown escape
// sequences, modified arrows (e.g. Ctrl+Arrow), Alt-keys and garbage are consumed silently and never move the car.
class KeyDecoder {
public:
    static constexpr std::chrono::milliseconds SEQUENCE_TIMEOUT{50};   // a lone/incomplete ESC is dropped after this
    static constexpr std::size_t MAX_CSI_BYTES = 16;                    // longer garbage is abandoned, not buffered

    void feed(const std::uint8_t* data, std::size_t size, Clock::time_point now, std::vector<Key>& out) {
        for (std::size_t i = 0; i < size; ++i) byte(data[i], now, out);
    }
    // Drops an escape sequence that did not complete in time (a bare ESC key is deliberately not a command).
    void tick(Clock::time_point now) noexcept {
        if (state_ != State::Ground && now - since_ >= SEQUENCE_TIMEOUT) reset();
    }
    bool pending() const noexcept { return state_ != State::Ground; }
    std::optional<Clock::time_point> deadline() const noexcept {
        if (state_ == State::Ground) return std::nullopt;
        return since_ + SEQUENCE_TIMEOUT;
    }

private:
    enum class State : std::uint8_t { Ground, Esc, Csi, CsiDiscard, Ss3 };

    void reset() noexcept { state_ = State::Ground; csi_len_ = 0; csi_plain_ = true; }

    void byte(std::uint8_t b, Clock::time_point now, std::vector<Key>& out) {
        if (state_ != State::Ground) since_ = now;
        switch (state_) {
        case State::Ground:
            if (b == 0x1b) { state_ = State::Esc; since_ = now; return; }
            switch (b) {
            case 'w': case 'W': out.push_back(Key::DriveUp); break;
            case 's': case 'S': out.push_back(Key::DriveDown); break;
            case 'a': case 'A': out.push_back(Key::DriveLeft); break;
            case 'd': case 'D': out.push_back(Key::DriveRight); break;
            case 'c': case 'C': out.push_back(Key::ToggleCalibration); break;
            case 'r': case 'R': out.push_back(Key::Unstop); break;
            case ' ': case 'x': case 'X': out.push_back(Key::Stop); break;
            case '+': case '=': out.push_back(Key::PowerUp); break;
            case '-': case '_': out.push_back(Key::PowerDown); break;
            case 'q': case 'Q': out.push_back(Key::Quit); break;
            default: break;                                   // everything else (including raw 0x00..0x1f) is ignored
            }
            return;
        case State::Esc:
            if (b == '[') { state_ = State::Csi; csi_len_ = 0; csi_plain_ = true; }
            else if (b == 'O') state_ = State::Ss3;
            else if (b == 0x1b) { state_ = State::Esc; }       // ESC ESC: restart, still no command
            else reset();                                      // Alt+key or anything else: consumed, no effect
            return;
        case State::Ss3:
            if (const auto arrow = arrow_for(b)) out.push_back(*arrow);
            reset();
            return;
        case State::Csi:
            if (b >= 0x40 && b <= 0x7e) {                      // final byte
                // Only an UNMODIFIED arrow (no parameters) is a command; "1;5A" (Ctrl+Up) etc. are ignored.
                if (csi_plain_) if (const auto arrow = arrow_for(b)) out.push_back(*arrow);
                reset();
            } else if (b >= 0x20 && b <= 0x3f) {
                if (++csi_len_ <= MAX_CSI_BYTES) csi_plain_ = false;
                else state_ = State::CsiDiscard;               // over-long: consume until final byte, never act
            } else if (b == 0x1b) {
                reset(); state_ = State::Esc; since_ = now;
            } else {
                reset();                                       // invalid: abandon, never act on it
            }
            return;
        case State::CsiDiscard:
            if (b == 0x1b) { reset(); state_ = State::Esc; since_ = now; }
            else if ((b >= 0x40 && b <= 0x7e) || b < 0x20 || b == 0x7f) reset();
            return;
        }
    }
    static std::optional<Key> arrow_for(std::uint8_t b) noexcept {
        switch (b) {
        case 'A': return Key::Up;
        case 'B': return Key::Down;
        case 'C': return Key::Right;
        case 'D': return Key::Left;
        default: return std::nullopt;
        }
    }

    State state_ = State::Ground;
    Clock::time_point since_{};
    std::size_t csi_len_ = 0;
    bool csi_plain_ = true;
};

struct Axes {
    int throttle = 0;
    int steering = 0;
    bool operator==(const Axes& o) const noexcept { return throttle == o.throttle && steering == o.steering; }
};

enum class Direction : std::uint8_t { None, Forward, Reverse, Left, Right, Conflict };

// Operator intent from arrow events: up (p,0), down (-p,0), left (0,-p), right (0,p) with shared power p.
// The request is non-neutral only while a fresh arrow event keeps the lease alive.
class DriveIntent {
public:
    static constexpr int MIN_POWER = 30, MAX_POWER = 100, POWER_STEP = 5, DEFAULT_POWER = 30;

    explicit DriveIntent(std::chrono::milliseconds lease = std::chrono::milliseconds(300), int power = DEFAULT_POWER)
        : lease_(lease), power_(std::clamp(power, MIN_POWER, MAX_POWER)) {}

    // A fresh human arrow event. Same direction renews the lease; a perpendicular direction replaces it;
    // the OPPOSITE of the live direction is a conflict: neutral, and it stays neutral until events stop.
    void arrow(Key key, Clock::time_point now) {
        if (!is_arrow(key) && !is_wasd(key)) return;
        const Direction next = direction_of(key);
        deadline_ = now + lease_;
        if (direction_ == Direction::None) direction_ = next;
        else if (direction_ == Direction::Conflict || direction_ == next) { /* stay / renew */ }
        else if (opposite(direction_, next)) direction_ = Direction::Conflict;
        else direction_ = next;
    }
    // +/- only while stationary (no live direction and not in a conflict): power never changes a moving request.
    bool change_power(Key key) {
        if (direction_ != Direction::None || (key != Key::PowerUp && key != Key::PowerDown)) return false;
        const int next = std::clamp(power_ + (key == Key::PowerUp ? POWER_STEP : -POWER_STEP), MIN_POWER, MAX_POWER);
        const bool changed = next != power_;
        power_ = next;
        return changed;
    }
    // STOP, UNSTOP, quit, disconnect: nothing may remain pending.
    void clear() noexcept { direction_ = Direction::None; deadline_.reset(); }
    // Returns true when the request just fell back to neutral because no fresh event arrived in time.
    bool tick(Clock::time_point now) noexcept {
        if (direction_ != Direction::None && deadline_ && now >= *deadline_) { clear(); return true; }
        return false;
    }

    Axes axes() const noexcept {
        switch (direction_) {
        case Direction::Forward: return {power_, 0};
        case Direction::Reverse: return {-power_, 0};
        case Direction::Left: return {0, -power_};
        case Direction::Right: return {0, power_};
        default: return {0, 0};
        }
    }
    Direction direction() const noexcept { return direction_; }
    bool live() const noexcept { return direction_ != Direction::None; }
    int power() const noexcept { return power_; }
    std::optional<Clock::time_point> deadline() const noexcept { return direction_ == Direction::None ? std::nullopt : deadline_; }
    std::chrono::milliseconds lease() const noexcept { return lease_; }

private:
    static Direction direction_of(Key key) noexcept {
        switch (key) {
        case Key::Up: case Key::DriveUp: return Direction::Forward;
        case Key::Down: case Key::DriveDown: return Direction::Reverse;
        case Key::Left: case Key::DriveLeft: return Direction::Left;
        default: return Direction::Right;
        }
    }
    static bool opposite(Direction a, Direction b) noexcept {
        return (a == Direction::Forward && b == Direction::Reverse) || (a == Direction::Reverse && b == Direction::Forward) ||
               (a == Direction::Left && b == Direction::Right) || (a == Direction::Right && b == Direction::Left);
    }

    std::chrono::milliseconds lease_;
    int power_;
    Direction direction_ = Direction::None;
    std::optional<Clock::time_point> deadline_;
};

class CalibrationUiState {
public:
    static constexpr int MIN_GAIN = 50;
    static constexpr int MAX_GAIN = 100;

    UiMode mode = UiMode::Drive;
    std::size_t selected_motor = 0;
    std::array<int, 4> confirmed_gains{{100, 100, 100, 100}};
    std::array<int, 4> desired_gains{{100, 100, 100, 100}};
    bool device_confirmed = false;
    bool manager_connected = false;
    std::uint32_t revision = 1;
    std::uint64_t next_req_id = 1;
    std::uint64_t pending_req_id = 0;
    std::string ble_state = "DISCONNECTED";
    std::string apply_state = "IDLE";
    std::string apply_error;
    std::string save_state = "IDLE";
    std::string save_error;
    std::string github_sync = "DISABLED";
    std::string vm_sync = "DISABLED";
    std::string sync_error;

    UiMode toggle_mode() noexcept {
        mode = (mode == UiMode::Drive) ? UiMode::Calibration : UiMode::Drive;
        return mode;
    }

    void select_prev() noexcept {
        selected_motor = (selected_motor + 3) % 4;
    }

    void select_next() noexcept {
        selected_motor = (selected_motor + 1) % 4;
    }

    bool adjust_selected(int delta) noexcept {
        const int cur = desired_gains[selected_motor];
        const int next = std::clamp(cur + delta, MIN_GAIN, MAX_GAIN);
        if (next == cur) return false;
        desired_gains[selected_motor] = next;
        apply_state = "PENDING";
        apply_error.clear();
        return true;
    }

    std::uint64_t allocate_req_id() noexcept {
        pending_req_id = next_req_id++;
        return pending_req_id;
    }

    void on_remote_state(std::uint64_t req_id,
                         const std::array<int, 4>& gains,
                         const std::array<int, 4>& desired,
                         std::uint32_t rev,
                         bool confirmed,
                         const std::string& ble,
                         const std::string& apply_st,
                         const std::string& apply_err,
                         const std::string& save_st,
                         const std::string& save_err,
                         const std::string& gh_sync,
                         const std::string& vm_s,
                         const std::string& sync_err) {
        confirmed_gains = gains;
        revision = rev;
        device_confirmed = confirmed;
        ble_state = ble;
        apply_state = apply_st;
        apply_error = apply_err;
        save_state = save_st;
        save_error = save_err;
        github_sync = gh_sync;
        vm_sync = vm_s;
        sync_error = sync_err;
        if (req_id >= pending_req_id || apply_st != "PENDING") {
            desired_gains = (apply_st == "REJECTED") ? gains : desired;
            if (req_id >= pending_req_id) pending_req_id = 0;
        }
    }
};

} // namespace vctl::controller::tui
