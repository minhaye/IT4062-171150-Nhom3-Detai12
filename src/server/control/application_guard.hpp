#pragma once

#include "server/auth/credentials.hpp"
#include "vctl/protocol.hpp"

#include <cstdint>

namespace vctl::server {

// Chỉ dùng khi cặp vẫn WAITING (chưa application-active).
// Không dùng kết quả này để mở khóa routing hay cấp quyền actuator.
enum class WaitingAction { Reject, Drop, RejectAndClose };

struct WaitingDecision {
    WaitingAction action;
    std::uint8_t error_code = 0; // Mã ERROR theo VCTL v0.4; 0 khi Drop.
};

// Policy thuần, dễ unit-test: role lấy từ credentials Server đã xác thực,
// tuyệt đối không lấy từ bất kỳ byte nào do client tự khai.
WaitingDecision check_waiting_message(EndpointRole role,
                                      const protocol::Message& message) noexcept;

} // namespace vctl::server
