#include <cassert>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

#include "src/controller/command.hpp"
#include "src/controller/hmac_sha256.hpp"
#include "src/controller/input_authority.hpp"
#include "src/controller/state_machine.hpp"
#include "src/controller/tx_scheduler.hpp"
#include "vctl/frame_parser.hpp"
#include "controller_sequence_fixture.hpp"

#ifdef NDEBUG
#error Controller safety tests require assertions enabled
#endif

using namespace vctl::controller;

// Các bài kiểm thử hồi quy kỳ vọng cấp phát thành công. Giữ nguyên mọi assertion DTO
// ban đầu và bổ sung yêu cầu factory mới cũng phải thành công.
vctl::protocol::ControlState control_snapshot(ControllerStateMachine& sm) {
    const auto control = sm.create_control_state();
    assert(control);
    return *control;
}

// ─── Bài test 1: Bộ phân tích cú pháp lệnh (Command Parser) ──────────────────
void test_command_parser() {
    std::cout << "[TEST] Command parsing..." << std::endl;

    // Empty lines
    assert(!parse_command("").has_value());
    assert(!parse_command("   \t  \r\n").has_value());

    // Help
    auto res_help = parse_command("help");
    assert(res_help.has_value());
    assert(std::holds_alternative<Command>(*res_help));
    assert(std::holds_alternative<CmdHelp>(std::get<Command>(*res_help)));

    // Extra arg for help should fail
    auto res_help_extra = parse_command("help me");
    assert(res_help_extra.has_value());
    assert(std::holds_alternative<ParseError>(*res_help_extra));

    // Stop
    auto res_stop = parse_command("  stop  ");
    assert(res_stop.has_value());
    assert(std::holds_alternative<CmdStop>(std::get<Command>(*res_stop)));

    // Unstop
    auto res_unstop = parse_command("unstop");
    assert(res_unstop.has_value());
    assert(std::holds_alternative<CmdUnstop>(std::get<Command>(*res_unstop)));

    // Quit
    auto res_quit = parse_command("quit");
    assert(res_quit.has_value());
    assert(std::holds_alternative<CmdQuit>(std::get<Command>(*res_quit)));

    // Set valid
    auto res_set1 = parse_command("set 0 0");
    assert(res_set1.has_value());
    auto set1 = std::get<CmdSet>(std::get<Command>(*res_set1));
    assert(set1.throttle == 0 && set1.steering == 0);

    auto res_set2 = parse_command("set 100 -100");
    assert(res_set2.has_value());
    auto set2 = std::get<CmdSet>(std::get<Command>(*res_set2));
    assert(set2.throttle == 100 && set2.steering == -100);

    auto res_set3 = parse_command("set -50 25");
    assert(res_set3.has_value());
    auto set3 = std::get<CmdSet>(std::get<Command>(*res_set3));
    assert(set3.throttle == -50 && set3.steering == 25);

    // Set invalid ranges
    assert(std::holds_alternative<ParseError>(*parse_command("set 101 0")));
    assert(std::holds_alternative<ParseError>(*parse_command("set 0 -101")));
    assert(std::holds_alternative<ParseError>(*parse_command("set 50")));
    assert(std::holds_alternative<ParseError>(*parse_command("set 50 10 extra")));
    assert(std::holds_alternative<ParseError>(*parse_command("set abc def")));

    // Unknown verb
    assert(std::holds_alternative<ParseError>(*parse_command("drive")));

    std::cout << "  -> Command parser: PASS" << std::endl;
}

// ─── DEV2-FINAL-01 F05: số nguyên phải được phân tích đầy đủ và kiểm tra khoảng ───
void test_f05_integer_boundaries() {
    std::cout << "[TEST] F05: integer parsing boundaries..." << std::endl;
    // Trước khi sửa, 4294967296 bị thu hẹp thành 0 và "set 4294967296 0" được nhận là (0,0).
    for (const char* bad : {"set 4294967296 0", "set 0 4294967296", "set 4294967396 0",
                            "set 2147483648 0", "set -2147483649 0", "set 99999999999999999999 0",
                            "set 12x 0", "set 0 5.0", "set 0x10 0", "set +5 0", "set 1e1 0",
                            "set - 0", "set -- 0", "set 5- 0", "set " "5 0"}) {
        auto parsed = parse_command(bad);
        assert(parsed.has_value());
        assert(std::holds_alternative<ParseError>(*parsed));
    }
    // Biên hợp lệ giữ nguyên.
    auto lo = std::get<CmdSet>(std::get<Command>(*parse_command("set -100 -100")));
    auto hi = std::get<CmdSet>(std::get<Command>(*parse_command("set 100 100")));
    assert(lo.throttle == -100 && lo.steering == -100 && hi.throttle == 100 && hi.steering == 100);
    assert(std::holds_alternative<ParseError>(*parse_command("set 101 100")));
    assert(std::holds_alternative<ParseError>(*parse_command("set -101 0")));

    long long out = 0;
    assert(parse_int_range("65535", 1, 65535, out) && out == 65535);
    assert(parse_int_range("1", 1, 65535, out) && out == 1);
    assert(!parse_int_range("0", 1, 65535, out));
    assert(!parse_int_range("65536", 1, 65535, out));
    assert(!parse_int_range("4294967297", 1, 65535, out));   // sẽ thu hẹp thành 1 nếu cắt cụt 32 bit
    assert(!parse_int_range("", 1, 65535, out));
    assert(!parse_int_range(" 80", 1, 65535, out));
    assert(!parse_int_range("80 ", 1, 65535, out));
    assert(!parse_int_range("80a", 1, 65535, out));
    assert(!parse_int_range("-", 1, 65535, out));
    assert(parse_int_range("3600000", 1, 3600000, out) && out == 3600000);
    assert(!parse_int_range("3600001", 1, 3600000, out));
    assert(!parse_int_range("4294967296", 1, 3600000, out));
    int small = 7;
    assert(!parse_int("2147483648", small) && small == 7);   // không ghi đè khi lỗi
    assert(parse_int("-2147483648", small) && small == -2147483647 - 1);
    std::cout << "  -> F05: PASS" << std::endl;
}

// ─── DEV2-FINAL-01 F02/F03/F04: quyền đầu vào (epoch, lease, nguồn) tại Controller ───
static ControllerStateMachine make_online_sm(std::chrono::steady_clock::time_point now) {
    ControllerStateMachine sm(2000);
    sm.on_tcp_connected(now);
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);
    return sm;
}

static void arm(ControllerStateMachine& sm, std::chrono::steady_clock::time_point now) {
    auto u = sm.handle_user_unstop(now);
    assert(u.has_value());
    sm.mark_unstop_fully_sent(now);
    vctl::protocol::UnstopResult r;
    r.command_seq = u->command_seq;
    r.result_code = 0;
    assert(sm.handle_unstop_result(r, now) == ControllerStateMachine::UnstopResultOutcome::Armed);
}

void test_input_authority_epoch_lease_source() {
    std::cout << "[TEST] F02/F03/F04: InputAuthority epoch/lease/source..." << std::endl;
    using Admit = InputAuthority::Admit;
    const auto t0 = std::chrono::steady_clock::now();
    auto ms = [](int v) { return std::chrono::milliseconds(v); };
    auto sm = make_online_sm(t0);
    InputAuthority auth(300);
    auth.observe(sm);
    const auto e_stopped = auth.epoch();

    // Arm: Stopped -> Waiting -> Armed đều thu hồi; epoch mới sau arm khác epoch lúc còn khóa.
    auto u = sm.handle_user_unstop(t0);
    assert(u.has_value());
    auth.observe(sm);
    const auto e_waiting = auth.epoch();
    assert(e_waiting != e_stopped);
    // UNSTOP mang epoch cũ (trước khi gửi) phải bị từ chối; epoch hiện tại thì hợp lệ.
    assert(!auth.admit_unstop(e_stopped));
    sm.mark_unstop_fully_sent(t0);
    vctl::protocol::UnstopResult res; res.command_seq = u->command_seq; res.result_code = 0;
    assert(sm.handle_unstop_result(res, t0) == ControllerStateMachine::UnstopResultOutcome::Armed);
    auth.observe(sm);
    const auto e_armed = auth.epoch();
    assert(e_armed != e_waiting);

    // Phím giữ qua lúc arm mang epoch cũ => bị từ chối, không khởi động được xe.
    assert(auth.admit_set(InputSource::Manual, e_waiting, false, t0) == Admit::StaleEpoch);
    assert(!auth.active());
    // Nhấn mới sau arm (epoch hiện tại) => nhận và có lease hữu hạn.
    assert(auth.admit_set(InputSource::Manual, e_armed, false, t0) == Admit::Accepted);
    assert(auth.active() && auth.source() == InputSource::Manual);
    assert(auth.remaining_ms(t0) == 300);
    assert(auth.deadline().value() == t0 + ms(300));
    assert(sm.handle_user_set(50, 0, t0) == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    auth.observe(sm);                          // ArmedWaitInput -> Publishing KHÔNG thu hồi
    assert(auth.epoch() == e_armed && auth.active());

    // Nguồn khác không giành được quyền; hết hạn yêu cầu thu hồi epoch.
    assert(auth.admit_set(InputSource::Auto, e_armed, false, t0 + ms(100)) == Admit::SourceBusy);
    assert(!auth.lease_expired(t0 + ms(299)) && auth.lease_expired(t0 + ms(300)));
    assert(auth.admit_set(InputSource::Auto, e_armed, false, t0 + ms(300)) == Admit::StaleEpoch);
    // Heartbeat cùng nguồn gia hạn lease.
    assert(auth.admit_set(InputSource::Manual, e_armed, false, t0 + ms(200)) == Admit::Accepted);
    assert(auth.deadline().value() == t0 + ms(500));
    assert(auth.admit_set(InputSource::Manual, 1, true, t0 + ms(410)) == Admit::StaleEpoch);
    assert(auth.admit_set(InputSource::Auto, e_armed, true, t0 + ms(410)) == Admit::SourceBusy);
    assert(auth.active());
    assert(auth.admit_set(InputSource::Manual, e_armed, true, t0 + ms(410)) == Admit::Accepted);
    assert(!auth.active() && !auth.deadline().has_value());
    assert(auth.admit_set(InputSource::Auto, e_armed, false, t0 + ms(410)) == Admit::SourceBusy);

    // STOP / peer offline / idle => epoch tăng, UNSTOP và set muộn đều stale.
    const auto before_stop = auth.epoch();
    auth.revoke();
    assert(auth.epoch() != before_stop);
    assert(auth.admit_set(InputSource::Manual, before_stop, false, t0) == Admit::StaleEpoch);
    assert(!auth.admit_unstop(before_stop));
    sm.set_peer_readiness(PeerReadiness::Offline);
    const auto e_online = auth.epoch();
    auth.observe(sm);
    assert(auth.epoch() != e_online);

    // epoch không bao giờ về 0 (0 = "chưa biết") kể cả khi tràn.
    InputAuthority wrap(300, UINT32_MAX);
    for (int i = 0; i < 3; ++i) wrap.revoke();
    assert(wrap.epoch() != 0);
    std::cout << "  -> InputAuthority: PASS" << std::endl;
}

void test_automatic_input_does_not_refresh_idle() {
    std::cout << "[TEST] F03: automatic input does not refresh operator idle..." << std::endl;
    const auto t0 = std::chrono::steady_clock::now();
    auto ms = [](int v) { return std::chrono::milliseconds(v); };
    auto sm = make_online_sm(t0);
    arm(sm, t0);
    assert(sm.handle_user_set(60, 20, t0 + ms(10)) == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    assert(sm.handle_user_set(55, 10, t0 + ms(1900), false) ==
           ControllerStateMachine::SetResult::AcceptedUpdatedSetpoint);
    assert(sm.desired_throttle() == 55 && sm.desired_steering() == 10);
    assert(sm.operator_state() == OperatorState::Publishing);
    auto none = sm.check_timeouts(t0 + ms(1999));
    assert(!none.idle_stop.has_value());
    auto idle = sm.check_timeouts(t0 + ms(2010));
    assert(idle.idle_stop.has_value() && idle.idle_stop->reason == 3);   // OPERATOR_IDLE, không bị kéo dài
    assert(sm.operator_state() == OperatorState::Stopped);
    assert(sm.desired_throttle() == 0 && sm.desired_steering() == 0);
    std::cout << "  -> lease/idle: PASS" << std::endl;
}

void test_retire_after_vehicle_safe() {
    std::cout << "[TEST] F07/F09: retire publication on vehicle SAFE..." << std::endl;
    const auto t0 = std::chrono::steady_clock::now();
    auto sm = make_online_sm(t0);
    assert(!sm.retire_after_vehicle_safe());            // Stopped: không có gì để rút
    arm(sm, t0);
    assert(sm.handle_user_set(30, 0, t0) == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    assert(sm.should_publish_control());
    assert(sm.retire_after_vehicle_safe());
    assert(sm.operator_state() == OperatorState::Stopped);
    assert(!sm.should_publish_control() && !sm.create_control_state().has_value());
    assert(sm.desired_throttle() == 0 && sm.desired_steering() == 0);
    // Không tự arm lại, và set kế tiếp bị từ chối cho đến khi có UNSTOP mới.
    assert(sm.handle_user_set(30, 0, t0) == ControllerStateMachine::SetResult::RejectedNotArmed);
    std::cout << "  -> retire on SAFE: PASS" << std::endl;
}

// ─── Bài test 2: C03 — Cấm set khi đang STOPPED hoặc WAITING ──────────────────
void test_c03_set_while_stopped_or_waiting() {
    std::cout << "[TEST] C03: set while STOPPED / WAITING..." << std::endl;

    ControllerStateMachine sm(2000);
    auto now = std::chrono::steady_clock::now();

    // 1. Initial STOPPED
    auto r1 = sm.handle_user_set(50, 10, now);
    assert(r1 == ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(sm.desired_throttle() == 0);
    assert(sm.desired_steering() == 0);
    assert(!sm.should_publish_control());

    // 2. Authenticated + ONLINE but still STOPPED
    sm.on_tcp_connected(now);
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto r2 = sm.handle_user_set(80, 20, now);
    assert(r2 == ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(sm.desired_throttle() == 0);
    assert(!sm.should_publish_control());

    // 3. User unstop -> WAITING_UNSTOP_RESULT
    auto unstop_msg = sm.handle_user_unstop(now);
    assert(unstop_msg.has_value());
    assert(sm.operator_state() == OperatorState::WaitingUnstopResult);

    auto r3 = sm.handle_user_set(40, -10, now);
    assert(r3 == ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(sm.desired_throttle() == 0);
    assert(!sm.should_publish_control());

    std::cout << "  -> C03: PASS" << std::endl;
}

// ─── Bài test 3: C05 — Kết quả UNSTOP thất bại từ xe ──────────────────────────
void test_c05_unstop_negative_result() {
    std::cout << "[TEST] C05: UNSTOP negative result..." << std::endl;

    ControllerStateMachine sm(2000);
    auto now = std::chrono::steady_clock::now();
    sm.on_tcp_connected(now);
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(now);
    assert(unstop.has_value());
    const uint32_t seq = unstop->command_seq;

    sm.mark_unstop_fully_sent(now);

    // Negative result: BACKEND_FAULT (e.g. 1)
    vctl::protocol::UnstopResult res;
    res.command_seq = seq;
    res.result_code = 1;

    auto outcome = sm.handle_unstop_result(res, now);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Rejected);
    assert(sm.operator_state() == OperatorState::Stopped);
    assert(sm.desired_throttle() == 0);
    assert(!sm.should_publish_control());

    std::cout << "  -> C05: PASS" << std::endl;
}

// ─── Bài test 4: C06 — Bỏ qua UNSTOP_RESULT sai số thứ tự seq ─────────────────
void test_c06_mismatched_unstop_result() {
    std::cout << "[TEST] C06: Mismatched UNSTOP_RESULT seq..." << std::endl;

    ControllerStateMachine sm(2000);
    auto now = std::chrono::steady_clock::now();
    sm.on_tcp_connected(now);
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(now);
    assert(unstop.has_value());
    const uint32_t expected_seq = unstop->command_seq;

    sm.mark_unstop_fully_sent(now);

    // Mismatched sequence number
    vctl::protocol::UnstopResult res;
    res.command_seq = expected_seq + 99;
    res.result_code = 0; // OK, but wrong seq!

    auto outcome = sm.handle_unstop_result(res, now);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Ignored);
    // Must still remain in WAITING_UNSTOP_RESULT
    assert(sm.operator_state() == OperatorState::WaitingUnstopResult);

    std::cout << "  -> C06: PASS" << std::endl;
}

// ─── Bài test 5: C08 — Mở khóa thành công + chu kỳ phát 50ms ──────────────────
void test_c08_arming_and_publication() {
    std::cout << "[TEST] C08: Valid new setpoint after OK + publication..." << std::endl;

    ControllerStateMachine sm(2000);
    auto now = std::chrono::steady_clock::now();
    sm.on_tcp_connected(now);
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(now);
    assert(unstop.has_value());
    assert(unstop->command_seq == 1);
    sm.mark_unstop_fully_sent(now);

    // Matching OK result
    vctl::protocol::UnstopResult res{1, 0};
    auto outcome = sm.handle_unstop_result(res, now);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Armed);
    assert(sm.operator_state() == OperatorState::ArmedWaitInput);
    assert(!sm.should_publish_control()); // Not publishing until user enters set

    // User enters valid set
    auto r = sm.handle_user_set(60, -30, now);
    assert(r == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    assert(sm.operator_state() == OperatorState::Publishing);
    assert(sm.should_publish_control());

    // Generate first ControlState
    auto ctrl1 = control_snapshot(sm);
    assert(ctrl1.control_seq == 2);
    assert(ctrl1.throttle == 60);
    assert(ctrl1.steering == -30);

    // Generate second ControlState on next tick
    auto ctrl2 = control_snapshot(sm);
    assert(ctrl2.control_seq == 3);
    assert(ctrl2.throttle == 60);
    assert(ctrl2.steering == -30);

    std::cout << "  -> C08: PASS" << std::endl;
}

// ─── Bài test 6: C09 — Tự động phanh sau 2000ms người lái nhàn rỗi ──────────────
void test_c09_operator_idle_timeout() {
    std::cout << "[TEST] C09: 2000ms operator idle timeout..." << std::endl;

    ControllerStateMachine sm(2000); // 2000ms idle limit
    const auto t0 = std::chrono::steady_clock::time_point{};
    sm.on_tcp_connected(t0);
    sm.on_authenticated(t0);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(t0);
    assert(unstop.has_value());
    assert(unstop->command_seq == 1);
    sm.mark_unstop_fully_sent(t0);
    auto outcome = sm.handle_unstop_result(vctl::protocol::UnstopResult{unstop->command_seq, 0}, t0);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Armed);

    auto set_result = sm.handle_user_set(70, -20, t0);
    assert(set_result == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    assert(sm.operator_state() == OperatorState::Publishing);

    // Synthetic 50ms publications must not refresh committed operator activity.
    for (int elapsed_ms = 50; elapsed_ms < 2000; elapsed_ms += 50) {
        auto ev = sm.check_timeouts(t0 + std::chrono::milliseconds(elapsed_ms));
        assert(!ev.idle_stop.has_value());
        assert(!ev.unstop_timed_out);
        assert(sm.should_publish_control());
        auto control = control_snapshot(sm);
        assert(control.control_seq == 1 + static_cast<std::uint32_t>(elapsed_ms / 50));
        assert(control.throttle == 70 && control.steering == -20);
    }
    const auto previous_seq = sm.current_seq();
    assert(previous_seq == 40);
    auto ev1 = sm.check_timeouts(t0 + std::chrono::milliseconds(1999));
    assert(!ev1.idle_stop.has_value());
    assert(sm.operator_state() == OperatorState::Publishing);

    // The exact idle boundary emits the next positive shared command sequence.
    auto t2 = t0 + std::chrono::milliseconds(2000);
    auto ev2 = sm.check_timeouts(t2);
    assert(ev2.idle_stop.has_value());
    assert(!ev2.unstop_timed_out);
    assert(ev2.idle_stop->reason == 3); // OPERATOR_IDLE, not SERVER_SHUTDOWN
    assert(ev2.idle_stop->command_seq > 0);
    assert(ev2.idle_stop->command_seq == previous_seq + 1);
    assert(sm.operator_state() == OperatorState::Stopped);
    assert(sm.desired_throttle() == 0);
    assert(sm.desired_steering() == 0);
    assert(!sm.should_publish_control());

    // Shared codec/parser round-trip, including the locked wire version and reason.
    auto encoded = vctl::protocol::encode_frame(*ev2.idle_stop);
    assert(std::holds_alternative<std::vector<std::uint8_t>>(encoded));
    const auto& bytes = std::get<std::vector<std::uint8_t>>(encoded);
    const std::vector<std::uint8_t> expected = {
        0x56, 0x43, 0x54, 0x4c, 0x03, 0x07, 0x00, 0x05,
        0x00, 0x00, 0x00, 0x29, 0x03 // STOP(seq=41, OPERATOR_IDLE)
    };
    assert(bytes == expected);
    vctl::protocol::FrameParser parser;
    auto parsed = parser.feed(bytes.data(), bytes.size(), [&](vctl::protocol::RawFrame&& frame) {
        assert(frame.message_type == static_cast<std::uint8_t>(vctl::protocol::MessageType::Stop));
        auto decoded = vctl::protocol::decode_payload(frame.message_type, frame.payload);
        assert(std::holds_alternative<vctl::protocol::Message>(decoded));
        const auto& message = std::get<vctl::protocol::Message>(decoded);
        assert(std::holds_alternative<vctl::protocol::Stop>(message));
        const auto& stop = std::get<vctl::protocol::Stop>(message);
        assert(stop.command_seq == ev2.idle_stop->command_seq);
        assert(stop.reason == 3);
    });
    assert(parsed.status == vctl::protocol::ParseStatus::Ok);
    assert(parsed.bytes_consumed == bytes.size());
    assert(parsed.frames_emitted == 1);
    assert(parser.buffered_bytes() == 0);

    // Further checks should NOT emit another STOP (one-shot idle stop)
    auto t3 = t0 + std::chrono::milliseconds(3000);
    auto ev3 = sm.check_timeouts(t3);
    assert(!ev3.idle_stop.has_value());
    assert(sm.current_seq() == previous_seq + 1);

    std::cout << "  -> C09: PASS (2000ms idle despite 50ms publishes; STOP seq=41, reason=3; wire round-trip)" << std::endl;
}

// ─── Bài test 7: C13 — Hết hạn nhàn rỗi khi đang WAITING_UNSTOP_RESULT ─────────
void test_c13_idle_while_waiting_unstop() {
    std::cout << "[TEST] C13: Idle expires while WAITING_UNSTOP_RESULT..." << std::endl;

    // Configurable positive idle period expires before the fixed 1000ms result deadline.
    ControllerStateMachine sm(500);
    const auto t0 = std::chrono::steady_clock::time_point{};
    sm.on_tcp_connected(t0);
    sm.on_authenticated(t0);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(t0);
    assert(unstop.has_value());
    assert(unstop->command_seq == 1);
    sm.mark_unstop_fully_sent(t0);
    assert(sm.operator_state() == OperatorState::WaitingUnstopResult);

    auto before_idle = sm.check_timeouts(t0 + std::chrono::milliseconds(499));
    assert(!before_idle.idle_stop.has_value());
    assert(!before_idle.unstop_timed_out);
    assert(sm.operator_state() == OperatorState::WaitingUnstopResult);

    // At 500ms, UNSTOP_RESULT still has 500ms remaining; idle cancels the live wait.
    auto t1 = t0 + std::chrono::milliseconds(500);
    auto ev = sm.check_timeouts(t1);
    assert(ev.idle_stop.has_value());
    assert(!ev.unstop_timed_out);
    assert(ev.idle_stop->reason == 3);
    assert(ev.idle_stop->command_seq == unstop->command_seq + 1);
    assert(sm.operator_state() == OperatorState::Stopped);
    assert(sm.desired_throttle() == 0 && sm.desired_steering() == 0);
    assert(!sm.should_publish_control());
    assert(sm.can_unstop());

    // A matching OK after idle cancellation, still before the original result deadline.
    vctl::protocol::UnstopResult late_res{unstop->command_seq, 0};
    auto outcome = sm.handle_unstop_result(late_res, t1);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Ignored);
    assert(sm.operator_state() == OperatorState::Stopped);
    auto set_result = sm.handle_user_set(50, -10, t1 + std::chrono::milliseconds(1));
    assert(set_result == ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(!sm.should_publish_control());
    assert(sm.desired_throttle() == 0 && sm.desired_steering() == 0);

    // No repeated idle STOP or surviving pending-UNSTOP timeout, including its old deadline.
    for (int elapsed_ms : {501, 501, 999, 1000, 2000, 2500}) {
        auto later = sm.check_timeouts(t0 + std::chrono::milliseconds(elapsed_ms));
        assert(!later.idle_stop.has_value());
        assert(!later.unstop_timed_out);
        assert(sm.operator_state() == OperatorState::Stopped);
    }
    assert(sm.current_seq() == ev.idle_stop->command_seq);

    std::cout << "  -> C13: PASS (idle at 500ms cancels live UNSTOP; one STOP seq=2, reason=3; late OK ignored)" << std::endl;
}

// ─── Bài test 8: UNSTOP timeout (1000ms) xảy ra trước idle mặc định (2000ms) ─
void test_unstop_timeout_precedes_default_idle() {
    std::cout << "[TEST] UNSTOP timeout precedence: 1000ms result vs default 2000ms idle..." << std::endl;

    ControllerStateMachine sm; // Default operator idle = 2000ms
    const auto t0 = std::chrono::steady_clock::time_point{};
    sm.on_tcp_connected(t0);
    sm.on_authenticated(t0);
    sm.set_peer_readiness(PeerReadiness::Online);
    auto unstop = sm.handle_user_unstop(t0);
    assert(unstop.has_value());
    assert(unstop->command_seq == 1);
    sm.mark_unstop_fully_sent(t0);

    auto before_deadline = sm.check_timeouts(t0 + std::chrono::milliseconds(999));
    assert(!before_deadline.unstop_timed_out);
    assert(!before_deadline.idle_stop.has_value());
    assert(sm.operator_state() == OperatorState::WaitingUnstopResult);

    auto deadline = sm.check_timeouts(t0 + std::chrono::milliseconds(1000));
    assert(deadline.unstop_timed_out);
    assert(!deadline.idle_stop.has_value());
    assert(sm.operator_state() == OperatorState::Stopped);
    assert(sm.desired_throttle() == 0 && sm.desired_steering() == 0);
    assert(!sm.should_publish_control());
    assert(sm.connection_state() == ConnectionState::Disconnected);
    assert(!sm.can_unstop());
    assert(sm.handle_unstop_result(vctl::protocol::UnstopResult{unstop->command_seq, 0}, t0 + std::chrono::milliseconds(1000)) ==
           ControllerStateMachine::UnstopResultOutcome::Ignored);

    for (int elapsed_ms : {1001, 1999, 2000, 2100}) {
        auto later = sm.check_timeouts(t0 + std::chrono::milliseconds(elapsed_ms));
        assert(!later.unstop_timed_out);
        assert(!later.idle_stop.has_value());
        assert(sm.operator_state() == OperatorState::Stopped);
    }
    assert(sm.current_seq() == unstop->command_seq); // No idle STOP consumed a sequence.

    // Socket closure is exercised separately by the production CLI/mock TCP smoke.
    std::cout << "  -> UNSTOP timeout precedence: PASS (1000ms retires local session; no idle STOP at 2000ms)" << std::endl;
}

// ─── Bài test 9: Vector kiểm thử chuẩn HMAC-SHA256 RFC 4231 ───────────────────
void test_hmac_sha256() {
    std::cout << "[TEST] HMAC-SHA256 RFC 4231 test vector..." << std::endl;

    // RFC 4231, Section 4.3, Test Case 2:
    // Key  = "Jefe" (4 bytes)
    // Data = "what do ya want for nothing?" (28 bytes)
    // HMAC = 5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843
    const std::string key = "Jefe";
    const std::string data = "what do ya want for nothing?";

    auto mac = vctl::crypto::hmac_sha256(
        reinterpret_cast<const uint8_t*>(key.data()), key.size(),
        reinterpret_cast<const uint8_t*>(data.data()), data.size());

    const uint8_t expected[32] = {
        0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e,
        0x6a, 0x04, 0x24, 0x26, 0x08, 0x95, 0x75, 0xc7,
        0x5a, 0x00, 0x3f, 0x08, 0x9d, 0x27, 0x39, 0x83,
        0x9d, 0xec, 0x58, 0xb9, 0x64, 0xec, 0x38, 0x43
    };

    for (int i = 0; i < 32; ++i) {
        assert(mac[i] == expected[i]);
    }

    std::cout << "  -> HMAC-SHA256: PASS" << std::endl;
}

namespace {
using Bytes = std::vector<std::uint8_t>;
using Clock = std::chrono::steady_clock;
using vctl::net::IoStatus;
using vctl::protocol::ControlState;
using vctl::protocol::Stop;
using vctl::protocol::Unstop;
using vctl::protocol::UnstopResult;

Bytes wire(const vctl::protocol::Message& message) {
    auto encoded = vctl::protocol::encode_frame(message);
    assert(std::holds_alternative<Bytes>(encoded));
    return std::get<Bytes>(encoded);
}

void append(Bytes& target, const Bytes& bytes) {
    target.insert(target.end(), bytes.begin(), bytes.end());
}

// Decode every captured stream one byte at a time using the production parser.
// Equality against complete encoded frames additionally proves exact ordering.
void assert_stream(const Bytes& actual, const Bytes& expected, std::size_t frames) {
    assert(actual == expected);
    vctl::protocol::FrameParser parser;
    std::size_t decoded_count = 0;
    for (const auto byte : actual) {
        auto result = parser.feed(&byte, 1, [&](vctl::protocol::RawFrame&& frame) {
            auto decoded = vctl::protocol::decode_payload(frame.message_type, frame.payload);
            assert(std::holds_alternative<vctl::protocol::Message>(decoded));
            ++decoded_count;
        });
        assert(result.status == vctl::protocol::ParseStatus::Ok);
        assert(result.bytes_consumed == 1);
    }
    assert(decoded_count == frames);
    assert(parser.buffered_bytes() == 0);
    assert(parser.finish_on_eof() == vctl::protocol::ParseStatus::Ok);
}

struct TxFixture {
    Clock::time_point t0{};
    ControllerStateMachine sm;
    ControllerTx tx;
    Bytes sent;

    explicit TxFixture(std::uint32_t idle_ms = 2000) : sm(idle_ms), tx(sm) {
        sm.on_tcp_connected(t0);
        sm.on_authenticated(t0);
        sm.set_peer_readiness(PeerReadiness::Online);
    }

    void stopped() const {
        assert(sm.operator_state() == OperatorState::Stopped);
        assert(sm.desired_throttle() == 0 && sm.desired_steering() == 0);
        assert(!sm.should_publish_control());
    }

    // No TCP timing assumptions: return precisely this syscall outcome.
    void step(std::size_t bytes, IoStatus status = IoStatus::Progress,
              int elapsed_ms = 0, int error = 0) {
        unsigned calls = 0;
        auto result = tx.send_one([&](const std::uint8_t* data, std::size_t size) {
            ++calls;
            assert(data != nullptr && size > 0);
            if (status == IoStatus::Progress) {
                assert(bytes > 0 && bytes <= size);
                sent.insert(sent.end(), data, data + bytes);
            } else {
                assert(bytes == 0);
            }
            return vctl::net::IoResult{status, bytes, error};
        }, t0 + std::chrono::milliseconds(elapsed_ms));
        assert(calls == 1);
        assert(result.status == status && result.bytes == bytes);
    }

    void drain(int elapsed_ms = 0) {
        for (unsigned budget = 0; !tx.empty(); ++budget) {
            assert(budget < 1024);
            step(1, IoStatus::Progress, elapsed_ms);
        }
        assert(!tx.failed());
    }

    void publishing() {
        auto unstop = sm.handle_user_unstop(t0);
        assert(unstop && unstop->command_seq == 1);
        assert(tx.enqueue(*unstop));
        drain();
        assert_stream(sent, wire(*unstop), 1);
        sent.clear();
        assert(sm.handle_unstop_result(UnstopResult{1, 0}, t0) ==
               ControllerStateMachine::UnstopResultOutcome::Armed);
        assert(sm.handle_user_set(65, -25, t0) ==
               ControllerStateMachine::SetResult::AcceptedNewPublishing);
    }
};

void test_i05b_partial_control_stop() {
    // Every partial boundary, in both header and payload; manual and idle STOP.
    for (bool idle : {false, true}) {
        for (std::size_t split = 1; split < wire(ControlState{2, 65, -25}).size(); ++split) {
            TxFixture f;
            f.publishing();
            auto control = control_snapshot(f.sm);
            assert(control.control_seq == 2);
            assert(f.tx.enqueue(control));
            f.step(split);
            auto stop = idle ? f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(2000)).idle_stop
                             : f.sm.handle_user_stop(f.t0);
            assert(stop && stop->command_seq == 3 && stop->reason == (idle ? 3 : 1));
            f.stopped(); // Local state changes before any further TX progress.
            assert(f.tx.enqueue(*stop));
            assert(f.tx.queued_events() == 1);
            f.step(0, IoStatus::WouldBlock);
            f.step(0, IoStatus::Interrupted);
            assert(f.tx.queued_events() == 1);
            f.drain();
            auto expected = wire(control);
            append(expected, wire(*stop));
            assert_stream(f.sent, expected, 2);
            f.stopped();
        }
    }
    std::cout << "  -> I05B A: PASS (30 manual/idle partial CONTROL boundaries; original then STOP)\n";
}

void test_i05b_zero_byte_control_stop() {
    for (bool idle : {false, true}) {
        TxFixture f;
        f.publishing();
        assert(f.tx.enqueue(control_snapshot(f.sm)));
        f.step(0, IoStatus::WouldBlock);
        auto stop = idle ? f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(2000)).idle_stop
                         : f.sm.handle_user_stop(f.t0);
        assert(stop && stop->command_seq == 3);
        f.stopped();
        assert(f.tx.enqueue(*stop));
        f.drain();
        const Bytes golden = {0x56, 0x43, 0x54, 0x4c, 3, 7, 0, 5,
                              0, 0, 0, 3, static_cast<std::uint8_t>(idle ? 3 : 1)};
        assert_stream(f.sent, golden, 1); // No byte of stale motion survives.
    }
    std::cout << "  -> I05B B: PASS (zero-byte control discarded; manual/idle STOP golden bytes)\n";
}

void test_i05b_partial_unstop_stop() {
    for (bool idle : {false, true}) {
        for (std::size_t split = 1; split < wire(Unstop{1}).size(); ++split) {
            TxFixture f;
            auto unstop = f.sm.handle_user_unstop(f.t0);
            assert(unstop && f.tx.enqueue(*unstop));
            f.step(split);
            auto stop = idle ? f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(2000)).idle_stop
                             : f.sm.handle_user_stop(f.t0);
            assert(stop && stop->command_seq == 2);
            f.stopped();
            assert(f.tx.enqueue(*stop));
            assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0) ==
                   ControllerStateMachine::UnstopResultOutcome::Ignored);
            f.drain();
            auto expected = wire(*unstop);
            append(expected, wire(*stop));
            assert_stream(f.sent, expected, 2);
            assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0) ==
                   ControllerStateMachine::UnstopResultOutcome::Ignored);
            f.stopped();
        }
    }
    std::cout << "  -> I05B C: PASS (22 partial UNSTOP boundaries; immediate local STOP; late OK ignored)\n";
}

void test_i05b_stop_unstop_order_and_cancellation() {
    for (bool partial_stop : {false, true}) {
        TxFixture f;
        auto first = f.sm.handle_user_stop(f.t0);
        assert(first && first->command_seq == 1 && f.tx.enqueue(*first));
        if (partial_stop) f.step(5);
        else f.step(0, IoStatus::WouldBlock);
        auto canceled = f.sm.handle_user_unstop(f.t0);
        assert(canceled && canceled->command_seq == 2 && f.tx.enqueue(*canceled));
        auto second = f.sm.handle_user_stop(f.t0);
        assert(second && second->command_seq == 3 && f.tx.enqueue(*second));
        auto latest = f.sm.handle_user_unstop(f.t0);
        assert(latest && latest->command_seq == 4 && f.tx.enqueue(*latest));
        assert(f.sm.handle_unstop_result(UnstopResult{2, 0}, f.t0) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored);
        f.drain();
        auto expected = wire(*first);
        append(expected, wire(*second));
        append(expected, wire(*latest));
        assert_stream(f.sent, expected, 3); // No UNSTOP can overtake an earlier STOP.
        assert(f.sm.current_seq() == 4); // Cancellation leaves a legal gap, never rewinds.
    }
    // Also cancel an UNSTOP selected as current but with exactly zero bytes sent.
    TxFixture f;
    auto unstop = f.sm.handle_user_unstop(f.t0);
    assert(unstop && f.tx.enqueue(*unstop));
    f.step(0, IoStatus::WouldBlock);
    auto stop = f.sm.handle_user_stop(f.t0);
    assert(stop && stop->command_seq == 2 && f.tx.enqueue(*stop));
    f.drain();
    assert_stream(f.sent, wire(*stop), 1);
    assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0) ==
           ControllerStateMachine::UnstopResultOutcome::Ignored);
    f.stopped();
    std::cout << "  -> I05B ordering: PASS (STOP FIFO, zero-byte current/queued UNSTOP cancellation; seq gaps)\n";
}

void test_i05b_canceled_completion_correlation() {
    TxFixture f(10000);
    auto old = f.sm.handle_user_unstop(f.t0);
    assert(old && f.tx.enqueue(*old));
    f.step(1);
    auto stop = f.sm.handle_user_stop(f.t0);
    assert(stop && f.tx.enqueue(*stop));
    auto fresh = f.sm.handle_user_unstop(f.t0);
    assert(fresh && fresh->command_seq == 3 && f.tx.enqueue(*fresh));
    f.step(11, IoStatus::Progress, 100); // Finish canceled seq=1, not fresh seq=3.
    f.step(13, IoStatus::Progress, 200); // Finish STOP, not UNSTOP.
    assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(1100)).unstop_timed_out);
    assert(f.sm.operator_state() == OperatorState::WaitingUnstopResult);
    f.step(1, IoStatus::Progress, 1200);
    assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(1400)).unstop_timed_out);
    f.step(11, IoStatus::Progress, 1500); // Fresh UNSTOP full-send starts its own timer.
    assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(2499)).unstop_timed_out);
    assert(f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(2500)).unstop_timed_out);
    f.stopped();
    auto expected = wire(*old);
    append(expected, wire(*stop));
    append(expected, wire(*fresh));
    assert_stream(f.sent, expected, 3);
    std::cout << "  -> I05B correlation: PASS (canceled/other frame completion cannot start newer UNSTOP timer)\n";
}

void test_i05b_bounded_backpressure() {
    TxFixture f;
    f.publishing();
    const auto original = control_snapshot(f.sm);
    assert(f.tx.enqueue(original));
    f.step(3);
    // Repeated latest input/ticks cannot grow an ordinary-control FIFO.
    for (int i = 0; i < 10000; ++i) {
        f.sm.handle_user_set(90, 30, f.t0);
        assert(!f.tx.enqueue(control_snapshot(f.sm)));
        f.step(0, IoStatus::WouldBlock);
        assert(f.tx.queued_events() == 0);
    }
    auto expected = wire(original);
    for (std::size_t i = 0; i < ControllerTx::event_limit; ++i) {
        auto stop = f.sm.handle_user_stop(f.t0);
        assert(stop && stop->command_seq == 10003 + i);
        f.stopped();
        assert(f.tx.enqueue(*stop));
        append(expected, wire(*stop));
        assert(f.tx.queued_events() == i + 1);
        for (int attempt = 0; attempt < 100; ++attempt) {
            assert(!f.tx.enqueue(ControlState{999999, 100, 100}));
            assert(!f.tx.failed());
        }
        f.step(0, IoStatus::WouldBlock);
    }
    f.drain();
    assert_stream(f.sent, expected, 17); // Original plus EVERY required STOP, no stale controls.
    f.stopped();

    TxFixture overflow;
    auto first = overflow.sm.handle_user_stop(overflow.t0);
    assert(first && overflow.tx.enqueue(*first));
    overflow.step(1);
    for (std::size_t i = 0; i < ControllerTx::event_limit; ++i) {
        auto stop = overflow.sm.handle_user_stop(overflow.t0);
        assert(stop && overflow.tx.enqueue(*stop));
    }
    assert(overflow.tx.queued_events() == 16);
    auto excess = overflow.sm.handle_user_stop(overflow.t0);
    assert(excess && !overflow.tx.enqueue(*excess));
    assert(overflow.tx.failed() && overflow.tx.empty());
    assert(overflow.sm.connection_state() == ConnectionState::Disconnected);
    overflow.stopped();
    assert(overflow.sent.size() == 1); // Teardown, NOT successful STOP transmission.
    std::cout << "  -> I05B D: PASS (10000 blocked controls, 16 retained STOP events; overflow fails closed)\n";
}

void test_i05b_fatal_pending_stop() {
    for (int error : {EPIPE, ECONNRESET}) {
        TxFixture f;
        f.publishing();
        auto control = control_snapshot(f.sm);
        assert(f.tx.enqueue(control));
        f.step(7);
        auto stop = f.sm.handle_user_stop(f.t0);
        assert(stop && f.tx.enqueue(*stop));
        assert(f.tx.queued_events() == 1);
        f.step(0, IoStatus::Error, 0, error);
        assert(f.tx.failed() && f.tx.empty());
        assert(f.sm.connection_state() == ConnectionState::Disconnected);
        assert(!f.tx.enqueue(*stop)); // No replay on a failed stream.
        f.stopped();
        assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored);
        unsigned calls = 0;
        auto io = f.tx.send_one([&](const std::uint8_t*, std::size_t) {
            ++calls;
            return vctl::net::IoResult{IoStatus::Progress, 1, 0};
        }, f.t0);
        assert(io.status == IoStatus::Error && calls == 0);
        auto prefix = wire(control);
        prefix.resize(7);
        assert(f.sent == prefix); // STOP never entered the local socket.
    }
    std::cout << "  -> I05B E: PASS (injected EPIPE/ECONNRESET with pending STOP; no delivery claim/replay)\n";
}

void test_i05b_other_partial_frame() {
    TxFixture f;
    vctl::protocol::AuthResponse auth{}; // Nonsecret all-zero DTO; TX ordering only.
    assert(f.tx.enqueue(auth));
    f.step(9);
    auto stop = f.sm.handle_user_stop(f.t0);
    assert(stop && f.tx.enqueue(*stop));
    f.drain();
    auto expected = wire(auth);
    append(expected, wire(*stop));
    assert_stream(f.sent, expected, 2);
    f.stopped();
    std::cout << "  -> I05B other frame: PASS (partial AUTH_RESPONSE finishes before STOP; ordering-only fixture)\n";
}

void test_c07a_exact_timeout_retirement() {
    TxFixture f;
    auto unstop = f.sm.handle_user_unstop(f.t0);
    assert(unstop && f.tx.enqueue(*unstop));
    f.drain(100);
    for (int elapsed : {100, 1000, 1099}) {
        auto ev = f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(elapsed));
        assert(!ev.unstop_timed_out && !ev.idle_stop);
        assert(f.sm.connection_state() == ConnectionState::Authenticated);
        assert(f.sm.operator_state() == OperatorState::WaitingUnstopResult);
    }
    auto ev = f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(1100));
    assert(ev.unstop_timed_out && !ev.idle_stop);
    assert(f.sm.connection_state() == ConnectionState::Disconnected);
    assert(f.sm.peer_readiness() == PeerReadiness::Offline);
    f.stopped();
    assert(!f.sm.can_unstop());
    f.tx.fail(); // Same terminal TX retirement used by the CLI before socket close.
    assert(f.tx.failed() && f.tx.empty());
    assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(2100)).unstop_timed_out);
    std::cout << "  -> C07-A: PASS (full TX at 100ms; live at 1099ms, retired at 1100ms)\n";
}

void test_c07b_delayed_partial_tx() {
    // Every nonempty partial boundary: neither queue time nor first byte starts
    // the deadline. A long idle setting isolates the fixed result timer.
    for (std::size_t split = 1; split < wire(Unstop{1}).size(); ++split) {
        TxFixture f(10000);
        auto unstop = f.sm.handle_user_unstop(f.t0);
        assert(unstop && f.tx.enqueue(*unstop));
        f.step(0, IoStatus::WouldBlock, 1000);
        assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(1000)).unstop_timed_out);
        assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0 + std::chrono::milliseconds(1000)) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored); // Not fully sent.
        f.step(split, IoStatus::Progress, 1200);
        f.step(0, IoStatus::Interrupted, 2200);
        assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(2200)).unstop_timed_out);
        f.step(wire(*unstop).size() - split, IoStatus::Progress, 2500);
        assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(3499)).unstop_timed_out);
        // A duplicate completion must not extend the deadline.
        f.sm.mark_unstop_fully_sent(1, f.t0 + std::chrono::milliseconds(3000));
        assert(f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(3500)).unstop_timed_out);
        f.stopped();
        assert_stream(f.sent, wire(*unstop), 1);
    }
    std::cout << "  -> C07-B: PASS (11 partial boundaries; queue/first byte do not start timer)\n";
}

void test_c07c_result_dispatch_deadline() {
    // No check_timeouts before result: dispatch itself must reject expiry,
    // including the exact boundary and a wrong-sequence result at expiry.
    for (int elapsed : {999, 1000, 1001}) {
        for (bool matching : {false, true}) {
            TxFixture f;
            auto unstop = f.sm.handle_user_unstop(f.t0);
            assert(unstop && f.tx.enqueue(*unstop));
            f.drain();
            auto outcome = f.sm.handle_unstop_result(UnstopResult{matching ? 1u : 99u, 0},
                f.t0 + std::chrono::milliseconds(elapsed));
            if (elapsed < 1000) {
                assert(outcome == (matching ? ControllerStateMachine::UnstopResultOutcome::Armed
                                           : ControllerStateMachine::UnstopResultOutcome::Ignored));
                assert(f.sm.operator_state() == (matching ? OperatorState::ArmedWaitInput
                                                         : OperatorState::WaitingUnstopResult));
                assert(!f.sm.should_publish_control());
            } else {
                assert(outcome == ControllerStateMachine::UnstopResultOutcome::TimedOut);
                assert(f.sm.connection_state() == ConnectionState::Disconnected);
                f.stopped();
                assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0 + std::chrono::milliseconds(1100)) ==
                       ControllerStateMachine::UnstopResultOutcome::Ignored);
            }
        }
    }
    std::cout << "  -> C07-C: PASS (dispatch at 999ms can arm; at/after 1000ms retires, without timer precheck)\n";
}

void test_c07d_tx_retirement_no_replay() {
    TxFixture f;
    // Begin with nonneutral desired state, then STOP and a fresh explicit wait.
    f.publishing();
    auto stop = f.sm.handle_user_stop(f.t0);
    assert(stop && f.tx.enqueue(*stop));
    auto unstop = f.sm.handle_user_unstop(f.t0);
    assert(unstop && unstop->command_seq == 3 && f.tx.enqueue(*unstop));
    f.drain();
    // Non-authenticating zero DTOs are ordering-only fixtures for retained work;
    // they exercise both a partial current cursor and the full event FIFO.
    assert(f.tx.enqueue(vctl::protocol::AuthResponse{}));
    f.step(5);
    for (std::size_t i = 0; i < ControllerTx::event_limit; ++i) {
        assert(f.tx.enqueue(vctl::protocol::AuthResponse{}));
    }
    assert(f.tx.queued_events() == ControllerTx::event_limit);
    auto captured = f.sent;
    assert(f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(1000)).unstop_timed_out);
    f.tx.fail();
    f.stopped();
    assert(f.tx.failed() && f.tx.empty() && f.tx.queued_events() == 0);
    assert(f.sm.handle_user_set(90, 40, f.t0 + std::chrono::milliseconds(1001)) ==
           ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(!f.sm.handle_user_unstop(f.t0 + std::chrono::milliseconds(1001)));
    for (const vctl::protocol::Message& msg : {vctl::protocol::Message{*stop},
         vctl::protocol::Message{*unstop}, vctl::protocol::Message{ControlState{4, 90, 40}}}) {
        assert(!f.tx.enqueue(msg));
    }
    unsigned calls = 0;
    auto io = f.tx.send_one([&](const std::uint8_t*, std::size_t) {
        ++calls;
        return vctl::net::IoResult{IoStatus::Progress, 1, 0};
    }, f.t0 + std::chrono::milliseconds(1001));
    assert(io.status == IoStatus::Error && calls == 0 && f.sent == captured);
    std::cout << "  -> C07-D: PASS (neutral, terminal TX clears partial cursor + 16 events; no control/replay)\n";
}

void test_c07e_explicit_new_session() {
    TxFixture old;
    auto unstop = old.sm.handle_user_unstop(old.t0);
    assert(unstop && old.tx.enqueue(*unstop));
    old.drain();
    assert(old.sm.check_timeouts(old.t0 + std::chrono::milliseconds(1000)).unstop_timed_out);
    old.tx.fail();
    assert(!old.sm.can_unstop());
    old.sm.set_peer_readiness(PeerReadiness::Online); // Cannot revive retired auth.
    assert(!old.sm.handle_user_unstop(old.t0 + std::chrono::milliseconds(1001)));
    assert(old.sm.handle_unstop_result(UnstopResult{1, 0}, old.t0 + std::chrono::milliseconds(1001)) ==
           ControllerStateMachine::UnstopResultOutcome::Ignored);
    old.stopped();

    // CLI currently exits: a new object models a separately launched session,
    // not an automatic reconnect implementation or cross-socket RX injection.
    ControllerStateMachine fresh;
    ControllerTx tx(fresh);
    auto now = old.t0 + std::chrono::milliseconds(2000);
    assert(!fresh.can_unstop() && tx.empty());
    fresh.on_tcp_connected(now);
    assert(!fresh.can_unstop());
    fresh.on_authenticated(now);
    assert(!fresh.can_unstop() && !fresh.should_publish_control() && tx.empty());
    fresh.set_peer_readiness(PeerReadiness::Online);
    assert(fresh.can_unstop() && tx.empty() && !fresh.should_publish_control());
    assert(fresh.handle_user_set(90, 40, now) == ControllerStateMachine::SetResult::RejectedNotArmed);
    auto explicit_unstop = fresh.handle_user_unstop(now);
    assert(explicit_unstop && explicit_unstop->command_seq == 1 && tx.enqueue(*explicit_unstop));
    assert(tx.send_one([](const std::uint8_t*, std::size_t n) {
        return vctl::net::IoResult{IoStatus::Progress, n, 0};
    }, now).status == IoStatus::Progress);
    assert(fresh.handle_unstop_result(UnstopResult{1, 0}, now) == ControllerStateMachine::UnstopResultOutcome::Armed);
    assert(!fresh.should_publish_control() && fresh.desired_throttle() == 0 && fresh.desired_steering() == 0);
    assert(fresh.handle_user_set(25, -15, now) == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    assert(fresh.should_publish_control());
    assert(old.tx.failed() && old.tx.empty() && !old.tx.enqueue(*explicit_unstop));
    std::cout << "  -> C07-E: PASS (new auth + ONLINE + explicit UNSTOP + fresh set; old scheduler terminal)\n";
}

void test_c06_stop_offline_cancellation() {
    for (bool offline : {false, true}) {
        TxFixture f;
        auto unstop = f.sm.handle_user_unstop(f.t0);
        assert(unstop && f.tx.enqueue(*unstop));
        f.drain();
        auto now = f.t0 + std::chrono::milliseconds(500);
        if (offline) f.sm.set_peer_readiness(PeerReadiness::Offline);
        else assert(f.sm.handle_user_stop(now));
        for (int elapsed : {501, 1000, 1100}) {
            now = f.t0 + std::chrono::milliseconds(elapsed);
            assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, now) ==
                   ControllerStateMachine::UnstopResultOutcome::Ignored);
            assert(!f.sm.check_timeouts(now).unstop_timed_out);
            f.stopped();
        }
        f.sm.set_peer_readiness(PeerReadiness::Online);
        auto fresh = f.sm.handle_user_unstop(now);
        assert(fresh && fresh->command_seq > unstop->command_seq);
        assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, now) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored);
        assert(f.sm.operator_state() == OperatorState::WaitingUnstopResult);
    }
    std::cout << "  -> C06 regression: PASS (STOP/OFFLINE cancel; old OK cannot arm newer transaction)\n";
}

void test_c07_completion_clock_after_send() {
    TxFixture f(10000);
    auto unstop = f.sm.handle_user_unstop(f.t0);
    assert(unstop && f.tx.enqueue(*unstop));
    auto clock = f.t0;
    unsigned samples = 0;
    auto io = f.tx.send_one([&](const std::uint8_t*, std::size_t n) {
        clock += std::chrono::milliseconds(200); // Controlled elapsed syscall time.
        return vctl::net::IoResult{IoStatus::Progress, n, 0};
    }, [&] { ++samples; return clock; });
    assert(io.status == IoStatus::Progress && samples == 1);
    assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(1199)).unstop_timed_out);
    assert(f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(1200)).unstop_timed_out);
    std::cout << "  -> C07 completion clock: PASS (sampled after final send, not loop start)\n";
}

void assert_no_tx(TxFixture& f, bool terminal = false) {
    unsigned calls = 0;
    const auto before = f.sent;
    auto io = f.tx.send_one([&](const std::uint8_t*, std::size_t) {
        ++calls;
        return vctl::net::IoResult{IoStatus::Error, 0, EIO};
    }, f.t0);
    assert(calls == 0 && before == f.sent);
    assert(io.status == (terminal ? IoStatus::Error : IoStatus::WouldBlock));
}

void test_i05d_zero_byte_control_and_reactivation() {
    TxFixture f;
    f.publishing();
    auto stale = control_snapshot(f.sm);
    assert(stale.control_seq == 2 && f.tx.enqueue(stale));
    f.step(0, IoStatus::WouldBlock);
    assert(f.tx.on_peer_offline());
    f.stopped();
    assert(f.sm.connection_state() == ConnectionState::Authenticated);
    assert(f.sm.peer_readiness() == PeerReadiness::Offline);
    assert(f.sm.current_seq() == 2 && f.tx.empty());
    assert_no_tx(f);
    assert(!f.tx.enqueue(stale));
    assert(!f.tx.enqueue(Unstop{3})); // No offline UNSTOP work, even via TX.
    assert(!f.sm.handle_user_unstop(f.t0));
    assert(!f.sm.handle_user_stop(f.t0)); // Local stop only; never cache for ONLINE.
    assert(f.sm.current_seq() == 2);
    assert(f.sm.handle_user_set(99, 99, f.t0) == ControllerStateMachine::SetResult::RejectedNotArmed);

    f.sm.set_peer_readiness(PeerReadiness::Online);
    f.stopped();
    assert_no_tx(f);
    assert(f.sm.handle_user_set(99, 99, f.t0) == ControllerStateMachine::SetResult::RejectedNotArmed);
    auto fresh = f.sm.handle_user_unstop(f.t0);
    assert(fresh && fresh->command_seq == 3 && f.tx.enqueue(*fresh));
    assert(f.sm.handle_user_set(80, -80, f.t0) == ControllerStateMachine::SetResult::RejectedNotArmed);
    f.drain(100);
    assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0 + std::chrono::milliseconds(101)) ==
           ControllerStateMachine::UnstopResultOutcome::Ignored);
    assert(f.sm.handle_unstop_result(UnstopResult{3, 0}, f.t0 + std::chrono::milliseconds(1099)) ==
           ControllerStateMachine::UnstopResultOutcome::Armed);
    assert(f.sm.desired_throttle() == 0 && f.sm.desired_steering() == 0);
    assert(!f.sm.should_publish_control());
    assert_no_tx(f);
    assert(f.sm.handle_user_set(-20, 15, f.t0 + std::chrono::milliseconds(1100)) ==
           ControllerStateMachine::SetResult::AcceptedNewPublishing);
    auto control = control_snapshot(f.sm);
    assert(control.control_seq == 4 && control.throttle == -20 && control.steering == 15);
    assert(f.tx.enqueue(control));
    f.drain(1100);
    auto expected = wire(*fresh);
    append(expected, wire(control));
    assert_stream(f.sent, expected, 2); // seq=2 never enters stream; no replay.
    std::cout << "  -> I05D A/D/E: PASS (zero-byte control retired; ONLINE inert; fresh UNSTOP/OK/input; seq 1, gap 2, 3, 4)\n";
}

void test_i05d_partial_control_teardown() {
    for (bool pending_stop : {false, true}) {
        for (std::size_t split = 1; split < wire(ControlState{2, 65, -25}).size(); ++split) {
            TxFixture f;
            f.publishing();
            auto control = control_snapshot(f.sm);
            assert(f.tx.enqueue(control));
            f.step(split);
            if (pending_stop) {
                auto stop = f.sm.handle_user_stop(f.t0);
                assert(stop && f.tx.enqueue(*stop));
            }
            const auto seq = f.sm.current_seq();
            assert(!f.tx.on_peer_offline()); // Production must close, not flush.
            assert(f.tx.failed() && f.tx.empty() && f.tx.queued_events() == 0);
            assert(f.sm.connection_state() == ConnectionState::Disconnected);
            assert(f.sm.current_seq() == seq);
            f.stopped();
            f.sm.set_peer_readiness(PeerReadiness::Online);
            assert(!f.sm.handle_user_unstop(f.t0));
            assert(!f.tx.enqueue(Stop{seq + 1, 1}));
            assert(!f.tx.on_peer_offline());
            assert_no_tx(f, true);
            auto prefix = wire(control);
            prefix.resize(split);
            assert(f.sent == prefix); // No STOP/replacement spliced onto prefix.
            vctl::protocol::FrameParser parser;
            auto result = parser.feed(f.sent.data(), f.sent.size(), [](vctl::protocol::RawFrame&&) {
                assert(false); // No complete command on this retired stream.
            });
            assert(result.status == vctl::protocol::ParseStatus::Ok);
            assert(parser.finish_on_eof() == vctl::protocol::ParseStatus::TruncatedAtEof);
        }
    }
    std::cout << "  -> I05D B: PASS (30 partial CONTROL cases, with/without pending STOP; terminal prefix only, no splice)\n";
}

void test_i05d_pending_unstop_retirement() {
    const auto size = wire(Unstop{1}).size();
    for (std::size_t sent = 0; sent <= size; ++sent) {
        TxFixture f;
        auto old = f.sm.handle_user_unstop(f.t0);
        assert(old && f.tx.enqueue(*old));
        if (sent) f.step(sent);
        else f.step(0, IoStatus::WouldBlock);
        const bool live = sent == 0 || sent == size;
        assert(f.tx.on_peer_offline() == live);
        f.stopped();
        assert(f.sm.current_seq() == 1 && f.tx.empty());
        assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0 + std::chrono::milliseconds(500)) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored);
        assert(!f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(1500)).unstop_timed_out);
        f.sm.set_peer_readiness(PeerReadiness::Online);
        assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0 + std::chrono::milliseconds(1501)) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored);
        assert_no_tx(f, !live);
        if (live) {
            auto fresh = f.sm.handle_user_unstop(f.t0 + std::chrono::milliseconds(1502));
            assert(fresh && fresh->command_seq == 2 && f.tx.enqueue(*fresh));
            f.drain(1502);
            assert(f.sm.handle_unstop_result(UnstopResult{1, 0}, f.t0 + std::chrono::milliseconds(1503)) ==
                   ControllerStateMachine::UnstopResultOutcome::Ignored);
            assert(f.sm.operator_state() == OperatorState::WaitingUnstopResult);
            assert(f.sm.handle_unstop_result(UnstopResult{2, 0}, f.t0 + std::chrono::milliseconds(1503)) ==
                   ControllerStateMachine::UnstopResultOutcome::Armed);
            assert(!f.sm.should_publish_control());
            auto expected = sent ? wire(*old) : Bytes{};
            append(expected, wire(*fresh));
            assert_stream(f.sent, expected, sent ? 2 : 1);
        } else {
            assert(f.tx.failed() && f.sm.connection_state() == ConnectionState::Disconnected);
            assert(!f.sm.handle_user_unstop(f.t0));
            auto prefix = wire(*old);
            prefix.resize(sent);
            assert(f.sent == prefix);
        }
    }
    std::cout << "  -> I05D C: PASS (UNSTOP zero/all 11 partial/full-send boundaries; canceled late OK never rearms)\n";
}

void test_i05d_stop_fifo_and_queued_unstop() {
    for (std::size_t split = 0; split < wire(Stop{1, 1}).size(); ++split) {
        TxFixture f;
        auto first = f.sm.handle_user_stop(f.t0);
        assert(first && f.tx.enqueue(*first));
        if (split) f.step(split);
        else f.step(0, IoStatus::WouldBlock);
        auto second = f.sm.handle_user_stop(f.t0);
        assert(second && f.tx.enqueue(*second));
        auto canceled = f.sm.handle_user_unstop(f.t0);
        assert(canceled && canceled->command_seq == 3 && f.tx.enqueue(*canceled));
        assert(f.tx.queued_events() == 2);
        assert(f.tx.on_peer_offline());
        f.stopped();
        assert(f.tx.queued_events() == 1); // STOP kept, queued UNSTOP retired.
        assert(!f.sm.handle_user_stop(f.t0)); // Do not add offline STOPs.
        assert(f.sm.handle_unstop_result(UnstopResult{3, 0}, f.t0) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored);
        // Both progress while OFFLINE and reactivation before progress are safe.
        if (split % 2) f.drain();
        f.sm.set_peer_readiness(PeerReadiness::Online);
        auto fresh = f.sm.handle_user_unstop(f.t0);
        assert(fresh && fresh->command_seq == 4 && f.tx.enqueue(*fresh));
        f.drain();
        auto expected = wire(*first);
        append(expected, wire(*second));
        append(expected, wire(*fresh));
        assert_stream(f.sent, expected, 3);
        assert(f.sm.handle_unstop_result(UnstopResult{3, 0}, f.t0) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored);
        assert(f.sm.handle_unstop_result(UnstopResult{4, 0}, f.t0) ==
               ControllerStateMachine::UnstopResultOutcome::Armed);
        assert(!f.sm.should_publish_control());
    }
    std::cout << "  -> I05D STOP ordering: PASS (zero/all 12 partial STOP boundaries survive; queued old UNSTOP dropped; STOP FIFO before fresh UNSTOP)\n";
}

void test_i05d_blocked_tx_bounded() {
    TxFixture f(1000000);
    f.publishing();
    assert(f.tx.enqueue(control_snapshot(f.sm)));
    f.step(0, IoStatus::WouldBlock);
    assert(f.tx.on_peer_offline() && f.tx.empty());
    // Repeated offline/online notifications plus blocked fresh UNSTOP requests
    // cannot accumulate an old motion/UNSTOP backlog or reset session sequence.
    for (std::uint32_t i = 0; i < 10000; ++i) {
        assert(!f.tx.enqueue(ControlState{999999, 100, 100}));
        f.sm.set_peer_readiness(PeerReadiness::Online);
        f.stopped();
        auto request = f.sm.handle_user_unstop(f.t0 + std::chrono::milliseconds(i));
        assert(request && request->command_seq == i + 3 && f.tx.enqueue(*request));
        f.step(0, IoStatus::WouldBlock, static_cast<int>(i));
        assert(f.tx.on_peer_offline());
        assert(f.tx.empty() && f.tx.queued_events() == 0 && !f.tx.failed());
        assert(f.sm.handle_unstop_result(UnstopResult{request->command_seq, 0}, f.t0 + std::chrono::milliseconds(i)) ==
               ControllerStateMachine::UnstopResultOutcome::Ignored);
        f.stopped();
    }
    assert(f.sent.empty() && f.sm.current_seq() == 10002);
    f.sm.set_peer_readiness(PeerReadiness::Online);
    assert_no_tx(f);
    auto fresh = f.sm.handle_user_unstop(f.t0);
    assert(fresh && fresh->command_seq == 10003 && f.tx.enqueue(*fresh));
    f.drain();
    assert_stream(f.sent, wire(*fresh), 1);

    // A full mandatory FIFO stays bounded across OFFLINE; no STOP is coalesced.
    TxFixture full;
    auto first = full.sm.handle_user_stop(full.t0);
    assert(first && full.tx.enqueue(*first));
    full.step(1);
    auto expected = wire(*first);
    for (std::size_t i = 0; i < ControllerTx::event_limit; ++i) {
        auto stop = full.sm.handle_user_stop(full.t0);
        assert(stop && full.tx.enqueue(*stop));
        append(expected, wire(*stop));
    }
    assert(full.tx.on_peer_offline());
    assert(full.tx.queued_events() == ControllerTx::event_limit);
    for (int i = 0; i < 10000; ++i) {
        assert(full.tx.on_peer_offline());
        assert(!full.tx.enqueue(ControlState{999999, 100, 100}));
        assert(!full.tx.enqueue(Unstop{999999}));
        full.step(0, IoStatus::WouldBlock);
        assert(full.tx.queued_events() == ControllerTx::event_limit);
    }
    full.sm.set_peer_readiness(PeerReadiness::Online);
    full.drain();
    assert_stream(full.sent, expected, 17);
    full.stopped();
    assert_no_tx(full);
    std::cout << "  -> I05D F: PASS (10000 blocked lifecycle cycles; current + 16 STOP bound; no stale motion/UNSTOP replay)\n";
}
constexpr auto max_seq = std::numeric_limits<std::uint32_t>::max();

void assert_exhausted(TxFixture& f) {
    f.stopped();
    assert(f.sm.sequence_exhausted() && f.sm.current_seq() == max_seq);
    assert(f.sm.connection_state() == ConnectionState::Disconnected);
    assert(f.sm.peer_readiness() == PeerReadiness::Offline);
    assert(!f.sm.can_unstop());
    assert(!f.sm.handle_user_unstop(f.t0));
    assert(!f.sm.handle_user_stop(f.t0));
    assert(!f.sm.create_control_state());
    assert(f.sm.handle_user_set(100, -100, f.t0) == ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(f.sm.handle_unstop_result(UnstopResult{max_seq, 0}, f.t0) ==
           ControllerStateMachine::UnstopResultOutcome::Ignored);
    // The scheduler itself must prohibit old bytes even before CLI teardown.
    assert_no_tx(f, true);
    assert(f.tx.failed() && f.tx.empty() && f.tx.queued_events() == 0);
    assert(!f.tx.enqueue(Stop{max_seq, 1}));
    assert(!f.tx.enqueue(Unstop{1}));
    assert(!f.tx.enqueue(ControlState{0, 100, -100}));
}

void test_i05e_fresh_and_shared_namespace() {
    TxFixture f;
    assert(f.sm.current_seq() == 0 && !f.sm.sequence_exhausted());
    assert(!f.sm.create_control_state()); // No allocation outside publication.
    auto stop = f.sm.handle_user_stop(f.t0);
    assert(stop && stop->command_seq == 1 && f.tx.enqueue(*stop));
    f.drain();
    auto expected = wire(*stop);
    auto unstop = f.sm.handle_user_unstop(f.t0);
    assert(unstop && unstop->command_seq == 2 && f.tx.enqueue(*unstop));
    f.drain();
    append(expected, wire(*unstop));
    assert(f.sm.handle_unstop_result(UnstopResult{2, 0}, f.t0) ==
           ControllerStateMachine::UnstopResultOutcome::Armed);
    assert(f.sm.handle_user_set(35, -15, f.t0) == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    auto control = f.sm.create_control_state();
    assert(control && control->control_seq == 3 && f.tx.enqueue(*control));
    f.drain();
    append(expected, wire(*control));
    // A duplicate auth-success notification on this TCP session cannot rewind.
    f.sm.on_authenticated(f.t0);
    assert(f.sm.current_seq() == 3 && f.sm.should_publish_control());
    stop = f.sm.handle_user_stop(f.t0);
    assert(stop && stop->command_seq == 4 && f.tx.enqueue(*stop));
    f.drain();
    append(expected, wire(*stop));
    assert_stream(f.sent, expected, 4);
    std::cout << "  -> I05E A/B: PASS (first STOP=1, UNSTOP=2, CONTROL=3, STOP=4; duplicate auth cannot reset)\n";
}

void test_i05e_last_valid_each_type() {
    for (int kind : {5, 7, 11}) {
        TxFixture f;
        if (kind == 5) f.publishing();
        ControllerSequenceTestAccess::advance_to(f.sm, max_seq - 2);
        // Both boundary values pass through the real allocator, codec and TX.
        Bytes expected;
        for (auto seq : {max_seq - 1, max_seq}) {
            vctl::protocol::Message message;
            if (kind == 5) {
                const auto control = f.sm.create_control_state();
                assert(control && control->control_seq == seq);
                message = *control;
            } else if (kind == 7) {
                const auto stop = f.sm.handle_user_stop(f.t0);
                assert(stop && stop->command_seq == seq);
                message = *stop;
            } else {
                const auto unstop = f.sm.handle_user_unstop(f.t0);
                assert(unstop && unstop->command_seq == seq);
                message = *unstop;
            }
            const auto bytes = wire(message);
            assert(bytes[5] == kind && bytes[8] == 0xff && bytes[9] == 0xff && bytes[10] == 0xff);
            assert(bytes[11] == (seq == max_seq ? 0xff : 0xfe));
            append(expected, bytes);
            assert(f.tx.enqueue(message));
            f.drain();
            assert(!f.sm.sequence_exhausted()); // Last legal frame is not discarded.
            if (kind == 11) {
                assert(f.sm.handle_unstop_result(UnstopResult{seq, 1}, f.t0) ==
                       ControllerStateMachine::UnstopResultOutcome::Rejected);
            }
        }
        assert_stream(f.sent, expected, 2);
        if (kind == 5) assert(!f.sm.create_control_state());
        else if (kind == 7) assert(!f.sm.handle_user_stop(f.t0));
        else assert(!f.sm.handle_user_unstop(f.t0));
        const auto before = f.sent;
        assert_exhausted(f);
        assert(f.sent == before); // No sequence-zero/wrapped frame reaches TX.
    }
    std::cout << "  -> I05E C/D/G: PASS (each command emits fffffffe then ffffffff once; next allocation terminal, no DTO/bytes)\n";
}

void test_i05e_stop_exhaustion_partial_retirement() {
    for (bool unstop : {false, true}) {
        const auto size = wire(unstop ? vctl::protocol::Message{Unstop{max_seq}}
                                     : vctl::protocol::Message{ControlState{max_seq, 65, -25}}).size();
        for (std::size_t split = 0; split <= size; ++split) {
            TxFixture f;
            if (!unstop) f.publishing();
            ControllerSequenceTestAccess::advance_to(f.sm, max_seq - 1);
            vctl::protocol::Message last;
            if (unstop) {
                auto request = f.sm.handle_user_unstop(f.t0);
                assert(request && request->command_seq == max_seq);
                last = *request;
            } else {
                auto control = f.sm.create_control_state();
                assert(control && control->control_seq == max_seq);
                last = *control;
                assert(f.sm.desired_throttle() != 0 && f.sm.desired_steering() != 0);
            }
            assert(f.tx.enqueue(last));
            if (split) f.step(split);
            else f.step(0, IoStatus::WouldBlock);
            assert(!f.sm.handle_user_stop(f.t0)); // Local STOP wins before any further TX.
            f.stopped();
            assert_exhausted(f);
            auto prefix = wire(last);
            prefix.resize(split);
            assert(f.sent == prefix);
            vctl::protocol::FrameParser parser;
            std::size_t frames = 0;
            auto result = parser.feed(prefix.data(), prefix.size(), [&](vctl::protocol::RawFrame&& raw) {
                ++frames;
                assert(std::holds_alternative<vctl::protocol::Message>(
                    vctl::protocol::decode_payload(raw.message_type, raw.payload)));
            });
            assert(result.status == vctl::protocol::ParseStatus::Ok);
            assert(frames == (split == size ? 1u : 0u));
            assert(parser.finish_on_eof() == (split == 0 || split == size ?
                vctl::protocol::ParseStatus::Ok : vctl::protocol::ParseStatus::TruncatedAtEof));
        }
    }
    // Exhaustion also retires all 16 pending mandatory events, not just cursor.
    TxFixture queued;
    ControllerSequenceTestAccess::advance_to(queued.sm, max_seq - 17);
    for (int i = 0; i < 17; ++i) {
        auto stop = queued.sm.handle_user_stop(queued.t0);
        assert(stop && queued.tx.enqueue(*stop));
        if (i == 0) queued.step(1);
    }
    assert(queued.tx.queued_events() == 16);
    assert(!queued.sm.handle_user_stop(queued.t0));
    // Enqueue, as well as send, notices terminal allocation failure.
    assert(!queued.tx.enqueue(Stop{max_seq, 1}));
    assert_exhausted(queued);
    assert(queued.sent == Bytes{0x56}); // No STOP is falsely counted as delivered.
    std::cout << "  -> I05E E/J: PASS (30 zero/partial/full CONTROL/UNSTOP boundaries; manual STOP neutralizes, retires; partial + 16 events cleared)\n";
}

void test_i05e_periodic_and_idle_exhaustion() {
    TxFixture f;
    f.publishing();
    ControllerSequenceTestAccess::advance_to(f.sm, max_seq - 1);
    auto last = f.sm.create_control_state();
    assert(last && last->control_seq == max_seq && f.tx.enqueue(*last));
    f.drain();
    assert(!f.sm.create_control_state()); // The next periodic tick fails once.
    assert_exhausted(f);
    for (int i = 1; i <= 10000; ++i) {
        assert(!f.sm.should_publish_control());
        assert(!f.sm.create_control_state());
        const auto ev = f.sm.check_timeouts(f.t0 + std::chrono::milliseconds(i * 50));
        assert(!ev.idle_stop && !ev.unstop_timed_out);
        assert_no_tx(f, true);
    }
    assert_stream(f.sent, wire(*last), 1);
    for (bool waiting : {false, true}) {
        TxFixture idle(500);
        if (!waiting) idle.publishing();
        ControllerSequenceTestAccess::advance_to(idle.sm, max_seq - 1);
        if (waiting) {
            const auto request = idle.sm.handle_user_unstop(idle.t0);
            assert(request && idle.tx.enqueue(*request));
        } else {
            const auto control = idle.sm.create_control_state();
            assert(control && idle.tx.enqueue(*control));
        }
        idle.drain();
        const auto ev = idle.sm.check_timeouts(idle.t0 + std::chrono::milliseconds(500));
        assert(!ev.idle_stop && !ev.unstop_timed_out);
        assert_exhausted(idle);
    }
    std::cout << "  -> I05E F: PASS (periodic exhaustion terminal, 10000 inert ticks; idle STOP exhaustion in publishing/waiting)\n";
}

void test_i05e_offline_and_fresh_session() {
    TxFixture old;
    ControllerSequenceTestAccess::advance_to(old.sm, max_seq - 1);
    auto stop = old.sm.handle_user_stop(old.t0);
    assert(stop && stop->command_seq == max_seq && old.tx.enqueue(*stop));
    old.drain();
    assert(old.tx.on_peer_offline());
    assert(old.sm.current_seq() == max_seq && !old.sm.sequence_exhausted());
    assert(!old.sm.handle_user_stop(old.t0)); // Offline-only STOP does not allocate.
    old.sm.set_peer_readiness(PeerReadiness::Online);
    assert(!old.sm.handle_user_unstop(old.t0)); // Cannot restart at 1 on Vehicle ONLINE.
    assert_exhausted(old);
    old.sm.on_authenticated(old.t0); // No new TCP/auth setup: cannot reset failure.
    assert_exhausted(old);
    old.sm.set_peer_readiness(PeerReadiness::Online);
    assert(!old.sm.handle_user_unstop(old.t0));

    // Fresh connection/authentication, fresh scheduler: old cursor is never reused.
    old.sm.on_tcp_connected(old.t0);
    assert(!old.sm.handle_user_unstop(old.t0));
    old.sm.on_authenticated(old.t0);
    ControllerTx fresh_tx(old.sm);
    assert(old.sm.current_seq() == 0 && !old.sm.sequence_exhausted());
    assert(!old.sm.can_unstop() && !old.sm.should_publish_control() && fresh_tx.empty());
    old.sm.set_peer_readiness(PeerReadiness::Online);
    assert(old.sm.handle_user_set(95, 95, old.t0) == ControllerStateMachine::SetResult::RejectedNotArmed);
    auto request = old.sm.handle_user_unstop(old.t0);
    assert(request && request->command_seq == 1 && fresh_tx.enqueue(*request));
    Bytes sent;
    auto io = fresh_tx.send_one([&](const std::uint8_t* bytes, std::size_t size) {
        sent.insert(sent.end(), bytes, bytes + size);
        return vctl::net::IoResult{IoStatus::Progress, size, 0};
    }, old.t0);
    assert(io.status == IoStatus::Progress);
    assert_stream(sent, wire(Unstop{1}), 1);
    assert(old.sm.handle_unstop_result(UnstopResult{1, 0}, old.t0) ==
           ControllerStateMachine::UnstopResultOutcome::Armed);
    assert(!old.sm.should_publish_control() && !old.sm.create_control_state());
    assert(old.sm.desired_throttle() == 0 && old.sm.desired_steering() == 0);
    assert(old.sm.handle_user_set(-10, 20, old.t0) == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    auto control = old.sm.create_control_state();
    assert(control && control->control_seq == 2 && control->throttle == -10 && control->steering == 20);
    assert(old.tx.failed() && old.tx.empty() && !old.tx.enqueue(*control));
    std::cout << "  -> I05E H/I: PASS (Vehicle OFFLINE/ONLINE never resets max; only fresh TCP/auth + new TX restarts at 1; explicit rearm/new input)\n";
}
void test_i07b_nominal_deadlines_and_wakeups() {
    ControllerPublicationSchedule schedule;
    const Clock::time_point t0{};
    schedule.synchronize(false, t0);
    assert(!schedule.take_due(t0) && schedule.poll_timeout_ms(t0, {}) == 25);
    schedule.synchronize(true, t0);
    for (int ms = 0; ms <= 1000; ++ms) {
        const auto now = t0 + std::chrono::milliseconds(ms);
        // Unrelated stdin/socket wakes and setpoint changes must not re-anchor.
        schedule.synchronize(true, now);
        const bool due = ms > 0 && ms % 50 == 0;
        assert(schedule.take_due(now) == due);
        assert(!schedule.take_due(now)); // One sample at most, never catch up.
        assert(schedule.poll_timeout_ms(now, {}) == std::min(25, 50 - ms % 50));
    }
    assert(schedule.poll_timeout_ms(t0 + std::chrono::microseconds(1049999), {}) == 1);
    assert(schedule.poll_timeout_ms(t0 + std::chrono::milliseconds(1050), {}) == 0);
    std::cout << "  -> I07B T02/T03: PASS (20 exact nominal slots; 1001 unrelated wakes; ceil sub-ms wait)\n";
}

void test_i07b_late_and_inactive_schedule() {
    ControllerPublicationSchedule schedule;
    const Clock::time_point t0{};
    schedule.synchronize(true, t0);
    const auto late = t0 + std::chrono::hours(24);
    assert(schedule.take_due(late)); // Constant work, not 1,728,000 catch-up frames.
    for (int i = 0; i < 10000; ++i) assert(!schedule.take_due(late));
    assert(schedule.poll_timeout_ms(late, {}) == 25);
    schedule.synchronize(false, late);
    for (int i = 0; i < 10000; ++i) {
        assert(!schedule.take_due(late));
        assert(schedule.poll_timeout_ms(late, {}) == 25);
    }
    schedule.synchronize(true, late);
    assert(!schedule.take_due(late));
    assert(!schedule.take_due(late + std::chrono::milliseconds(49)));
    assert(schedule.take_due(late + std::chrono::milliseconds(50)));
    std::cout << "  -> I07B T04/T09: PASS (24h late skips missed slots; inactive positive waits; fresh episode)\n";
}

void test_i07b_active_timeout_waits() {
    const Clock::time_point t0{};
    ControllerPublicationSchedule schedule;
    ControllerStateMachine sm(500);
    assert(!sm.next_timeout_deadline());
    sm.on_tcp_connected(t0);
    assert(sm.next_timeout_deadline() == t0 + std::chrono::milliseconds(7000));
    assert(schedule.poll_timeout_ms(t0 + std::chrono::milliseconds(6993), sm.next_timeout_deadline()) == 7);
    sm.on_authenticated(t0);
    assert(!sm.next_timeout_deadline());
    sm.set_peer_readiness(PeerReadiness::Online);
    const auto unstop = sm.handle_user_unstop(t0);
    assert(unstop);
    assert(sm.next_timeout_deadline() == t0 + std::chrono::milliseconds(500));
    sm.mark_unstop_fully_sent(t0 + std::chrono::milliseconds(100));
    assert(sm.next_timeout_deadline() == t0 + std::chrono::milliseconds(500)); // Idle first.
    assert(schedule.poll_timeout_ms(t0 + std::chrono::milliseconds(499), sm.next_timeout_deadline()) == 1);
    assert(schedule.poll_timeout_ms(t0 + std::chrono::milliseconds(500), sm.next_timeout_deadline()) == 0);
    assert(sm.check_timeouts(t0 + std::chrono::milliseconds(500)).idle_stop);
    assert(!sm.next_timeout_deadline());
    ControllerStateMachine normal;
    normal.on_tcp_connected(t0); normal.on_authenticated(t0);
    normal.set_peer_readiness(PeerReadiness::Online);
    assert(normal.handle_user_unstop(t0));
    normal.mark_unstop_fully_sent(t0 + std::chrono::milliseconds(100));
    assert(normal.next_timeout_deadline() == t0 + std::chrono::milliseconds(1100));
    std::cout << "  -> I07B T07: PASS (nearest auth/idle/full-TX UNSTOP deadlines; expiry unchanged)\n";
}

void test_i07b_schedule_with_blocked_tx() {
    TxFixture f(1000000);
    f.publishing();
    ControllerPublicationSchedule schedule;
    schedule.synchronize(f.sm.should_publish_control(), f.t0);
    for (int ms = 50; ms <= 500000; ms += 50) {
        const auto now = f.t0 + std::chrono::milliseconds(ms);
        assert(schedule.take_due(now));
        if (f.tx.empty()) assert(f.tx.enqueue(control_snapshot(f.sm)));
        f.step(0, IoStatus::WouldBlock, ms);
        assert(f.tx.queued_events() == 0 && f.sm.current_seq() == 2);
        assert(schedule.poll_timeout_ms(now, f.sm.next_timeout_deadline()) > 0);
    }
    assert(f.sm.handle_user_set(-10, 20, f.t0 + std::chrono::milliseconds(500000)) ==
           ControllerStateMachine::SetResult::AcceptedUpdatedSetpoint);
    f.drain(); // Only original bounded frame can remain; no stale FIFO.
    assert_stream(f.sent, wire(ControlState{2, 65, -25}), 1);
    assert(schedule.take_due(f.t0 + std::chrono::milliseconds(500050)));
    const auto fresh = control_snapshot(f.sm);
    assert(fresh.control_seq == 3 && fresh.throttle == -10 && fresh.steering == 20);
    std::cout << "  -> I07B T05: PASS (10000 blocked ticks; no allocation/backlog; next snapshot latest)\n";
}
} // namespace

int main() {
    std::cout << "========================================" << std::endl;
    std::cout << " Running Controller Unit Tests (Member 2)" << std::endl;
    std::cout << "========================================" << std::endl;

    test_command_parser();
    test_f05_integer_boundaries();
    test_input_authority_epoch_lease_source();
    test_automatic_input_does_not_refresh_idle();
    test_retire_after_vehicle_safe();
    test_c03_set_while_stopped_or_waiting();
    test_c05_unstop_negative_result();
    test_c06_mismatched_unstop_result();
    test_c08_arming_and_publication();
    test_c09_operator_idle_timeout();
    test_c13_idle_while_waiting_unstop();
    test_unstop_timeout_precedes_default_idle();
    test_hmac_sha256();
    test_i05b_partial_control_stop();
    test_i05b_zero_byte_control_stop();
    test_i05b_partial_unstop_stop();
    test_i05b_stop_unstop_order_and_cancellation();
    test_i05b_canceled_completion_correlation();
    test_i05b_bounded_backpressure();
    test_i05b_fatal_pending_stop();
    test_i05b_other_partial_frame();
    test_c07a_exact_timeout_retirement();
    test_c07b_delayed_partial_tx();
    test_c07c_result_dispatch_deadline();
    test_c07d_tx_retirement_no_replay();
    test_c07e_explicit_new_session();
    test_c06_stop_offline_cancellation();
    test_c07_completion_clock_after_send();
    test_i05d_zero_byte_control_and_reactivation();
    test_i05d_partial_control_teardown();
    test_i05d_pending_unstop_retirement();
    test_i05d_stop_fifo_and_queued_unstop();
    test_i05d_blocked_tx_bounded();
    test_i05e_fresh_and_shared_namespace();
    test_i05e_last_valid_each_type();
    test_i05e_stop_exhaustion_partial_retirement();
    test_i05e_periodic_and_idle_exhaustion();
    test_i05e_offline_and_fresh_session();
    test_i07b_nominal_deadlines_and_wakeups();
    test_i07b_late_and_inactive_schedule();
    test_i07b_active_timeout_waits();
    test_i07b_schedule_with_blocked_tx();

    std::cout << "========================================" << std::endl;
    std::cout << " ALL CONTROLLER TESTS PASSED! (42/42; scoped unit tests, NOT full C10/E2E)" << std::endl;
    std::cout << "========================================" << std::endl;
    return 0;
}
