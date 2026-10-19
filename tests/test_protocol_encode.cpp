
#include "vctl/protocol.hpp"

#include <cassert>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <vector>

using vctl::protocol::Message;
using vctl::protocol::encode_frame;

// So sánh toàn bộ frame được sinh với bytes chuẩn.
//
// expected là danh sách bytes lấy từ protocol spec,
// không phải bytes tạo ra bằng cùng thuật toán serializer.
//
// std::get_if trả về nullptr nếu EncodeResult đang chứa
// CodecError thay vì vector<uint8_t>.
void expect_frame(
    const Message& message,
    std::initializer_list<std::uint8_t> expected
) {
    const auto result = encode_frame(message);

    const auto* bytes =
        std::get_if<std::vector<std::uint8_t>>(&result);

    // Phải encode thành công.
    assert(bytes != nullptr);

    // Kiểm tra toàn bộ header và payload.
    assert(*bytes == std::vector<std::uint8_t>(expected));
}

int main() {
    using namespace vctl::protocol;

    // ===== REFERENCE VECTORS — SECTION 27 =====

    // CONTROL_STATE: seq=42, throttle=20, steering=-15.
    // Kiểm tra cả u32 big-endian và i16 âm.
    expect_frame(ControlState{42, 20, -15}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x05, 0x00, 0x08,
        0x00, 0x00, 0x00, 0x2A, 0x00, 0x14, 0xFF, 0xF1
    });

    // CONTROL_RECEIVED: seq=42.
    expect_frame(ControlReceived{42}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x06, 0x00, 0x04,
        0x00, 0x00, 0x00, 0x2A
    });

    // AUTH_RESULT: OK = 0.
    expect_frame(AuthResult{0}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x03, 0x00, 0x01,
        0x00
    });

    // STOP: seq=102, OPERATOR_IDLE=3.
    expect_frame(Stop{102, 3}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x07, 0x00, 0x05,
        0x00, 0x00, 0x00, 0x66, 0x03
    });

    // UNSTOP: seq=103.
    expect_frame(Unstop{103}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x0B, 0x00, 0x04,
        0x00, 0x00, 0x00, 0x67
    });

    // UNSTOP_RESULT: seq=103, OK=0.
    expect_frame(UnstopResult{103, 0}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x0C, 0x00, 0x05,
        0x00, 0x00, 0x00, 0x67, 0x00
    });

    // STOP do Server phát khi shutdown.
    expect_frame(Stop{0, 2}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x07, 0x00, 0x05,
        0x00, 0x00, 0x00, 0x00, 0x02
    });

    // ===== KIỂM TRA SÁU DTO CÒN LẠI =====

    // AUTH_CHALLENGE: kiểm tra 32 raw nonce bytes.
    AuthChallenge challenge{};
    challenge.nonce[0] = 0xA1;
    challenge.nonce[31] = 0xB2;

    {
        const auto result = encode_frame(Message{challenge});
        const auto* bytes =
            std::get_if<std::vector<std::uint8_t>>(&result);

        assert(bytes != nullptr && bytes->size() == 40);
        assert((*bytes)[5] == 0x01 && (*bytes)[7] == 32);
        assert((*bytes)[8] == 0xA1);
        assert((*bytes)[39] == 0xB2);
    }

    // AUTH_RESPONSE: 32 bytes client ID, sau đó 32 bytes HMAC.
    AuthResponse response{};
    response.client_id_field[0] = 'c';
    response.client_id_field[1] = '1';
    response.authenticator[0] = 0xA3;
    response.authenticator[31] = 0xB4;

    {
        const auto result = encode_frame(Message{response});
        const auto* bytes =
            std::get_if<std::vector<std::uint8_t>>(&result);

        assert(bytes != nullptr && bytes->size() == 72);
        assert((*bytes)[5] == 0x02 && (*bytes)[7] == 64);

        // Payload bắt đầu tại offset 8.
        // Authenticator bắt đầu tại offset 8 + 32 = 40.
        assert((*bytes)[8] == 'c' && (*bytes)[9] == '1');
        assert((*bytes)[40] == 0xA3);
        assert((*bytes)[71] == 0xB4);
    }

    // PEER_STATUS.
    expect_frame(PeerStatus{1, 0}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x04, 0x00, 0x02,
        0x01, 0x00
    });

    // TELEMETRY: kiểm tra thứ tự hai u32 và hai i16.
    expect_frame(
        Telemetry{0x01020304, 0x05060708, -100, 100},
        {
            0x56, 0x43, 0x54, 0x4C, 0x03, 0x08, 0x00, 0x0C,
            0x01, 0x02, 0x03, 0x04,
            0x05, 0x06, 0x07, 0x08,
            0xFF, 0x9C, 0x00, 0x64
        }
    );

    // VEHICLE_STATUS.
    expect_frame(VehicleStatus{0, 0}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x09, 0x00, 0x02,
        0x00, 0x00
    });

    // ERROR message.
    expect_frame(ErrorMessage{1, 0x05}, {
        0x56, 0x43, 0x54, 0x4C, 0x03, 0x0A, 0x00, 0x02,
        0x01, 0x05
    });

    std::cout
        << "PASS M1.2: 7 reference vectors + "
        << "remaining DTO payload tests\n";
}
