#include "server/control/application_guard.hpp"

#include <variant>

namespace vctl::server {
namespace {
constexpr std::uint8_t NOT_ALLOWED = 2;
constexpr std::uint8_t PEER_OFFLINE = 3;
constexpr std::uint8_t INVALID_CONTROL_VALUE = 4;
constexpr std::uint8_t INVALID_SEQUENCE = 5;
constexpr std::uint8_t MALFORMED_MESSAGE = 7;

// Kiểm tra giá trị ga hoặc góc lái nằm trong miền chuẩn hóa [-100, 100].
bool normalized(std::int16_t x) noexcept { return x >= -100 && x <= 100; }

// Tạo quyết định từ chối thông điệp nhưng giữ kết nối, kèm mã ERROR.
WaitingDecision reject(std::uint8_t code) noexcept {
    return {WaitingAction::Reject, code};
}
} // namespace

// Kiểm tra thông điệp theo vai trò khi cặp WAITING và trả chính sách xử lý.
// Không lưu hay định tuyến dữ liệu; receipt hoặc kết quả UNSTOP lạc yêu cầu phải đóng.
WaitingDecision check_waiting_message(EndpointRole role,
                                      const protocol::Message& message) noexcept {
    if (role == EndpointRole::Controller) {
        if (const auto* control = std::get_if<protocol::ControlState>(&message)) {
            // Enum/range trước sequence, rồi mới xét pair readiness.
            if (!normalized(control->throttle) || !normalized(control->steering))
                return reject(INVALID_CONTROL_VALUE);
            if (control->control_seq == 0) return reject(INVALID_SEQUENCE);
            return reject(PEER_OFFLINE); // Không queue/replay control trong WAITING.
        }
        if (const auto* stop = std::get_if<protocol::Stop>(&message)) {
            // Reason=2 và seq=0 chỉ dành cho STOP do Server tự phát.
            if (stop->reason != 1 && stop->reason != 3) return reject(NOT_ALLOWED);
            if (stop->command_seq == 0) return reject(INVALID_SEQUENCE);
            return reject(PEER_OFFLINE);
        }
        if (const auto* unstop = std::get_if<protocol::Unstop>(&message)) {
            if (unstop->command_seq == 0) return reject(INVALID_SEQUENCE);
            return reject(PEER_OFFLINE);
        }
        // Không cho Controller giả làm Vehicle hoặc Server.
        return reject(NOT_ALLOWED);
    }

    if (const auto* receipt = std::get_if<protocol::ControlReceived>(&message)) {
        (void)receipt;
        // Chưa có barrier: receipt là desynchronization, đóng Vehicle sau ERROR.
        return {WaitingAction::RejectAndClose, INVALID_SEQUENCE};
    }
    if (std::holds_alternative<protocol::UnstopResult>(message)) {
        // Chưa có UNSTOP transaction hợp lệ: không được nhận kết quả không liên kết.
        return {WaitingAction::RejectAndClose, INVALID_SEQUENCE};
    }
    if (const auto* telemetry = std::get_if<protocol::Telemetry>(&message)) {
        if (telemetry->telemetry_seq == 0) return reject(INVALID_SEQUENCE);
        if (!normalized(telemetry->applied_throttle) ||
            !normalized(telemetry->applied_steering)) return reject(INVALID_CONTROL_VALUE);
        // WAITING: không chuyển/cất telemetry của Vehicle cho Controller tương lai.
        return {WaitingAction::Drop, 0};
    }
    if (const auto* status = std::get_if<protocol::VehicleStatus>(&message)) {
        if (status->control_mode > 1 || status->reason > 6)
            return reject(MALFORMED_MESSAGE);
        // Không cache/replay VehicleStatus khi Controller chưa active.
        return {WaitingAction::Drop, 0};
    }
    return reject(NOT_ALLOWED);
}

} // namespace vctl::server
