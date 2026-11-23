#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

#include "src/controller/command.hpp"
#include "src/controller/hmac_sha256.hpp"
#include "src/controller/state_machine.hpp"

using namespace vctl::controller;

// ─── Bài kiểm thử 1: Bộ phân tích cú pháp lệnh (Command Parser) ──────────────
void test_command_parser() {
    std::cout << "[TEST] Kiểm thử bóc tách cú pháp lệnh..." << std::endl;

    // Dòng trống hoặc toàn dấu cách: phải bỏ qua, không sinh lỗi
    assert(!parse_command("").has_value());
    assert(!parse_command("   \t  \r\n").has_value());

    // Lệnh help hợp lệ
    auto res_help = parse_command("help");
    assert(res_help.has_value());
    assert(std::holds_alternative<Command>(*res_help));
    assert(std::holds_alternative<CmdHelp>(std::get<Command>(*res_help)));

    // Lệnh help có kèm tham số thừa: phải báo lỗi cú pháp
    auto res_help_extra = parse_command("help me");
    assert(res_help_extra.has_value());
    assert(std::holds_alternative<ParseError>(*res_help_extra));

    // Lệnh stop (cho phép có khoảng trắng thừa ở hai đầu)
    auto res_stop = parse_command("  stop  ");
    assert(res_stop.has_value());
    assert(std::holds_alternative<CmdStop>(std::get<Command>(*res_stop)));

    // Lệnh unstop
    auto res_unstop = parse_command("unstop");
    assert(res_unstop.has_value());
    assert(std::holds_alternative<CmdUnstop>(std::get<Command>(*res_unstop)));

    // Lệnh quit
    auto res_quit = parse_command("quit");
    assert(res_quit.has_value());
    assert(std::holds_alternative<CmdQuit>(std::get<Command>(*res_quit)));

    // Lệnh set với các giá trị hợp lệ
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

    // Lệnh set với giá trị vượt ngưỡng ngoài [-100, 100] hoặc sai kiểu dữ liệu
    assert(std::holds_alternative<ParseError>(*parse_command("set 101 0")));
    assert(std::holds_alternative<ParseError>(*parse_command("set 0 -101")));
    assert(std::holds_alternative<ParseError>(*parse_command("set 50")));
    assert(std::holds_alternative<ParseError>(*parse_command("set 50 10 extra")));
    assert(std::holds_alternative<ParseError>(*parse_command("set abc def")));

    // Lệnh lạ không được hỗ trợ
    assert(std::holds_alternative<ParseError>(*parse_command("drive")));

    std::cout << "  -> Command parser: ĐẠT (PASS)" << std::endl;
}

// ─── Bài kiểm thử 2: C03 — Không được phép 'set' khi xe đang STOPPED/WAITING ───
void test_c03_set_while_stopped_or_waiting() {
    std::cout << "[TEST] C03: Kiểm tra cấm set khi đang STOPPED / WAITING..." << std::endl;

    ControllerStateMachine sm(2000);
    auto now = std::chrono::steady_clock::now();

    // 1. Khởi tạo ban đầu: ở trạng thái STOPPED -> Phải từ chối lệnh set
    auto r1 = sm.handle_user_set(50, 10, now);
    assert(r1 == ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(sm.desired_throttle() == 0);
    assert(sm.desired_steering() == 0);
    assert(!sm.should_publish_control());

    // 2. Đã xác thực và xe ONLINE nhưng người dùng chưa mở khóa (vẫn STOPPED)
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto r2 = sm.handle_user_set(80, 20, now);
    assert(r2 == ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(sm.desired_throttle() == 0);
    assert(!sm.should_publish_control());

    // 3. Người dùng vừa gõ unstop -> Chuyển sang WAITING_UNSTOP_RESULT, vẫn cấm set
    auto unstop_msg = sm.handle_user_unstop(now);
    assert(unstop_msg.has_value());
    assert(sm.operator_state() == OperatorState::WaitingUnstopResult);

    auto r3 = sm.handle_user_set(40, -10, now);
    assert(r3 == ControllerStateMachine::SetResult::RejectedNotArmed);
    assert(sm.desired_throttle() == 0);
    assert(!sm.should_publish_control());

    std::cout << "  -> C03: ĐẠT (PASS)" << std::endl;
}

// ─── Bài kiểm thử 3: C05 — Xử lý kết quả mở khóa thất bại từ xe ──────────────
void test_c05_unstop_negative_result() {
    std::cout << "[TEST] C05: Xử lý xe từ chối mở khóa (result_code != 0)..." << std::endl;

    ControllerStateMachine sm(2000);
    auto now = std::chrono::steady_clock::now();
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(now);
    assert(unstop.has_value());
    const uint32_t seq = unstop->command_seq;

    sm.mark_unstop_fully_sent(now);

    // Giả lập xe trả về lỗi: BACKEND_FAULT (mã lỗi = 1)
    vctl::protocol::UnstopResult res;
    res.command_seq = seq;
    res.result_code = 1;

    auto outcome = sm.handle_unstop_result(res);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Rejected);
    assert(sm.operator_state() == OperatorState::Stopped);
    assert(sm.desired_throttle() == 0);
    assert(!sm.should_publish_control());

    std::cout << "  -> C05: ĐẠT (PASS)" << std::endl;
}

// ─── Bài kiểm thử 4: C06 — Bỏ qua gói UNSTOP_RESULT không khớp số thứ tự seq ──
void test_c06_mismatched_unstop_result() {
    std::cout << "[TEST] C06: Bỏ qua UNSTOP_RESULT sai lệch số thứ tự seq..." << std::endl;

    ControllerStateMachine sm(2000);
    auto now = std::chrono::steady_clock::now();
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(now);
    assert(unstop.has_value());
    const uint32_t expected_seq = unstop->command_seq;

    sm.mark_unstop_fully_sent(now);

    // Giả lập gói tin phản hồi mang số thứ tự khác (bị delay hoặc lạc gói tin cũ)
    vctl::protocol::UnstopResult res;
    res.command_seq = expected_seq + 99;
    res.result_code = 0; // Báo OK nhưng sai seq!

    auto outcome = sm.handle_unstop_result(res);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Ignored);
    // Vẫn phải ở nguyên trạng thái WAITING_UNSTOP_RESULT chờ gói đúng
    assert(sm.operator_state() == OperatorState::WaitingUnstopResult);

    std::cout << "  -> C06: ĐẠT (PASS)" << std::endl;
}

// ─── Bài kiểm thử 5: C08 — Mở khóa thành công và phát xung nhịp điều khiển ────
void test_c08_arming_and_publication() {
    std::cout << "[TEST] C08: Mở khóa hợp lệ và kiểm tra chu kỳ phát lệnh..." << std::endl;

    ControllerStateMachine sm(2000);
    auto now = std::chrono::steady_clock::now();
    sm.on_authenticated(now);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(now);
    assert(unstop.has_value());
    assert(unstop->command_seq == 1);
    sm.mark_unstop_fully_sent(now);

    // Gói phản hồi mở khóa khớp seq và thành công (result_code = 0)
    vctl::protocol::UnstopResult res{1, 0};
    auto outcome = sm.handle_unstop_result(res);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Armed);
    assert(sm.operator_state() == OperatorState::ArmedWaitInput);
    assert(!sm.should_publish_control()); // Chưa phát lệnh cho tới khi người dùng gõ set

    // Người dùng nhập lệnh lái hợp lệ
    auto r = sm.handle_user_set(60, -30, now);
    assert(r == ControllerStateMachine::SetResult::AcceptedNewPublishing);
    assert(sm.operator_state() == OperatorState::Publishing);
    assert(sm.should_publish_control());

    // Sinh gói ControlState thứ nhất: seq = 2
    auto ctrl1 = sm.create_control_state();
    assert(ctrl1.control_seq == 2);
    assert(ctrl1.throttle == 60);
    assert(ctrl1.steering == -30);

    // Sinh gói ControlState thứ hai ở nhịp kế tiếp: seq = 3
    auto ctrl2 = sm.create_control_state();
    assert(ctrl2.control_seq == 3);
    assert(ctrl2.throttle == 60);
    assert(ctrl2.steering == -30);

    std::cout << "  -> C08: ĐẠT (PASS)" << std::endl;
}

// ─── Bài kiểm thử 6: C09 — Tự động phanh khi người lái nhàn rỗi quá 2000ms ────
void test_c09_operator_idle_timeout() {
    std::cout << "[TEST] C09: Kiểm tra cơ chế tự phanh sau 2000ms nhàn rỗi..." << std::endl;

    ControllerStateMachine sm(2000); // Giới hạn nhàn rỗi 2000ms
    auto t0 = std::chrono::steady_clock::now();
    sm.on_authenticated(t0);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(t0);
    sm.mark_unstop_fully_sent(t0);
    sm.handle_unstop_result(vctl::protocol::UnstopResult{unstop->command_seq, 0});

    sm.handle_user_set(70, 0, t0);
    assert(sm.operator_state() == OperatorState::Publishing);

    // Thời gian trôi qua 1500ms — chưa vượt ngưỡng 2000ms -> vẫn tiếp tục chạy
    auto t1 = t0 + std::chrono::milliseconds(1500);
    auto ev1 = sm.check_timeouts(t1);
    assert(!ev1.idle_stop.has_value());
    assert(sm.operator_state() == OperatorState::Publishing);

    // Thời gian trôi qua 2001ms — vượt ngưỡng 2000ms -> Kích hoạt dừng khẩn cấp OPERATOR_IDLE
    auto t2 = t0 + std::chrono::milliseconds(2001);
    auto ev2 = sm.check_timeouts(t2);
    assert(ev2.idle_stop.has_value());
    assert(ev2.idle_stop->reason == 2); // 2 = OPERATOR_IDLE
    assert(sm.operator_state() == OperatorState::Stopped);
    assert(sm.desired_throttle() == 0);
    assert(!sm.should_publish_control());

    // Các lần kiểm tra tiếp theo không được gửi lặp lại Stop liên tục
    auto t3 = t0 + std::chrono::milliseconds(3000);
    auto ev3 = sm.check_timeouts(t3);
    assert(!ev3.idle_stop.has_value());

    std::cout << "  -> C09: ĐẠT (PASS)" << std::endl;
}

// ─── Bài kiểm thử 7: C13 — Hết hạn nhàn rỗi khi đang ở WAITING_UNSTOP_RESULT ──
void test_c13_idle_while_waiting_unstop() {
    std::cout << "[TEST] C13: Hết hạn nhàn rỗi khi đang chờ mở khóa..." << std::endl;

    ControllerStateMachine sm(2000);
    auto t0 = std::chrono::steady_clock::now();
    sm.on_authenticated(t0);
    sm.set_peer_readiness(PeerReadiness::Online);

    auto unstop = sm.handle_user_unstop(t0);
    sm.mark_unstop_fully_sent(t0);
    assert(sm.operator_state() == OperatorState::WaitingUnstopResult);

    // Hết hạn 2000ms mà không nhận được phản hồi
    auto t1 = t0 + std::chrono::milliseconds(2100);
    auto ev = sm.check_timeouts(t1);
    assert(ev.idle_stop.has_value());
    assert(sm.operator_state() == OperatorState::Stopped);

    // Sau đó gói UNSTOP_RESULT muộn mới đến: KHÔNG ĐƯỢC mở khóa xe!
    vctl::protocol::UnstopResult late_res{unstop->command_seq, 0};
    auto outcome = sm.handle_unstop_result(late_res);
    assert(outcome == ControllerStateMachine::UnstopResultOutcome::Ignored);
    assert(sm.operator_state() == OperatorState::Stopped);

    std::cout << "  -> C13: ĐẠT (PASS)" << std::endl;
}

// ─── Bài kiểm thử 8: Mật mã HMAC-SHA256 theo chuẩn RFC 4231 ──────────────────
void test_hmac_sha256() {
    std::cout << "[TEST] Kiểm thử vector mẫu HMAC-SHA256 RFC 4231..." << std::endl;

    // Test vector 2 từ chuẩn RFC 4231:
    // Khóa = "Jefe" (4 bytes)
    // Dữ liệu = "what do ya want for nothing?" (28 bytes)
    // Giá trị băm chuẩn: 5bdcc146bf60754e6a042426089575e7fb1e687ce6a74e4904579e0000a6e87f
    const std::string key = "Jefe";
    const std::string data = "what do ya want for nothing?";

    auto mac = vctl::crypto::hmac_sha256(
        reinterpret_cast<const uint8_t*>(key.data()), key.size(),
        reinterpret_cast<const uint8_t*>(data.data()), data.size());

    const uint8_t expected[32] = {
        0x5b, 0xdc, 0xc1, 0x46, 0xbf, 0x60, 0x75, 0x4e,
        0x6a, 0x04, 0x24, 0x26, 0x08, 0x95, 0x75, 0xe7,
        0xfb, 0x1e, 0x68, 0x7c, 0xe6, 0xa7, 0x4e, 0x49,
        0x04, 0x57, 0x9e, 0x00, 0x00, 0xa6, 0xe8, 0x7f
    };

    for (int i = 0; i < 32; ++i) {
        assert(mac[i] == expected[i]);
    }

    std::cout << "  -> HMAC-SHA256 RFC 4231: ĐẠT (PASS)" << std::endl;
}

int main() {
    std::cout << "=== BẮT ĐẦU CHẠY CÁC BÀI KIỂM THỬ CONTROLLER ===" << std::endl;

    test_command_parser();
    test_c03_set_while_stopped_or_waiting();
    test_c05_unstop_negative_result();
    test_c06_mismatched_unstop_result();
    test_c08_arming_and_publication();
    test_c09_operator_idle_timeout();
    test_c13_idle_while_waiting_unstop();
    test_hmac_sha256();

    std::cout << "\n>>> TOÀN BỘ 8 BÀI KIỂM THỬ CONTROLLER ĐỀU ĐẠT CHUẨN! <<<" << std::endl;
    return 0;
}
