
#include "vctl/protocol.hpp"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>

int main() {
    using namespace vctl::protocol;

    // Mỗi test case lưu:
    // 1. Một Message chứa DTO cần kiểm tra.
    // 2. ID thực tế phải xuất hiện trên VCTL wire.
    // 3. Kích thước payload theo đặc tả v0.4.
    //
    // Các expected value được ghi trực tiếp từ spec,
    // không tính lại bằng chính hàm đang được test.
    struct TestCase {
        Message message;
        std::uint8_t type_id;
        std::size_t payload_bytes;
    };

    const std::array<TestCase, 12> cases{{
        {Message{AuthChallenge{}},   0x01, 32},
        {Message{AuthResponse{}},    0x02, 64},
        {Message{AuthResult{}},      0x03,  1},
        {Message{PeerStatus{}},      0x04,  2},
        {Message{ControlState{}},    0x05,  8},
        {Message{ControlReceived{}}, 0x06,  4},
        {Message{Stop{}},            0x07,  5},
        {Message{Telemetry{}},       0x08, 12},
        {Message{VehicleStatus{}},   0x09,  2},
        {Message{ErrorMessage{}},    0x0A,  2},
        {Message{Unstop{}},          0x0B,  4},
        {Message{UnstopResult{}},    0x0C,  5}
    }};

    // Positive tests: kiểm tra toàn bộ 12 message.
    for (const auto& test : cases) {

        // Kiểm tra Message DTO -> message type ID.
        const auto actual_id =
            static_cast<std::uint8_t>(
                message_type(test.message));

        assert(actual_id == test.type_id);

        // Kiểm tra message type ID -> payload size.
        const auto size =
            expected_payload_size(test.type_id);

        // ID đã biết phải có kích thước.
        assert(size.has_value());

        // Kích thước phải đúng bằng đặc tả.
        assert(*size == test.payload_bytes);

        // Kích thước không vượt quá giới hạn wire.
        assert(*size <= MAX_PAYLOAD_SIZE);
    }

    // Negative tests: các ID ngoài 12 message hợp lệ.
    // Không được nhận nhầm thành message đã biết.
    assert(!expected_payload_size(0x00).has_value());
    assert(!expected_payload_size(0x0D).has_value());
    assert(!expected_payload_size(0xFF).has_value());

    std::cout
        << "PASS M1.1: 12 DTO/type/size mappings; "
        << "3 unknown IDs rejected\n";

    return 0;
}
