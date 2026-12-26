// Unit tests for the pure Controller terminal-UI logic (P10 unit part): key decoding, lease/power/conflict
// intent, event capture and rendering. No terminal, socket or Controller process is involved.
#include "controller/tui_input.hpp"
#include "controller/tui_view.hpp"

#include <iostream>
#include <ostream>

using namespace vctl::controller::tui;
using namespace std::chrono_literals;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { ++failures; std::cerr << "FAIL: " << what << "\n"; }
}
#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__)

const Clock::time_point T0{};
std::vector<Key> decode(KeyDecoder& d, const std::string& bytes, Clock::time_point now = T0) {
    std::vector<Key> out;
    d.feed(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), now, out);
    return out;
}
bool same(const std::vector<Key>& a, std::initializer_list<Key> b) { return a == std::vector<Key>(b); }

void test_keys() {
    KeyDecoder d;
    CHECK(same(decode(d, "\x1b[A\x1b[B\x1b[C\x1b[D"), {Key::Up, Key::Down, Key::Right, Key::Left}));
    CHECK(same(decode(d, "\x1bOA\x1bOB\x1bOC\x1bOD"), {Key::Up, Key::Down, Key::Right, Key::Left}));   // application mode
    CHECK(same(decode(d, "wasdWASD"), {Key::DriveUp, Key::DriveLeft, Key::DriveDown, Key::DriveRight,
                                         Key::DriveUp, Key::DriveLeft, Key::DriveDown, Key::DriveRight}));
    CHECK(same(decode(d, "cC"), {Key::ToggleCalibration, Key::ToggleCalibration}));
    CHECK(same(decode(d, "rR"), {Key::Unstop, Key::Unstop}));
    CHECK(same(decode(d, " xX"), {Key::Stop, Key::Stop, Key::Stop}));
    CHECK(same(decode(d, "+=-_"), {Key::PowerUp, Key::PowerUp, Key::PowerDown, Key::PowerDown}));
    CHECK(same(decode(d, "qQ"), {Key::Quit, Key::Quit}));
    CHECK(same(decode(d, "q\x1b[Arw"), {Key::Quit, Key::Up, Key::Unstop, Key::DriveUp}));
    CHECK(same(decode(d, "befghijklmnoptuvyz0123456789"), {}));          // unmapped letters: no effect
    std::cout << "PASS TUI keys: WASD + arrows (CSI+SS3), C, R, SPACE/X, +/-, Q, mixed order\n";
}

void test_fragments_and_garbage() {
    KeyDecoder d;
    // Fragments never produce a key, only the completed sequence does (split across reads).
    CHECK(decode(d, "\x1b").empty() && d.pending());
    CHECK(decode(d, "[", T0 + 5ms).empty() && d.pending());
    CHECK(same(decode(d, "A", T0 + 10ms), {Key::Up}) && !d.pending());
    // A bare/incomplete ESC times out and is NOT a command; a late "[B" afterwards is plain text (B is unmapped).
    CHECK(decode(d, "\x1b", T0 + 100ms).empty());
    d.tick(T0 + 100ms + KeyDecoder::SEQUENCE_TIMEOUT);
    CHECK(!d.pending());
    CHECK(decode(d, "[", T0 + 200ms).empty() && decode(d, "B", T0 + 200ms).empty());
    // ESC then a non-bracket byte (Alt+key / Alt+WASD) is consumed without effect; so is ESC ESC [ A.
    CHECK(decode(d, "\x1b" "q\x1b" "w\x1b" "a\x1b" "s\x1b" "d").empty() && !d.pending());
    CHECK(same(decode(d, "\x1b\x1b[A"), {Key::Up}));
    // Modified arrows, other CSI keys and over-long garbage never move the car.
    CHECK(decode(d, "\x1b[1;5A\x1b[1;2B\x1b[2~\x1b[3~\x1b[5C\x1b[Z\x1b[<0;1;1M").empty());
    CHECK(decode(d, "\x1b[" + std::string(40, '1') + "A").empty());
    CHECK(decode(d, std::string("\x00\x01\x03\x07\x1f\x7f\x80\xc3\xff", 9)).empty());
    CHECK(same(decode(d, "\x1b[\x01\x1b[B"), {Key::Down}));                    // control byte aborts, next arrow still works
    // Pending sequence reports a deadline; an arrow still decodes after recovery.
    decode(d, "\x1b", T0 + 300ms);
    CHECK(d.deadline() && *d.deadline() == T0 + 300ms + KeyDecoder::SEQUENCE_TIMEOUT);
    d.tick(T0 + 400ms);
    CHECK(same(decode(d, "\x1b[C", T0 + 410ms), {Key::Right}));
    std::cout << "PASS TUI fragments: split reads, ESC timeout, Alt, modified/over-long/garbage never act\n";
}

void test_intent_mapping_and_lease() {
    DriveIntent i(300ms);
    CHECK(i.power() == 30 && !i.live() && i.axes() == Axes{0, 0} && !i.deadline());
    i.arrow(Key::Up, T0);        CHECK(i.axes() == Axes{30, 0} && i.direction() == Direction::Forward);
    i.clear(); i.arrow(Key::Down, T0);  CHECK(i.axes() == Axes{-30, 0});
    i.clear(); i.arrow(Key::Left, T0);  CHECK(i.axes() == Axes{0, -30});
    i.clear(); i.arrow(Key::Right, T0); CHECK(i.axes() == Axes{0, 30});
    i.clear();
    // Lease: only a fresh event keeps it alive; no event, no motion.
    i.arrow(Key::Up, T0);
    CHECK(!i.tick(T0 + 299ms) && i.live() && i.axes() == Axes{30, 0});
    CHECK(i.tick(T0 + 300ms) && !i.live() && i.axes() == Axes{0, 0} && !i.deadline());
    CHECK(!i.tick(T0 + 900ms));                                                // already neutral: nothing to report
    i.arrow(Key::Up, T0 + 1000ms); i.arrow(Key::Up, T0 + 1200ms);             // key repeat renews
    CHECK(!i.tick(T0 + 1450ms) && i.live() && i.deadline() && *i.deadline() == T0 + 1500ms);
    CHECK(i.tick(T0 + 1500ms) && i.axes() == Axes{0, 0});
    // Perpendicular change replaces; non-arrow keys never move.
    i.arrow(Key::Up, T0 + 2000ms); i.arrow(Key::Left, T0 + 2010ms);
    CHECK(i.direction() == Direction::Left && i.axes() == Axes{0, -30});
    i.clear(); i.arrow(Key::Unstop, T0); i.arrow(Key::Stop, T0); i.arrow(Key::PowerUp, T0);
    CHECK(!i.live() && i.axes() == Axes{0, 0});
    std::cout << "PASS TUI intent: direction mapping, lease expiry to neutral, renewal only by fresh events\n";
}

void test_conflict_and_power() {
    DriveIntent i(300ms);
    i.arrow(Key::Up, T0); i.arrow(Key::Down, T0 + 50ms);              // opposite of the live direction
    CHECK(i.direction() == Direction::Conflict && i.axes() == Axes{0, 0} && i.live());
    i.arrow(Key::Up, T0 + 200ms);                                      // still conflicting: stays neutral, renews
    CHECK(i.direction() == Direction::Conflict && i.axes() == Axes{0, 0});
    CHECK(!i.tick(T0 + 450ms) && i.tick(T0 + 500ms) && !i.live());     // released: neutral, then ordinary again
    i.arrow(Key::Right, T0 + 600ms);
    CHECK(i.axes() == Axes{0, 30});
    i.arrow(Key::Left, T0 + 650ms); CHECK(i.direction() == Direction::Conflict && i.axes() == Axes{0, 0});
    i.clear();

    // Power: +/- only while stationary, step 5, clamp 30..100, never changes a moving request.
    DriveIntent p(300ms);
    CHECK(p.power() == 30 && p.change_power(Key::PowerUp) && p.power() == 35);
    for (int n = 0; n < 20; ++n) p.change_power(Key::PowerUp);
    CHECK(p.power() == 100 && !p.change_power(Key::PowerUp));
    for (int n = 0; n < 20; ++n) p.change_power(Key::PowerDown);
    CHECK(p.power() == 30 && !p.change_power(Key::PowerDown));
    CHECK(DriveIntent(300ms, 5).power() == 30 && DriveIntent(300ms, 500).power() == 100);
    p.change_power(Key::PowerUp);                                      // 35
    p.arrow(Key::Up, T0);
    CHECK(!p.change_power(Key::PowerUp) && p.power() == 35 && p.axes() == Axes{35, 0});
    p.tick(T0 + 300ms);
    CHECK(p.change_power(Key::PowerUp) && p.power() == 40);
    p.arrow(Key::Up, T0 + 1000ms); p.arrow(Key::Down, T0 + 1010ms);
    CHECK(!p.change_power(Key::PowerDown) && p.power() == 40);        // no change during a conflict either
    CHECK(!p.change_power(Key::Up));
    std::cout << "PASS TUI conflict neutral until release; power step/clamp, only while stationary\n";
}

void test_event_log() {
    EventLog log;
    std::ostream os(&log);
    os << "first line\nsecond";
    CHECK(log.events().size() == 1 && log.events().back() == "first line");   // partial line not committed yet
    os << " line\r\n\n   \n\x1b[2Jinjected\x1b[31m red\n";
    CHECK(log.events().size() == 3);
    CHECK(log.events()[1] == "second line");
    CHECK(log.events()[2] == "[2Jinjected[31m red");                          // ESC stripped: no terminal injection
    for (int n = 0; n < 20; ++n) os << "event " << n << "\n";
    CHECK(log.events().size() == EventLog::MAX_EVENTS && log.events().back() == "event 19");
    const auto generation = log.generation();
    os << std::string(1000, 'z') << "\n";
    CHECK(log.events().back().size() == EventLog::MAX_LINE && log.generation() == generation + 1);
    std::string utf8;
    for (int n = 0; n < 200; ++n) utf8 += "\xc3\xa9";                         // 'e' with acute, 2 bytes each
    os << utf8 << "\n";
    const auto& cut = log.events().back();
    CHECK(cut.size() <= EventLog::MAX_LINE && cut.size() % 2 == 0 && cut.substr(0, 2) == "\xc3\xa9");
    os << "tab\there\n";
    CHECK(log.events().back() == "tab here");
    std::cout << "PASS TUI event log: line splitting, escape stripping, bounded, UTF-8-safe cut\n";
}

void test_render() {
    CHECK(mix_side_duties(30, 0).left == 76 && mix_side_duties(30, 0).right == 76);
    CHECK(mix_side_duties(60, 0).left == 153 && mix_side_duties(60, 0).right == 153);
    CHECK(mix_side_duties(0, -30).left == -76 && mix_side_duties(0, -30).right == 76);
    CHECK(mix_side_duties(0, 50).left == 127 && mix_side_duties(0, 50).right == -127);

    ViewModel v;
    v.client_id = "ctl_01"; v.server = "127.0.0.1:9001";
    const auto bare = strip_ansi(render(v));
    CHECK(bare.find("SERVER          : DISCONNECTED") != std::string::npos);
    CHECK(bare.find("VEHICLE AGENT   : OFFLINE") != std::string::npos);
    CHECK(bare.find("CONTROL STATE   : UNKNOWN (no VEHICLE_STATUS)") != std::string::npos);
    CHECK(bare.find("STOPPED (locked; press R to UNSTOP)") != std::string::npos);
    CHECK(bare.find("Direction       : NEUTRAL") != std::string::npos);
    CHECK(bare.find("MOTOR COMMANDS (OFFLINE - accepted UNKNOWN)") != std::string::npos);
    CHECK(bare.find("Accepted axes   : UNKNOWN (no telemetry; NOT zero)") != std::string::npos);

    v.connection = "authenticated"; v.peer_online = true; v.operator_state = "publishing";
    v.status_valid = true; v.status_mode = 1; v.status_reason = 3; v.status_age_ms = 40;
    v.telemetry_valid = false;
    v.requested = {0, -30}; v.direction = Direction::Left; v.power = 30;
    auto unknown_tel = strip_ansi(render(v));
    CHECK(unknown_tel.find("SERVER          : CONNECTED") != std::string::npos);
    CHECK(unknown_tel.find("VEHICLE AGENT   : ONLINE") != std::string::npos);
    CHECK(unknown_tel.find("MOTOR COMMANDS (accepted UNKNOWN, NOT zero)") != std::string::npos);

    v.telemetry_valid = true; v.tel_seq = 123; v.tel_throttle = 60; v.tel_steering = 0; v.tel_control_seq = 45; v.tel_age_ms = 42;
    auto text = strip_ansi(render(v));
    CHECK(text.find("Direction       : LEFT") != std::string::npos);
    CHECK(text.find("Requested axes  : Throttle=0  Steering=-30 (local intent)") != std::string::npos);
    CHECK(text.find("Accepted axes   : Throttle=60  Steering=0") != std::string::npos);
    CHECK(text.find("MOTOR COMMANDS (accepted-derived, NOT measured PWM)") != std::string::npos);
    CHECK(text.find("+153") != std::string::npos);
    CHECK(text.find("CONTROLLED [FRESH_CONTROL]") != std::string::npos && text.find("STALE") == std::string::npos);
    CHECK(text.find("ARMED locally, publishing") != std::string::npos);

    v.tel_age_ms = 900; v.status_age_ms = 900;
    text = strip_ansi(render(v));
    CHECK(text.find("STALE") != std::string::npos && text.find("STALE 900") == std::string::npos);   // only telemetry ages
    CHECK(text.find("MOTOR COMMANDS (STALE accepted-derived, NOT measured PWM)") != std::string::npos);
    v.status_mode = 0; v.status_reason = 4; v.status_age_ms = 5;
    CHECK(strip_ansi(render(v)).find("SAFE [EXPLICIT_STOP]") != std::string::npos);
    v.status_reason = 99;
    CHECK(strip_ansi(render(v)).find("[UNKNOWN]") != std::string::npos);

    v.events = {"first", "second \xc3\xa9"};
    const auto framed = render(v, 40, 18);
    CHECK(framed.rfind("\x1b[H", 0) == 0 && framed.size() >= 3 && framed.substr(framed.size() - 3) == "\x1b[J");
    CHECK(framed.find("\x1b[1;36m") != std::string::npos);
    CHECK(framed.find("\x1b[1;31m") != std::string::npos);
    CHECK(render(v, 80, 24, false).find("\x1b[1;") == std::string::npos);
    CHECK(strip_ansi(framed).find("  second") != std::string::npos);
    const auto fits = [&](std::size_t width, std::size_t height) {
        const auto plain = strip_ansi(render(v, width, height));
        std::size_t start = 0, lines = 0;
        while (start < plain.size()) {
            const auto end = plain.find('\n', start);
            CHECK(plain.substr(start, end - start).size() < width);
            ++lines; start = end == std::string::npos ? plain.size() : end + 1;
        }
        CHECK(lines <= height);
        CHECK(!plain.empty() && plain.back() != '\n');
        CHECK(plain.find("STOP") != std::string::npos);
    };
    fits(40, 18);
    fits(80, 24);
    fits(32, 8);
    fits(18, 3);
    fits(100, 12);

    // Idle feedback sequences/ages should not force redraws.
    v.tel_age_ms = 40;
    const auto steady = render(v);
    v.tel_seq += 1; v.tel_control_seq += 1; v.tel_age_ms = 490;
    CHECK(render(v) == steady);
    v.tel_age_ms = 501;
    CHECK(render(v) != steady);
    v.peer_online = false;
    const auto offline = strip_ansi(render(v));
    CHECK(offline.find("Accepted axes   : UNKNOWN") != std::string::npos);
    CHECK(offline.find("+153") == std::string::npos);
    std::cout << "PASS TUI render: colors, viewport bounds, no last-row scroll, stale/offline feedback and stable idle frame\n";
}

void test_calibration_ui_state_and_render() {
    CalibrationUiState cal;
    CHECK(cal.mode == UiMode::Drive && cal.selected_motor == 0);
    CHECK(cal.toggle_mode() == UiMode::Calibration);
    cal.select_prev();
    CHECK(cal.selected_motor == 3);
    cal.select_next();
    CHECK(cal.selected_motor == 0);
    CHECK(cal.adjust_selected(-1) && cal.desired_gains[0] == 99);
    for (int n = 0; n < 60; ++n) cal.adjust_selected(-1);
    CHECK(cal.desired_gains[0] == 50 && !cal.adjust_selected(-1));
    for (int n = 0; n < 60; ++n) cal.adjust_selected(1);
    CHECK(cal.desired_gains[0] == 100 && !cal.adjust_selected(1));

    CHECK(is_drive_key(Key::DriveUp, false) && is_drive_key(Key::DriveUp, true));
    CHECK(is_drive_key(Key::Up, false) && !is_drive_key(Key::Up, true));
    CHECK(scale_calibrated_duty(76, 50) == 38 && scale_calibrated_duty(0, 50) == 0);

    ViewModel v;
    v.client_id = "ctl_01";
    v.connection = "authenticated";
    v.peer_online = true;
    v.telemetry_valid = true;
    v.tel_throttle = 30;
    v.cal_enabled = true;
    v.cal_connected = true;
    v.cal_device_confirmed = true;
    v.ble_state = "CONNECTED";
    v.ui_mode = UiMode::Calibration;
    v.selected_motor = 1;
    v.gains = {100, 90, 95, 80};
    v.desired_gains = {100, 90, 95, 80};
    v.cal_apply_state = "APPLIED";
    v.cal_save_state = "LOCAL_SAVED";
    v.github_sync = "SYNCED";
    v.vm_sync = "SYNCED";
    const auto cal_text = strip_ansi(render(v, 100, 24));
    CHECK(cal_text.find("CALIBRATION") != std::string::npos);
    CHECK(cal_text.find("BLE: CONNECTED") != std::string::npos);
    CHECK(cal_text.find("> M2") != std::string::npos);
    CHECK(cal_text.find("APPLIED / LOCAL_SAVED") != std::string::npos);
    CHECK(cal_text.find("GitHub: SYNCED | VM: SYNCED") != std::string::npos);
    CHECK(cal_text.find("WASD: Drive") != std::string::npos);
    std::cout << "PASS TUI calibration: mode toggle, motor wraparound, gain bounds, derived PWM and status render\n";
}

void test_frame_output() {
    FrameOutput out;
    std::string stream;
    int calls = 0;
    auto write = [&](const char* data, std::size_t size) {
        ++calls;
        const auto n = calls == 1 ? std::size_t(2) : size;
        stream.append(data, n);
        return static_cast<long>(n);
    };
    const std::string a = "\x1b[Hframe A\x1b[J", b = "\x1b[Hframe B\x1b[J";
    CHECK(!out.update(a, write));          // ANSI command intentionally split
    CHECK(stream == a.substr(0, 2));
    CHECK(!out.update(b, write));          // finish A, never interleave B
    CHECK(stream == a);
    CHECK(out.update(b, write));
    CHECK(stream == a + b);
    CHECK(out.update(b, write));           // unchanged frame suppressed
    CHECK(calls == 3);
    FrameOutput blocked;
    auto eagain = [](const char*, std::size_t) { return -1L; };
    CHECK(!blocked.update(a, eagain));
    stream.clear();
    CHECK(blocked.update(b, write));       // fully unsent A replaced by B
    CHECK(stream == b);
    std::cout << "PASS TUI frame output: partial write, no interleaving, backpressure coalescing, deduplication\n";
}

} // namespace

int main() {
    test_keys();
    test_fragments_and_garbage();
    test_intent_mapping_and_lease();
    test_conflict_and_power();
    test_event_log();
    test_render();
    test_calibration_ui_state_and_render();
    test_frame_output();
    if (failures) { std::cerr << "test_tui: " << failures << " FAILED\n"; return 1; }
    std::cout << "test_tui: ALL PASSED (pure logic, no terminal)\n";
    return 0;
}
