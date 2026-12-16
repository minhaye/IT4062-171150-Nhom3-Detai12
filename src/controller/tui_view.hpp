#pragma once

// tui_view.hpp — pure rendering and event capture for the Controller terminal UI (--tui). No terminal I/O here.
//
// The screen shows only what the Controller really knows: its own request (intent), the Agent's genuine
// VEHICLE_STATUS and the genuine telemetry (accepted axes, not measured speed). Unknown or stale data is labelled,
// never rendered as zero or as a confirmed stop. No battery/speed/location is ever invented.

#include "tui_input.hpp"

#include <cstddef>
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

inline std::string render(const ViewModel& v, std::size_t width = 100) {
    const auto fit = [&](const std::string& s) { return EventLog::cut_utf8(s, width); };
    std::string out = "\x1b[H";
    const auto line = [&](const std::string& s) { out += fit(s); out += "\x1b[K\r\n"; };

    line("IT4062 - VEHICLE CONTROLLER (terminal UI)");
    line("Server: " + v.connection + (v.server.empty() ? "" : " (" + v.server + ")") +
         "    Peer: " + (v.peer_online ? "ONLINE" : "OFFLINE") + "    Client: " + v.client_id);

    std::string permission = v.operator_state;
    if (v.operator_state == "stopped") permission = "STOPPED (locked; press R to UNSTOP)";
    else if (v.operator_state == "waiting_unstop_result") permission = "WAITING FOR UNSTOP RESULT";
    else if (v.operator_state == "armed_wait_input") permission = "ARMED locally (press an arrow)";
    else if (v.operator_state == "publishing") permission = "ARMED locally, publishing";
    std::string vehicle = "unknown (no VEHICLE_STATUS)";
    if (v.status_valid) {
        vehicle = std::string(v.status_mode == 1 ? "CONTROLLED" : "SAFE") + " [" + reason_name(v.status_reason) + "]";
        // VEHICLE_STATUS is event-driven (not periodic): an old status is normal, so its age is never "stale".
    }
    line("Permission: " + permission + "    Vehicle status: " + vehicle);
    line("BLE ARM: unknown over VCTL. See bridge log for the physical demo.");

    line(std::string("Requested: ") + direction_name(v.direction) + "    Power: " + std::to_string(v.power) +
         "%    Throttle: " + std::to_string(v.requested.throttle) + "    Steering: " +
         std::to_string(v.requested.steering));

    if (!v.telemetry_valid) {
        line("Telemetry: none (accepted state UNKNOWN, not zero)");
    } else {
        std::string tel = "Telemetry: seq=" + std::to_string(v.tel_seq) + "  accepted axes=" +
                          std::to_string(v.tel_throttle) + "," + std::to_string(v.tel_steering) +
                          "  last control seq=" + std::to_string(v.tel_control_seq) +
                          "  age=" + std::to_string(v.tel_age_ms) + " ms";
        if (v.tel_age_ms > STALE_AFTER_MS) tel += "  STALE";
        line(tel);
    }
    line("Requested = your local intent. Accepted axes = commanded, not measured speed or stopping.");
    line("Keys: arrows drive (a fresh key event renews ~" + std::to_string(v.lease_ms) +
         " ms; no key release is reported) | R UNSTOP | SPACE/X STOP | +/- power (neutral feedback) | Q quit");
    line("Events:");
    for (const auto& e : v.events) line("  " + e);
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
