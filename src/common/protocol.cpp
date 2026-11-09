#include "vctl/protocol.hpp"

#include <algorithm>
#include <cstdint>

namespace vctl::protocol {
    namespace {

        // Visitor ánh xạ DTO sang ID đã khóa của VCTL v0.4.
        struct MessageTypeVisitor {
            // Trả ID của thông điệp thử thách xác thực.
            MessageType operator()(const AuthChallenge&) const noexcept { return MessageType::AuthChallenge; }
            // Trả ID của thông điệp phản hồi xác thực.
            MessageType operator()(const AuthResponse&) const noexcept { return MessageType::AuthResponse; }
            // Trả ID của kết quả xác thực.
            MessageType operator()(const AuthResult&) const noexcept { return MessageType::AuthResult; }
            // Trả ID của trạng thái peer.
            MessageType operator()(const PeerStatus&) const noexcept { return MessageType::PeerStatus; }
            // Trả ID của trạng thái điều khiển.
            MessageType operator()(const ControlState&) const noexcept { return MessageType::ControlState; }
            // Trả ID của xác nhận đã nhận điều khiển.
            MessageType operator()(const ControlReceived&) const noexcept { return MessageType::ControlReceived; }
            // Trả ID của lệnh dừng an toàn.
            MessageType operator()(const Stop&) const noexcept { return MessageType::Stop; }
            // Trả ID của dữ liệu đo từ Vehicle.
            MessageType operator()(const Telemetry&) const noexcept { return MessageType::Telemetry; }
            // Trả ID của trạng thái an toàn Vehicle.
            MessageType operator()(const VehicleStatus&) const noexcept { return MessageType::VehicleStatus; }
            // Trả ID của thông báo lỗi.
            MessageType operator()(const ErrorMessage&) const noexcept { return MessageType::Error; }
            // Trả ID của yêu cầu mở khóa an toàn.
            MessageType operator()(const Unstop&) const noexcept { return MessageType::Unstop; }
            // Trả ID của kết quả mở khóa an toàn.
            MessageType operator()(const UnstopResult&) const noexcept { return MessageType::UnstopResult; }
        };

        // Nối số nguyên không dấu 16 bit vào bộ đệm theo thứ tự big-endian.
        void append_u16_be(std::vector<std::uint8_t>& out, std::uint16_t value) {
            out.push_back(static_cast<std::uint8_t>(value >> 8));
            out.push_back(static_cast<std::uint8_t>(value));
        }

        // Nối số nguyên không dấu 32 bit vào bộ đệm theo thứ tự big-endian.
        void append_u32_be(std::vector<std::uint8_t>& out, std::uint32_t value) {
            out.push_back(static_cast<std::uint8_t>(value >> 24));
            out.push_back(static_cast<std::uint8_t>(value >> 16));
            out.push_back(static_cast<std::uint8_t>(value >> 8));
            out.push_back(static_cast<std::uint8_t>(value));
        }

        // Chuyển i16 sang u16 theo modulo 2^16, rồi ghi bit pattern big-endian.
        void append_i16_be(std::vector<std::uint8_t>& out, std::int16_t value) {
            append_u16_be(out, static_cast<std::uint16_t>(value));
        }

        // Nối nguyên vẹn mảng byte vào cuối bộ đệm đầu ra.
        template <std::size_t N> void append_array(std::vector<std::uint8_t>& out, const std::array<std::uint8_t, N>& bytes) {
            out.insert(out.end(), bytes.begin(), bytes.end());
        }

        // Chỉ ghi PAYLOAD; encode_frame() tự ghi header 8 byte.
        struct PayloadWriter {
            std::vector<std::uint8_t>& out;
            // Ghi nonce vào payload thử thách xác thực.
            void operator()(const AuthChallenge& x) const { append_array(out, x.nonce); }
            // Ghi trường ID và HMAC vào payload phản hồi xác thực.
            void operator()(const AuthResponse& x) const {
                append_array(out, x.client_id_field);
                append_array(out, x.authenticator);
            }
            // Ghi mã kết quả xác thực.
            void operator()(const AuthResult& x) const { out.push_back(x.result_code); }
            // Ghi trạng thái peer và lý do thay đổi.
            void operator()(const PeerStatus& x) const {
                out.push_back(x.peer_state);
                out.push_back(x.reason);
            }
            // Ghi số thứ tự, ga và góc lái theo định dạng wire.
            void operator()(const ControlState& x) const {
                append_u32_be(out, x.control_seq);
                append_i16_be(out, x.throttle);
                append_i16_be(out, x.steering);
            }
            // Ghi số thứ tự điều khiển đã nhận hợp lệ.
            void operator()(const ControlReceived& x) const { append_u32_be(out, x.control_seq); }
            // Ghi số thứ tự và lý do dừng an toàn.
            void operator()(const Stop& x) const {
                append_u32_be(out, x.command_seq);
                out.push_back(x.reason);
            }
            // Ghi số thứ tự telemetry, lệnh đã áp dụng và các giá trị thực tế.
            void operator()(const Telemetry& x) const {
                append_u32_be(out, x.telemetry_seq);
                append_u32_be(out, x.last_applied_control_seq);
                append_i16_be(out, x.applied_throttle);
                append_i16_be(out, x.applied_steering);
            }
            // Ghi chế độ điều khiển Vehicle và lý do trạng thái.
            void operator()(const VehicleStatus& x) const {
                out.push_back(x.control_mode);
                out.push_back(x.reason);
            }
            // Ghi mã lỗi và loại thông điệp liên quan.
            void operator()(const ErrorMessage& x) const {
                out.push_back(x.error_code);
                out.push_back(x.related_message_type);
            }
            // Ghi số thứ tự của yêu cầu mở khóa an toàn.
            void operator()(const Unstop& x) const { append_u32_be(out, x.command_seq); }
            // Ghi số thứ tự yêu cầu và mã kết quả mở khóa.
            void operator()(const UnstopResult& x) const {
                append_u32_be(out, x.command_seq);
                out.push_back(x.result_code);
            }
        };

        // Đọc số nguyên 16 bit big-endian tại vị trí đã được bảo đảm đủ byte.
        std::uint16_t read_u16_be(const std::vector<std::uint8_t>& p, std::size_t at) {
            return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[at]) << 8) | static_cast<std::uint16_t>(p[at + 1]));
        }

        // Đọc số nguyên 32 bit big-endian tại vị trí đã được bảo đảm đủ byte.
        std::uint32_t read_u32_be(const std::vector<std::uint8_t>& p, std::size_t at) {
            return (static_cast<std::uint32_t>(p[at]) << 24) | (static_cast<std::uint32_t>(p[at + 1]) << 16) | (static_cast<std::uint32_t>(p[at + 2]) << 8) | static_cast<std::uint32_t>(p[at + 3]);
        }

        // Tránh ép trực tiếp u16 > INT16_MAX sang int16_t (implementation-defined).
        std::int16_t read_i16_be(const std::vector<std::uint8_t>& p, std::size_t at) {
            const auto bits = read_u16_be(p, at);
            const auto signed_value = (bits & 0x8000u) ? static_cast<std::int32_t>(bits) - 65536 : static_cast<std::int32_t>(bits);
            return static_cast<std::int16_t>(signed_value);
        }

    } // namespace

    // Tra ID wire tương ứng với DTO đang nằm trong biến thể Message.
    MessageType message_type(const Message& message) noexcept {
        return std::visit(MessageTypeVisitor{}, message);
    }

    // Trả kích thước payload chính xác, hoặc nullopt nếu ID không được hỗ trợ.
    std::optional<std::size_t> expected_payload_size(std::uint8_t raw_type) noexcept {
        switch (static_cast<MessageType>(raw_type)) {
            case MessageType::AuthChallenge: return 32;
            case MessageType::AuthResponse: return 64;
            case MessageType::AuthResult: return 1;
            case MessageType::PeerStatus: return 2;
            case MessageType::ControlState: return 8;
            case MessageType::ControlReceived: return 4;
            case MessageType::Stop: return 5;
            case MessageType::Telemetry: return 12;
            case MessageType::VehicleStatus: return 2;
            case MessageType::Error: return 2;
            case MessageType::Unstop: return 4;
            case MessageType::UnstopResult: return 5;
            default: return std::nullopt;
        }
    }

    // Mã hóa DTO thành khung VCTL đầy đủ gồm header và payload big-endian.
    // Trả dãy byte hoặc lỗi codec; không kiểm tra quyền hay trạng thái phiên.
    EncodeResult encode_frame(const Message& message) {
        const auto type = static_cast<std::uint8_t>(message_type(message));
        const auto size = expected_payload_size(type);
        if (!size) return CodecError::UnknownMessageType;
        if (*size > MAX_PAYLOAD_SIZE) return CodecError::PayloadTooLarge;

        std::vector<std::uint8_t> out;
        out.reserve(HEADER_SIZE + *size);
        out.insert(out.end(), MAGIC_BYTES.begin(), MAGIC_BYTES.end());
        out.push_back(WIRE_VERSION);
        out.push_back(type);
        append_u16_be(out, static_cast<std::uint16_t>(*size));
        std::visit(PayloadWriter{out}, message);
        if (out.size() != HEADER_SIZE + *size) return CodecError::InvalidArgument;
        return out;
    }

    // Giải mã payload đủ byte thành DTO sau khi kiểm tra ID và độ dài chính xác.
    // Trả DTO hoặc lỗi codec; kiểm tra ngữ nghĩa thuộc về tầng ứng dụng.
    DecodeResult decode_payload(std::uint8_t raw_type, const std::vector<std::uint8_t>& payload) {
        const auto size = expected_payload_size(raw_type);
        if (!size) return CodecError::UnknownMessageType;
        if (payload.size() != *size) return CodecError::WrongPayloadSize;

        // Đến đây chiều dài chính xác đã được kiểm tra trước mọi lần truy cập p[i].
        // Enum, session sequence, role, giá trị điều khiển là trách nhiệm ứng dụng.
        switch (static_cast<MessageType>(raw_type)) {
            case MessageType::AuthChallenge: {
                AuthChallenge msg;
                std::copy_n(payload.begin(), AUTH_NONCE_SIZE, msg.nonce.begin());
                return Message{msg};
            }
            case MessageType::AuthResponse: {
                AuthResponse msg;
                std::copy_n(payload.begin(), CLIENT_ID_SIZE, msg.client_id_field.begin());
                std::copy_n(payload.begin() + CLIENT_ID_SIZE, AUTHENTICATOR_SIZE, msg.authenticator.begin());
                return Message{msg};
            }
            case MessageType::AuthResult: return Message{AuthResult{payload[0]}};
            case MessageType::PeerStatus: return Message{PeerStatus{payload[0], payload[1]}};
            case MessageType::ControlState: return Message{ControlState{read_u32_be(payload, 0), read_i16_be(payload, 4), read_i16_be(payload, 6)}};
            case MessageType::ControlReceived: return Message{ControlReceived{read_u32_be(payload, 0)}};
            case MessageType::Stop: return Message{Stop{read_u32_be(payload, 0), payload[4]}};
            case MessageType::Telemetry: return Message{Telemetry{read_u32_be(payload, 0), read_u32_be(payload, 4), read_i16_be(payload, 8), read_i16_be(payload, 10)}};
            case MessageType::VehicleStatus: return Message{VehicleStatus{payload[0], payload[1]}};
            case MessageType::Error: return Message{ErrorMessage{payload[0], payload[1]}};
            case MessageType::Unstop: return Message{Unstop{read_u32_be(payload, 0)}};
            case MessageType::UnstopResult: return Message{UnstopResult{read_u32_be(payload, 0), payload[4]}};
            default: return CodecError::UnknownMessageType;
        }
    }

} // namespace vctl::protocol
