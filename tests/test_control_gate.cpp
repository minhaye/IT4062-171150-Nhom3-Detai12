#include "server/control/control_gate.hpp"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>

using vctl::server::ControlGate;
using vctl::protocol::ControlState;
using namespace std::chrono_literals;

namespace {
ControlState state(std::uint32_t seq) { return {seq, 0, 0}; }
}

int main() {
    using Stage = ControlGate::Stage;
    using Receipt = ControlGate::Receipt;
    const ControlGate::TimePoint t{};

    // Chưa gửi byte nào thì luôn chọn snapshot mới nhất.
    ControlGate gate;
    assert(!gate.receipt_deadline().has_value());
    gate.offer(state(100), 11);
    gate.offer(state(101), 11);
    assert(gate.stage() == Stage::Selected);
    assert(!gate.receipt_deadline().has_value());
    assert(gate.selected()->control.control_seq == 101);
    assert(!gate.has_outstanding_barrier());
    assert(gate.acknowledge(101, t) == Receipt::Unsolicited);
    assert(!gate.on_positive_tx(0));

    // Barrier chỉ chiếm từ byte dương đầu tiên, receipt timer chờ full send.
    assert(gate.on_positive_tx(1));
    assert(gate.stage() == Stage::PartialTx);
    assert(!gate.receipt_deadline().has_value());
    gate.offer(state(102), 11);
    gate.offer(state(103), 11);
    gate.offer(state(104), 11);
    assert(gate.selected()->control.control_seq == 101);
    assert(gate.latest_pending()->control.control_seq == 104);
    assert(gate.acknowledge(101, t) == Receipt::TooEarly);
    assert(!gate.receipt_expired(t + 2000ms));
    assert(gate.on_positive_tx(7));
    assert(gate.on_full_tx(t + 2000ms));
    assert(gate.stage() == Stage::AwaitReceipt);
    assert(gate.receipt_deadline() == t + 2500ms);
    assert(!gate.on_full_tx(t + 2100ms));
    assert(!gate.receipt_expired(t + 2499ms));
    assert(gate.receipt_expired(t + 2500ms));
    assert(gate.acknowledge(101, t + 2500ms) == Receipt::Expired);

    // Wrong seq không hủy barrier, đúng seq trước deadline mới retire.
    assert(gate.acknowledge(100, t + 2400ms) == Receipt::WrongSequence);
    assert(gate.acknowledge(101, t + 2400ms) == Receipt::Matched);
    assert(!gate.receipt_deadline().has_value());
    assert(gate.stage() == Stage::Selected);
    assert(gate.selected()->control.control_seq == 104);
    assert(!gate.latest_pending());
    assert(gate.acknowledge(101, t + 2401ms) == Receipt::Unsolicited);

    // STOP loại bỏ zero-byte current và latest pending; không tác động partial.
    gate.stop_normal_controls();
    assert(gate.stage() == Stage::Idle);
    assert(!gate.selected());
    gate.offer(state(105), 11);
    assert(gate.on_positive_tx(1));
    gate.offer(state(106), 11);
    gate.stop_normal_controls();
    assert(gate.stage() == Stage::PartialTx);
    assert(gate.selected()->control.control_seq == 105);
    assert(!gate.latest_pending());

    // Thay Controller giữa lúc partial: không cho seq mới đè phiên cũ.
    gate.retire_controller(12); // Sai generation không làm mất barrier.
    assert(!gate.has_retiring_barrier());
    gate.retire_controller(11);
    assert(gate.has_retiring_barrier());
    gate.offer(state(1), 22); // Controller mới chưa active, không nhận lệnh.
    assert(!gate.latest_pending());
    assert(gate.on_full_tx(t));
    assert(gate.acknowledge(105, t + 100ms) == Receipt::Matched);
    assert(gate.stage() == Stage::Idle);
    assert(!gate.selected() && !gate.latest_pending());
    assert(!gate.has_retiring_barrier());

    // Vehicle reconnect phải reset toàn bộ barrier/sequence carryover.
    gate.offer(state(20), 22);
    assert(gate.on_positive_tx(1));
    assert(gate.on_full_tx(t));
    assert(gate.receipt_deadline() == t + 500ms);
    gate.reset_for_vehicle_disconnect();
    assert(!gate.receipt_deadline().has_value());
    assert(gate.stage() == Stage::Idle);
    assert(!gate.has_outstanding_barrier());
    assert(gate.acknowledge(20, t + 20ms) == Receipt::Unsolicited);

    // Controller retire trước first byte không giữ barrier và không replay.
    gate.offer(state(1), 33);
    gate.retire_controller(33);
    assert(gate.stage() == Stage::Idle);
    assert(!gate.selected());

    std::cout << "PASS M3-A2 control gate: replaceable zero-byte, partial, 500ms, "
                 "coalescing, STOP, retiring generation, reset\n";
}
