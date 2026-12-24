#pragma once

// tui_view.hpp — pure rendering and event capture for the Controller terminal UI (--tui). No terminal I/O here.
//
// The screen shows only what the Controller really knows: its own request (intent), the Agent's genuine
// VEHICLE_STATUS and the genuine telemetry (accepted axes, not measured speed). Unknown or stale data is labelled,
// never rendered as zero or as a confirmed stop. No battery/speed/location is ever invented.

#include "tui_input.hpp"

#include <algorithm>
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

inline std::string render(const ViewModel& v, std::size_t width = 100) {
    const auto fit = [&](const std::string& s) { return EventLog::cut_utf8(s, width); };
    std::string out = "\x1b[H";
    const auto line = [&](const std::string& s) { out += fit(s); out += "\x1b[K\r\n"; };

    line("============================================================");
    line("                  VCTL - PHYSICAL VEHICLE");
    line("============================================================");
    line(" SERVER          : " + server_label(v.connection) +
         (v.server.empty() ? "" : " (" + v.server + ")") + "  [" + v.client_id + "]");
    line(std::string(" VEHICLE AGENT   : ") + (v.peer_online ? "ONLINE" : "OFFLINE"));

    std::string permission = v.operator_state;
    if (v.operator_state == "stopped") permission = "STOPPED (locked; press R to UNSTOP)";
    else if (v.operator_state == "waiting_unstop_result") permission = "WAITING FOR UNSTOP RESULT";
    else if (v.operator_state == "armed_wait_input") permission = "ARMED locally (press W/A/S/D or arrow)";
    else if (v.operator_state == "publishing") permission = "ARMED locally, publishing";
    line(" OPERATOR        : " + permission);

    std::string vehicle = "UNKNOWN (no VEHICLE_STATUS)";
    if (v.status_valid) {
        vehicle = std::string(v.status_mode == 1 ? "CONTROLLED" : "SAFE") + " [" + reason_name(v.status_reason) + "]";
    }
    line(" CONTROL STATE   : " + vehicle);
    line(" BLE DEVICE      : UNKNOWN OVER VCTL (see bridge log)");
    line("");
    line(" DRIVE");
    line(" Power           : " + std::to_string(v.power) + "%  " + power_bar(v.power));
    line(std::string(" Direction       : ") + direction_name(v.direction));
    line("");

    const bool stale = v.telemetry_valid && v.tel_age_ms > STALE_AFTER_MS;
    std::string m1 = " ---", m2 = " ---", m3 = " ---", m4 = " ---";
    std::string motor_hdr = " MOTOR COMMANDS (accepted UNKNOWN, NOT zero)";
    if (!v.peer_online) {
        motor_hdr = " MOTOR COMMANDS (OFFLINE - accepted UNKNOWN)";
    } else if (v.telemetry_valid) {
        const auto d = mix_side_duties(static_cast<int>(v.tel_throttle), static_cast<int>(v.tel_steering));
        m1 = format_signed_duty(d.left);
        m2 = format_signed_duty(d.right);
        m3 = format_signed_duty(d.left);
        m4 = format_signed_duty(d.right);
        motor_hdr = stale ? " MOTOR COMMANDS (STALE accepted-derived, NOT measured PWM)"
                          : " MOTOR COMMANDS (accepted-derived, NOT measured PWM)";
    }
    auto pad_col = [](const std::string& s) {
        std::string r = s;
        while (r.size() < 6) r.push_back(' ');
        return r;
    };
    line(motor_hdr);
    line("                  FRONT");
    line("          M1                M2");
    line("         " + pad_col(m1) + "            " + pad_col(m2));
    line("          M3                M4");
    line("         " + pad_col(m3) + "            " + pad_col(m4));
    line("                   REAR");
    line("");
    line(" Requested axes  : Throttle=" + std::to_string(v.requested.throttle) +
         "  Steering=" + std::to_string(v.requested.steering) + " (local intent)");
    if (!v.telemetry_valid) {
        line(" Accepted axes   : UNKNOWN (no telemetry; NOT zero)");
        line(" Telemetry age   : UNKNOWN");
    } else {
        line(" Accepted axes   : Throttle=" + std::to_string(v.tel_throttle) +
             "  Steering=" + std::to_string(v.tel_steering) +
             " (seq=" + std::to_string(v.tel_seq) + " ctrl=" + std::to_string(v.tel_control_seq) + ")");
        line(" Telemetry age   : " + std::to_string(v.tel_age_ms) + " ms" + (stale ? "  STALE" : ""));
    }
    line("");
    line("                    W / UP");
    line("      A / LEFT      S / DOWN      D / RIGHT   (lease ~" + std::to_string(v.lease_ms) + " ms)");
    line(" R: UNSTOP | SPACE/X: STOP | +/=: +5% | -/_: -5% | Q: STOP & QUIT");
    line(" Events (latest):");
    const std::size_t start_idx = v.events.size() > 3 ? v.events.size() - 3 : 0;
    for (std::size_t i = start_idx; i < v.events.size(); ++i) line("  " + v.events[i]);
    line("============================================================");
    out += "\x1b[J";
    return out;
}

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
