#include "vehicle/vehicle_safety.hpp"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>

using vctl::vehicle::VehicleSafety;
using vctl::protocol::ControlState;
using vctl::protocol::Stop;
using vctl::protocol::Unstop;
using namespace std::chrono_literals;

int main() {
    using Result = VehicleSafety::ArmResult;
    const VehicleSafety::TimePoint start{};
    VehicleSafety safety(true); // Backend mô phỏng sẵn sàng.

    // Chưa nhận PEER_STATUS(ONLINE): không receipt, không backend command.
    assert(!safety.control(ControlState{1, 30, 0}, start).receipt);
    assert(safety.unstop(Unstop{1}, start) == Result::NotReady);
    assert(safety.status().control_mode == 0);

    safety.peer_online();
    assert(safety.status().reason == 2);
    // SAFE_LOCKED vẫn ACK ứng dụng một control đúng, nhưng không actuate.
    const auto locked = safety.control(ControlState{10, 40, -20}, start);
    assert(locked.receipt && !locked.command);
    assert(safety.last_applied_control_seq() == 0);
    assert(!safety.tick(start + 400ms)); // SAFE không bị overwrite bởi timeout.
    assert(safety.status().reason == 2);

    // UNSTOP hợp lệ chỉ arm; lệnh đã nhận trước UNSTOP không được replay.
    assert(safety.unstop(Unstop{11}, start + 400ms) == Result::Ok);
    assert(safety.armed() && safety.status().control_mode == 0);
    assert(!safety.control(ControlState{11, 40, 0}, start + 401ms).receipt);
    assert(!safety.control(ControlState{12, 101, 0}, start + 401ms).receipt);
    const auto send = safety.control(ControlState{12, -15, 25}, start + 402ms);
    assert(send.receipt && send.command.has_value());
    assert(safety.status().control_mode == 0);
    assert(safety.backend_accepted(send.command->sequence, send.command->epoch,
                                   start + 403ms));
    assert(safety.status().control_mode == 1 && safety.status().reason == 3);
    assert(safety.last_applied_control_seq() == 12);
    assert(safety.applied_throttle() == -15 && safety.applied_steering() == 25);
    assert(!safety.tick(start + 651ms));
    assert(safety.tick(start + 652ms)); // Đúng biên 250 ms.
    assert(!safety.armed() && safety.status().reason == 5);
    assert(safety.applied_throttle() == 0 && safety.applied_steering() == 0);
    // Sau timeout, nhận control mới cũng không tự mở khóa.
    assert(safety.control(ControlState{13, 50, 0}, start + 660ms).receipt);
    assert(safety.status().reason == 5);

    // STOP hợp lệ có hiệu lực ngay dù sequence cũ, không hạ watermark.
    assert(safety.stop(Stop{2, 1}));
    assert(safety.status().reason == 4 && !safety.armed());
    assert(safety.unstop(Unstop{12}, start + 700ms) == Result::StaleSequence);
    assert(!safety.stop(Stop{0, 1}));
    assert(!safety.stop(Stop{2, 2}));
    assert(safety.stop(Stop{0, 2})); // Server shutdown đặc biệt.

    // Late backend ACK sau STOP bị loại, không hồi sinh CONTROLLED.
    assert(safety.unstop(Unstop{14}, start + 710ms) == Result::Ok);
    const auto before_stop = safety.control(ControlState{15, 60, -10}, start + 720ms);
    assert(before_stop.command);
    assert(safety.stop(Stop{16, 3}));
    assert(!safety.backend_accepted(15, before_stop.command->epoch, start + 721ms));
    assert(safety.status().control_mode == 0 && safety.status().reason == 4);

    // Backend lỗi: reject UNSTOP, sau phục hồi vẫn SAFE_LOCKED.
    safety.backend_fault();
    assert(safety.status().reason == 6);
    safety.set_backend_ready(false); // Backend fault phải ưu tiên reason NOT_READY.
    assert(safety.status().reason == 6);
    assert(safety.unstop(Unstop{17}, start + 730ms) == Result::BackendFault);
    safety.backend_recovered();
    safety.set_backend_ready(true);
    assert(!safety.armed() && safety.status().reason == 6);
    // Offline/Online không được xóa lý do BACKEND_FAULT khi chưa có ACK mới.
    safety.peer_offline();
    safety.peer_online();
    assert(safety.status().reason == 6 && !safety.armed());
    assert(safety.unstop(Unstop{18}, start + 740ms) == Result::Ok);
    assert(safety.status().reason == 6); // Arm không xóa reason có ý nghĩa.
    const auto after_recovery = safety.control(ControlState{19, 30, 0}, start + 741ms);
    assert(after_recovery.command);
    assert(safety.backend_accepted(19, after_recovery.command->epoch, start + 742ms));
    assert(safety.status().reason == 3);

    // A newer unsubmitted control must not overwrite the actually issued token.
    const auto old = safety.control(ControlState{20, 10, 0}, start + 750ms);
    const auto newest = safety.control(ControlState{21, 20, 0}, start + 751ms);
    assert(old.command && newest.receipt && !newest.command);
    assert(!safety.backend_accepted(21, old.command->epoch, start + 752ms));
    assert(safety.backend_accepted(20, old.command->epoch, start + 752ms));
    const auto promoted = safety.release_latest(start + 752ms);
    assert(promoted && promoted->sequence == 21);
    assert(safety.backend_accepted(21, promoted->epoch, start + 752ms));
    assert(safety.last_applied_control_seq() == 21);

    // OFFLINE/TCP error phải SAFE ngay, không phụ thuộc timeout.
    safety.transport_lost();
    assert(!safety.armed() && !safety.peer_active());
    assert(safety.status().control_mode == 0);
    assert(safety.applied_throttle() == 0);
    assert(!safety.backend_accepted(21, promoted->epoch, start + 755ms));

    // Controller mới sau OFFLINE được dùng seq=1; không so với watermark cũ.
    safety.peer_online();
    assert(safety.unstop(Unstop{1}, start + 800ms) == Result::Ok);
    auto fresh = safety.control(ControlState{2, 1, 2}, start + 801ms);
    assert(fresh.receipt && fresh.command);
    assert(safety.backend_accepted(2, fresh.command->epoch, start + 802ms));
    assert(safety.last_applied_control_seq() == 2);

    // Vehicle-only reconnect bắt đầu SAFE; Server có thể forward seq tiếp diễn.
    VehicleSafety reconnected(true);
    reconnected.peer_online();
    assert(reconnected.control(ControlState{53, 15, 0}, start).receipt);
    assert(reconnected.unstop(Unstop{54}, start) == Result::Ok);
    assert(reconnected.control(ControlState{55, 15, 0}, start).command);

    // Backend chưa ready không thể arm, sau ready phải có UNSTOP mới.
    VehicleSafety not_ready;
    not_ready.peer_online();
    assert(not_ready.unstop(Unstop{1}, start) == Result::NotReady);
    not_ready.set_backend_ready(true);
    assert(!not_ready.armed());
    assert(not_ready.unstop(Unstop{2}, start) == Result::Ok);

    std::cout << "PASS M3 VehicleSafety: locked/arm/freshness/STOP/backend/reconnect/epoch\n";
}
