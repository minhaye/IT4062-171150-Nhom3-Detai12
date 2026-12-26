#pragma once

// tui_view.hpp — pure rendering and event capture for the Controller terminal UI (--tui). No terminal I/O here.
//
// The screen shows only what the Controller really knows: its own request (intent), the Agent's genuine
// VEHICLE_STATUS and the genuine telemetry (accepted axes, not measured speed). Unknown or stale data is labelled,
// never rendered as zero or as a confirmed stop. No battery/speed/location is ever invented.

#include "tui_input.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <streambuf>
#include <string>
#include <utility>
#include <vector>

namespace vctl::controller::tui {

// Captures everything the existing Controller code prints to cout/cerr (in TUI mode both are redirected here),
// keeping only the last few meaningful lines. Control characters (including ESC) are stripped so no text can
// inject terminal escape sequences.
class EventLog final : public std::streambuf {
public:
    static constexpr std::size_t MAX_EVENTS = 8, MAX_LINE = 160, MAX_PARTIAL = 512;

    const std::deque<std::string>& events() const noexcept { return events_; }
    std::uint64_t generation() const noexcept { return generation_; }

protected:
    int_type overflow(int_type ch) override {
        if (traits_type::eq_int_type(ch, traits_type::eof())) return traits_type::not_eof(ch);
        put(static_cast<char>(ch));
        return ch;
    }
    std::streamsize xsputn(const char* data, std::streamsize count) override {
        for (std::streamsize i = 0; i < count; ++i) put(data[i]);
        return count;
    }

private:
    void put(char c) {
        if (c == '\n') { commit(); return; }
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f) { if (c == '\t' && partial_.size() < MAX_PARTIAL) partial_ += ' '; return; }
        if (partial_.size() < MAX_PARTIAL) partial_ += c;
    }
    void commit() {
        std::size_t a = partial_.find_first_not_of(' ');
        if (a != std::string::npos) {
            std::string line = partial_.substr(a, partial_.find_last_not_of(' ') - a + 1);
            if (line.size() > MAX_LINE) line = cut_utf8(line, MAX_LINE);
            events_.push_back(std::move(line));
            if (events_.size() > MAX_EVENTS) events_.pop_front();
            ++generation_;
        }
        partial_.clear();
    }
public:
    // Truncates to at most `limit` bytes without splitting a UTF-8 sequence.
    static std::string cut_utf8(const std::string& text, std::size_t limit) {
        if (text.size() <= limit) return text;
        std::size_t end = limit;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
        return text.substr(0, end);
    }

private:
    std::deque<std::string> events_;
    std::string partial_;
    std::uint64_t generation_ = 0;
};

struct ViewModel {
    std::string client_id, server;
    std::string connection = "disconnected";
    bool peer_online = false;
    std::string operator_state = "stopped";   // Controller-local state: NOT measured hardware arming
    bool status_valid = false;
    unsigned status_mode = 0, status_reason = 0;
    long long status_age_ms = 0;
    bool telemetry_valid = false;
    long long tel_seq = 0, tel_throttle = 0, tel_steering = 0, tel_control_seq = 0, tel_age_ms = 0;
    Axes requested;
    int power = DriveIntent::DEFAULT_POWER;
    Direction direction = Direction::None;
    long long lease_ms = 300;
    UiMode ui_mode = UiMode::Drive;
    std::size_t selected_motor = 0;
    std::array<int, 4> gains{{100, 100, 100, 100}};
    std::array<int, 4> desired_gains{{100, 100, 100, 100}};
    bool cal_enabled = false;
    bool cal_connected = false;
    bool cal_device_confirmed = false;
    std::uint32_t cal_revision = 1;
    std::string ble_state = "DISCONNECTED";
    std::string cal_apply_state = "IDLE";
    std::string cal_apply_error;
    std::string cal_save_state = "IDLE";
    std::string cal_save_error;
    std::string github_sync = "DISABLED";
    std::string vm_sync = "DISABLED";
    std::string sync_error;
    std::vector<std::string> events;
};

inline const char* direction_name(Direction d) noexcept {
    switch (d) {
    case Direction::Forward: return "FORWARD";
    case Direction::Reverse: return "REVERSE";
    case Direction::Left: return "LEFT";
    case Direction::Right: return "RIGHT";
    case Direction::Conflict: return "CONFLICT (neutral until keys are released)";
    default: return "NEUTRAL";
    }
}

inline const char* reason_name(unsigned reason) noexcept {
    static const char* const names[] = {"NONE", "AUTHENTICATED", "WAITING_FOR_CONTROL", "FRESH_CONTROL",
                                        "EXPLICIT_STOP", "CONTROL_TIMEOUT", "BACKEND_FAULT"};
    return reason < 7 ? names[reason] : "UNKNOWN";
}

constexpr long long STALE_AFTER_MS = 500;   // vehicle feedback older than this is shown as STALE

struct DerivedSideDuties {
    int left = 0;
    int right = 0;
};

// Matches PhysicalBackend::mix exactly (mode Z: M1=M3=left, M2=M4=right).
inline DerivedSideDuties mix_side_duties(int throttle, int steering) noexcept {
    const auto clamp_axis = [](int v) { return std::max(-100, std::min(100, v)); };
    const auto scale_duty = [](int v) {
        const int magnitude = v < 0 ? -v : v;
        const int scaled = magnitude * 255;
        int result = scaled / 100;
        if (scaled % 100 > 50) ++result;
        return v < 0 ? -result : result;
    };
    return {scale_duty(clamp_axis(throttle + steering)), scale_duty(clamp_axis(throttle - steering))};
}

// Matches firmware scale_calibrated_duty exactly (integer rounding, 0 -> 0).
inline int scale_calibrated_duty(int duty, int gain_percent) noexcept {
    if (duty == 0) return 0;
    const int clamped_gain = std::max(CalibrationUiState::MIN_GAIN, std::min(CalibrationUiState::MAX_GAIN, gain_percent));
    const int mag = duty < 0 ? -duty : duty;
    const int scaled = (mag * clamped_gain + 50) / 100;
    const int bounded = std::min(255, scaled);
    return duty < 0 ? -bounded : bounded;
}

inline std::string format_signed_duty(int duty) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%+d", duty);
    return std::string(buf);
}

inline std::string power_bar(int power) {
    const int clamped = std::max(0, std::min(100, power));
    const int filled = (clamped * 20) / 100;
    return "[" + std::string(static_cast<std::size_t>(filled), '#') +
           std::string(static_cast<std::size_t>(20 - filled), '-') + "]";
}

inline std::string server_label(const std::string& connection) {
    if (connection == "authenticated") return "CONNECTED";
    if (connection == "authenticating") return "AUTHENTICATING";
    if (connection == "connecting") return "CONNECTING";
    return "DISCONNECTED";
}

// Keep the display within the real viewport, leaving the last column unused
// so terminals with delayed wrap do not scroll. Never clear the entire screen
// between frames; the last row has no newline.
inline std::string render(const ViewModel& v, std::size_t width = 100,
                          std::size_t height = 24, bool color = true) {
    width = std::clamp<std::size_t>(width, 1, 100);
    height = std::clamp<std::size_t>(height, 1, 24);
    const std::size_t usable = width - 1;
    const bool compact = usable < 64;
    const char* cyan = "\x1b[1;36m";
    const char* green = "\x1b[1;32m";
    const char* yellow = "\x1b[1;33m";
    const char* red = "\x1b[1;31m";
    const char* dim = "\x1b[2m";
    const char* white = "\x1b[1m";
    const char* reset = "\x1b[0m";
    std::string out = "\x1b[H";
    std::size_t rows = 0;
    const auto line = [&](const std::string& s, const char* style = "") {
        if (rows >= height) return;
        if (rows++) out += "\r\n";
        if (color && *style) out += style;
        out += EventLog::cut_utf8(s, usable);
        if (color && *style) out += reset;
        out += "\x1b[K";
    };
    const auto separator = [&]() {
        line(std::string(usable, '-'), dim);
    };

    const bool connected = v.connection == "authenticated";
    const bool stale = v.telemetry_valid && v.tel_age_ms > STALE_AFTER_MS;
    const bool feedback = v.peer_online && v.telemetry_valid;
    const bool controlled = v.status_valid && v.status_mode == 1 && v.peer_online;
    const auto status_tone = !v.peer_online ? red : !v.status_valid ? yellow :
        v.status_reason == 6 ? red : controlled ? green : yellow;

    std::string permission = v.operator_state;
    if (v.operator_state == "stopped") permission = "STOPPED (locked; press R to UNSTOP)";
    else if (v.operator_state == "waiting_unstop_result") permission = "WAITING FOR UNSTOP RESULT";
    else if (v.operator_state == "armed_wait_input") permission = "ARMED locally (press W/A/S/D or arrow)";
    else if (v.operator_state == "publishing") permission = "ARMED locally, publishing";

    std::string vehicle = "UNKNOWN (no VEHICLE_STATUS)";
    if (v.status_valid && !v.peer_online) vehicle = "UNKNOWN (peer offline)";
    else if (v.status_valid) {
        vehicle = std::string(v.status_mode == 1 ? "CONTROLLED" : "SAFE") + " [" + reason_name(v.status_reason) + "]";
    }
    const std::string direction = direction_name(v.direction);
    const std::string power = std::to_string(v.power) + "%  " + power_bar(v.power);
    const auto power_tone = v.power >= 80 ? yellow : cyan;

    const bool calibration_mode = v.ui_mode == UiMode::Calibration;
    const char* mode_label = calibration_mode ? "CALIBRATION" : "DRIVE";

    // Prioritize STOP/status/controls when the user shrinks the terminal.
    if (height < 12 || width < 32) {
        line("SPACE: STOP | Q: QUIT", red);
        line(std::string("SERVER: ") + server_label(v.connection) +
             "  AGENT: " + (v.peer_online ? "ONLINE" : "OFFLINE") + " [" + mode_label + "]",
             connected && v.peer_online ? green : red);
        line("STATE: " + vehicle, status_tone);
        line("OPERATOR: " + permission, v.operator_state == "stopped" ? red : yellow);
        line("POWER: " + std::to_string(v.power) + "%  " + direction, power_tone);
        if (calibration_mode) {
            line("WASD: Drive | Arrows: Gain/Motor | C: Drive", white);
        } else {
            line("WASD / arrows | R: UNSTOP | C: Cal | +/-", white);
        }
        if (!feedback) line("Accepted commands: UNKNOWN, NOT zero", yellow);
        else line(stale ? "Accepted commands: STALE" : "Accepted commands: FRESH", stale ? yellow : green);
        line("Resize terminal for motor dashboard.", dim);
        out += "\x1b[J";
        return out;
    }

    line(std::string(" VCTL - PHYSICAL VEHICLE          ") + mode_label, calibration_mode ? yellow : cyan);
    line(" SERVER          : " + server_label(v.connection) +
         (compact || v.server.empty() ? "" : " (" + v.server + ")") + "  [" + v.client_id + "]",
         connected ? green : v.connection == "disconnected" ? red : yellow);
    if (v.cal_enabled) {
        const std::string ble_text = v.cal_connected ? v.ble_state : "MANAGER OFFLINE";
        line(std::string(" VEHICLE AGENT   : ") + (v.peer_online ? "ONLINE" : "OFFLINE") +
             "   BLE: " + ble_text,
             (v.peer_online && v.ble_state == "CONNECTED") ? green : yellow);
    } else {
        line(std::string(" VEHICLE AGENT   : ") + (v.peer_online ? "ONLINE" : "OFFLINE"),
             v.peer_online ? green : red);
    }
    line(" CONTROL STATE   : " + vehicle, status_tone);
    line(" OPERATOR        : " + permission, v.operator_state == "stopped" ? red :
         v.operator_state == "waiting_unstop_result" ? yellow : green);
    line(" Power           : " + power, power_tone);
    line(" Direction       : " + direction, v.direction == Direction::Conflict ? yellow : white);
    // Keep the critical key hints in the top 9 rows at every practical size.
    line(" SPACE/X: STOP | R: UNSTOP | Q: STOP & QUIT", red);
    if (calibration_mode) {
        line(" WASD: Drive | Up/Down: Gain +-1% | Left/Right: Motor | C: Drive Mode", white);
    } else {
        line(" WASD / arrows | +/=: +5% | -/_: -5% | C: Calibration Mode", white);
    }

    std::string motor_hdr = " MOTOR COMMANDS (accepted UNKNOWN, NOT zero)";
    std::array<std::string, 4> m_pwm{{"---", "---", "---", "---"}};
    if (!v.peer_online) motor_hdr = " MOTOR COMMANDS (OFFLINE - accepted UNKNOWN)";
    else if (feedback) {
        const auto d = mix_side_duties(static_cast<int>(v.tel_throttle), static_cast<int>(v.tel_steering));
        const int base_duty[4] = {d.left, d.right, d.left, d.right};
        for (std::size_t i = 0; i < 4; ++i) {
            m_pwm[i] = format_signed_duty(scale_calibrated_duty(base_duty[i], v.gains[i]));
        }
        motor_hdr = stale ? " MOTOR COMMANDS (STALE accepted-derived, NOT measured PWM)"
                          : (v.cal_device_confirmed
                             ? " MOTOR COMMANDS (accepted-derived, device-confirmed gain)"
                             : " MOTOR COMMANDS (accepted-derived, NOT measured PWM)");
    }
    if (compact) {
        line(!feedback ? " MOTORS: UNKNOWN (NOT zero)" : stale ? " MOTORS: STALE (derived)" :
             " MOTORS: derived, NOT measured", stale || !feedback ? yellow : cyan);
    } else {
        line(motor_hdr, stale || !feedback ? yellow : cyan);
    }
    auto pad_col = [](std::string r, std::size_t target_len) {
        while (r.size() < target_len) r.push_back(' ');
        return r;
    };
    const auto gain_str = [&](std::size_t i) {
        if (calibration_mode && v.desired_gains[i] != v.gains[i]) {
            return std::to_string(v.desired_gains[i]) + "%*";
        }
        return std::to_string(v.gains[i]) + "%";
    };
    if (height >= 21 && !compact) {
        static const char* const positions[4] = {"Front Left ", "Front Right", "Rear Left  ", "Rear Right "};
        for (std::size_t i = 0; i < 4; ++i) {
            const bool sel = calibration_mode && v.selected_motor == i;
            const std::string prefix = sel ? " > M" : "   M";
            const std::string row_text = prefix + std::to_string(i + 1) + " " + positions[i] +
                                         "  Gain " + pad_col(gain_str(i), 5) + "  PWM " + pad_col(m_pwm[i], 6);
            line(row_text, sel ? cyan : (stale || !feedback ? yellow : green));
        }
    } else {
        const std::string m1_tag = (calibration_mode && v.selected_motor == 0 ? ">M1 " : " M1 ") +
                                   pad_col(m_pwm[0], 5) + "(" + gain_str(0) + ")";
        const std::string m2_tag = (calibration_mode && v.selected_motor == 1 ? ">M2 " : " M2 ") +
                                   pad_col(m_pwm[1], 5) + "(" + gain_str(1) + ")";
        const std::string m3_tag = (calibration_mode && v.selected_motor == 2 ? ">M3 " : " M3 ") +
                                   pad_col(m_pwm[2], 5) + "(" + gain_str(2) + ")";
        const std::string m4_tag = (calibration_mode && v.selected_motor == 3 ? ">M4 " : " M4 ") +
                                   pad_col(m_pwm[3], 5) + "(" + gain_str(3) + ")";
        line(" FRONT   " + m1_tag + " | " + m2_tag, stale || !feedback ? yellow : green);
        line(" REAR    " + m3_tag + " | " + m4_tag, stale || !feedback ? yellow : green);
    }
    if (v.cal_enabled && (calibration_mode || height >= 22)) {
        std::string cfg_line = " Calibration     : " + v.cal_apply_state + " / " + v.cal_save_state +
                               " (rev " + std::to_string(v.cal_revision) + ")";
        if (!v.cal_apply_error.empty()) cfg_line += " [" + v.cal_apply_error + "]";
        else if (!v.cal_save_error.empty()) cfg_line += " [" + v.cal_save_error + "]";
        const char* cfg_tone = (v.cal_apply_state == "REJECTED" || v.cal_apply_state == "UNVERIFIED" ||
                                v.cal_save_state == "SAVE_FAILED") ? red :
                               (v.cal_apply_state == "PENDING") ? yellow : green;
        line(cfg_line, cfg_tone);
        std::string sync_line = " GitHub: " + v.github_sync + " | VM: " + v.vm_sync;
        if (!v.sync_error.empty()) sync_line += " (" + v.sync_error + ")";
        const char* sync_tone = (v.github_sync == "FAILED" || v.vm_sync == "FAILED") ? red :
                                (v.github_sync == "PENDING" || v.github_sync == "SYNCING" ||
                                 v.github_sync == "PR_PENDING") ? yellow : dim;
        line(sync_line, sync_tone);
    }
    line(" Requested axes  : Throttle=" + std::to_string(v.requested.throttle) +
         "  Steering=" + std::to_string(v.requested.steering) + " (local intent)");
    if (!feedback) {
        line(" Accepted axes   : UNKNOWN (no telemetry; NOT zero)", yellow);
        line(" Telemetry age   : UNKNOWN", yellow);
    } else {
        line(" Accepted axes   : Throttle=" + std::to_string(v.tel_throttle) +
             "  Steering=" + std::to_string(v.tel_steering) + (stale ? "  STALE" : ""), stale ? yellow : green);
        // The exact sequence and millisecond ages change even when the
        // vehicle is idle. Display the meaningful freshness boundary instead
        // to avoid repainting unchanged visible state 10 times a second.
        line(stale ? " Telemetry age   : >500 ms (STALE)" : " Telemetry age   : <=500 ms (FRESH)",
             stale ? yellow : dim);
    }
    if (rows + 2 <= height) separator();
    if (!v.events.empty() && rows + 2 <= height) {
        line(" Recent events:", dim);
        const auto count = std::min({std::size_t(3), v.events.size(), height - rows});
        for (std::size_t i = v.events.size() - count; i < v.events.size(); ++i)
            line("  " + v.events[i], dim);
    }
    out += "\x1b[J";
    return out;
}

// One nonblocking write per invocation. Finish an already-partial frame
// before any other frame, otherwise a split ANSI sequence can corrupt the
// display. Unsent frames may be replaced; there is no growing output queue.
// Identical complete frames are skipped.
class FrameOutput {
public:
    template<class Write>
    bool update(const std::string& frame, Write write) {
        if (offset_ == 0) {
            if (frame == last_) { pending_.clear(); return true; }
            pending_ = frame;
        }
        const auto remaining = pending_.size() - offset_;
        const auto written = write(pending_.data() + offset_, remaining);
        if (written > 0 && static_cast<std::size_t>(written) <= remaining)
            offset_ += static_cast<std::size_t>(written);
        if (offset_ != pending_.size()) return false;
        last_ = std::move(pending_);
        pending_.clear();
        offset_ = 0;
        return frame == last_;
    }

private:
    std::string pending_, last_;
    std::size_t offset_ = 0;
};

// Test helper: drops ANSI control sequences so assertions can read the visible text.
inline std::string strip_ansi(const std::string& text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == 0x1b && i + 1 < text.size() && text[i + 1] == '[') {
            i += 2;
            while (i < text.size() && !(text[i] >= 0x40 && text[i] <= 0x7e)) ++i;
        } else if (text[i] == '\r') {
            continue;
        } else {
            out += text[i];
        }
    }
    return out;
}

} // namespace vctl::controller::tui
