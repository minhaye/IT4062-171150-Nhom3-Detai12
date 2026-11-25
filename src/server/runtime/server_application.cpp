#include "server/runtime/server_state.hpp"

#include <algorithm>
#include <variant>

namespace vctl::server_runtime {

// STOP hủy UNSTOP chưa phát byte; với UNSTOP đã gửi một phần/đã gửi hết,
// giữ lại correlation để loại bỏ kết quả OK đến muộn.
void Server::cancel_unstop(PairFlow& state, Peer& vehicle) {
    if (!state.unstop || state.unstop->canceled) return;
    const auto seq = state.unstop->sequence;
    vehicle.required.erase(std::remove_if(vehicle.required.begin(), vehicle.required.end(),
        [seq](const protocol::Message& msg) {
            const auto* item = std::get_if<protocol::Unstop>(&msg);
            return item && item->command_seq == seq;
        }), vehicle.required.end());
    if (vehicle.tx_unstop_seq == seq && !vehicle.tx.started()) {
        vehicle.tx.clear();
        vehicle.tx_kind = TxKind::None;
        vehicle.tx_unstop_seq.reset();
    }
    if (!state.unstop->started && !state.unstop->sent) {
        state.unstop.reset();
    } else {
        state.unstop->canceled = true;
        state.unstop->cancellation_deadline = Clock::now() + 1000ms;
    }
}

// Kiểm tra lệnh Controller theo trạng thái cặp, giá trị và số thứ tự chung.
// STOP hợp lệ vẫn có tác dụng khi cũ; hủy control chưa gửi và giao dịch UNSTOP.
void Server::handle_controller(Peer& peer, const protocol::Message& message) {
    PairFlow& state = flow(peer);
    // Kiểm tra số thứ tự mới: bắt đầu từ 1 và luôn lớn hơn mốc đã chấp nhận.
    // The validator belongs to the Controller session, including Vehicle-offline time.
    auto check_seq = [&](std::uint32_t seq) {
        return seq != 0 && (state.controller_watermark != 0 || seq == 1) &&
               seq > state.controller_watermark;
    };
    Peer* vehicle = counterpart(peer);
    // Dù đang WAITING vẫn giữ nguyên validation/ERROR behavior của M3-A1.
    if (!state.active || !vehicle) {
        state.active = false;
        auto decision = server::check_waiting_message(server::EndpointRole::Controller, message);
        // Keep role/value errors first. Refine only the availability verdict,
        // without accepting, consuming or caching any offline command.
        if (decision.error_code == 3) {
            bool valid_sequence = true;
            if (const auto* control = std::get_if<protocol::ControlState>(&message))
                valid_sequence = check_seq(control->control_seq);
            else if (const auto* unstop = std::get_if<protocol::Unstop>(&message))
                valid_sequence = check_seq(unstop->command_seq);
            else if (const auto* stop = std::get_if<protocol::Stop>(&message))
                valid_sequence = state.controller_watermark != 0 || stop->command_seq == 1;
            if (!valid_sequence) decision.error_code = 5;
        }
        if (decision.action == server::WaitingAction::RejectAndClose)
            failure(peer, protocol::ErrorMessage{decision.error_code,
                static_cast<std::uint8_t>(protocol::message_type(message))});
        else if (decision.action == server::WaitingAction::Reject)
            error(peer, decision.error_code,
                  static_cast<std::uint8_t>(protocol::message_type(message)));
        return;
    }
    const auto type = static_cast<std::uint8_t>(protocol::message_type(message));
    // Kiểm tra ga hoặc góc lái nằm trong miền [-100, 100].
    auto normalized = [](std::int16_t x) { return x >= -100 && x <= 100; };
    if (const auto* control = std::get_if<protocol::ControlState>(&message)) {
        if (!normalized(control->throttle) || !normalized(control->steering)) {
            error(peer, 4, type); return;
        }
        if (!check_seq(control->control_seq)) { error(peer, 5, type); return; }
        state.controller_watermark = control->control_seq;
        state.gate.offer(*control, peer.generation);
        update_tx_episode(*vehicle, Clock::now());
    } else if (const auto* stop = std::get_if<protocol::Stop>(&message)) {
        if (stop->command_seq == 0 || (stop->reason != 1 && stop->reason != 3)) {
            error(peer, 2, type); return;
        }
        // Invalid-first is not stale: no accepted Controller command exists yet.
        if (state.controller_watermark == 0 && stop->command_seq != 1) {
            error(peer, 5, type); return;
        }
        // Một STOP được ủy quyền vẫn có tác dụng dù sequence đã cũ.
        if (check_seq(stop->command_seq)) state.controller_watermark = stop->command_seq;
        state.gate.stop_normal_controls();
        cancel_unstop(state, *vehicle);
        (void)required(*vehicle, *stop);
    } else if (const auto* unstop = std::get_if<protocol::Unstop>(&message)) {
        if (!check_seq(unstop->command_seq)) { error(peer, 5, type); return; }
        if (state.unstop) { error(peer, 2, type); return; }
        state.controller_watermark = unstop->command_seq;
        state.unstop = PairFlow::UnstopTxn{unstop->command_seq, peer.generation,
                                            vehicle->generation};
        if (!required(*vehicle, *unstop)) state.unstop.reset();
    } else {
        error(peer, 2, type);
    }
}

// Ngừng định tuyến cặp và xếp lỗi đóng Vehicle khi mất đồng bộ receipt/giao dịch.
void Server::fatal_vehicle(Peer& peer, std::uint8_t related) {
    // Unsolicited receipt/result là mất đồng bộ. Không route thêm dữ liệu.
    flow(peer).active = false;
    failure(peer, protocol::ErrorMessage{5, related});
}

// Kiểm tra receipt, kết quả UNSTOP, telemetry và trạng thái do Vehicle gửi.
// Chỉ chuyển kết quả đúng phiên/cặp ACTIVE; bỏ kết quả bị hủy và không tạo trạng thái giả.
void Server::handle_vehicle(Peer& peer, const protocol::Message& message) {
    PairFlow& state = flow(peer);
    const auto type = static_cast<std::uint8_t>(protocol::message_type(message));
    if (const auto* receipt = std::get_if<protocol::ControlReceived>(&message)) {
        const auto verdict = state.gate.acknowledge(receipt->control_seq, Clock::now());
        update_tx_episode(peer, Clock::now());
        if (verdict != server::ControlGate::Receipt::Matched) {
            fatal_vehicle(peer, type);
        } else if (!state.active) {
            // Receipt kết thúc barrier Controller cũ, lúc này mới có thể mở phiên mới.
            activate(peer);
        }
        return;
    }
    if (const auto* result = std::get_if<protocol::UnstopResult>(&message)) {
        if (result->result_code > 4 || !state.unstop ||
            result->command_seq != state.unstop->sequence ||
            peer.generation != state.unstop->vehicle || !state.unstop->sent) {
            fatal_vehicle(peer, type); return;
        }
        const bool canceled = state.unstop->canceled;
        Peer* controller = find(state.unstop->controller);
        state.unstop.reset();
        if (!canceled && controller && state.active) (void)required(*controller, *result);
        return;
    }
    if (const auto* telemetry = std::get_if<protocol::Telemetry>(&message)) {
        if (telemetry->applied_throttle < -100 || telemetry->applied_throttle > 100 ||
            telemetry->applied_steering < -100 || telemetry->applied_steering > 100) {
            error(peer, 4, type); return;
        }
        if (telemetry->telemetry_seq == 0 ||
            (state.telemetry_watermark == 0 && telemetry->telemetry_seq != 1) ||
            telemetry->telemetry_seq <= state.telemetry_watermark) {
            error(peer, 5, type); return;
        }
        state.telemetry_watermark = telemetry->telemetry_seq;
        if (state.active) {
            Peer* controller = counterpart(peer);
            if (controller) {
                controller->latest_telemetry = *telemetry;
                update_tx_episode(*controller, Clock::now());
            }
        }
        return;
    }
    if (const auto* status = std::get_if<protocol::VehicleStatus>(&message)) {
        if (status->control_mode > 1 || status->reason > 6) {
            error(peer, 7, type); return;
        }
        if (state.active) {
            Peer* controller = counterpart(peer);
            if (controller) (void)required(*controller, *status);
        }
        return;
    }
    error(peer, 2, type);
}

} // namespace vctl::server_runtime
