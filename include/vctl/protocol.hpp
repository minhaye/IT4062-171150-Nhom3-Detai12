#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

// Public C++ API contract for VCTL v0.4 (wire_version 3).
// Declarations only: src/common/protocol.cpp is implemented in M1.
// Never memcpy these structs onto the wire. See docs/PROTOCOL_SPEC_v0.4.md.
namespace vctl::protocol {

constexpr std::array<std::uint8_t, 4> MAGIC_BYTES{{0x56, 0x43, 0x54, 0x4C}};
constexpr std::uint8_t WIRE_VERSION = 3;
constexpr std::size_t HEADER_SIZE = 8;
constexpr std::size_t MAX_PAYLOAD_SIZE = 256;
constexpr std::size_t MAX_FRAME_SIZE = HEADER_SIZE + MAX_PAYLOAD_SIZE;
constexpr std::size_t CLIENT_ID_SIZE = 32;
constexpr std::size_t AUTH_NONCE_SIZE = 32;
constexpr std::size_t AUTHENTICATOR_SIZE = 32;

enum class MessageType : std::uint8_t {
    AuthChallenge  = 0x01,
    AuthResponse   = 0x02,
    AuthResult     = 0x03,
    PeerStatus     = 0x04,
    ControlState   = 0x05,
    ControlReceived= 0x06,
    Stop           = 0x07,
    Telemetry      = 0x08,
    VehicleStatus  = 0x09,
    Error          = 0x0A,
    Unstop         = 0x0B,
    UnstopResult   = 0x0C
};

// Keep u8 application fields as raw integers until the owning application layer
// has performed auth, direction and enum/value validation in spec order.
struct AuthChallenge {
    std::array<std::uint8_t, AUTH_NONCE_SIZE> nonce{};
};
struct AuthResponse {
    std::array<std::uint8_t, CLIENT_ID_SIZE> client_id_field{};
    std::array<std::uint8_t, AUTHENTICATOR_SIZE> authenticator{};
};
struct AuthResult {
    std::uint8_t result_code = 0;
};
struct PeerStatus {
    std::uint8_t peer_state = 0;
    std::uint8_t reason = 0;
};
struct ControlState {
    std::uint32_t control_seq = 0;
    std::int16_t throttle = 0;
    std::int16_t steering = 0;
};
struct ControlReceived {
    std::uint32_t control_seq = 0;
};
struct Stop {
    std::uint32_t command_seq = 0;
    std::uint8_t reason = 0;
};
struct Telemetry {
    std::uint32_t telemetry_seq = 0;
    std::uint32_t last_applied_control_seq = 0;
    std::int16_t applied_throttle = 0;
    std::int16_t applied_steering = 0;
};
struct VehicleStatus {
    std::uint8_t control_mode = 0;
    std::uint8_t reason = 0;
};
struct ErrorMessage {
    std::uint8_t error_code = 0;
    std::uint8_t related_message_type = 0;
};
struct Unstop {
    std::uint32_t command_seq = 0;
};
struct UnstopResult {
    std::uint32_t command_seq = 0;
    std::uint8_t result_code = 0;
};

using Message = std::variant<
    AuthChallenge, AuthResponse, AuthResult, PeerStatus,
    ControlState, ControlReceived, Stop, Telemetry,
    VehicleStatus, ErrorMessage, Unstop, UnstopResult>;

enum class CodecError {
    UnknownMessageType,
    WrongPayloadSize,
    PayloadTooLarge,
    InvalidArgument
};

using EncodeResult = std::variant<std::vector<std::uint8_t>, CodecError>;
using DecodeResult = std::variant<Message, CodecError>;

// Full 8-byte header + payload; numbers serialized explicitly big-endian.
// Does not perform authentication, authorization or SAFE/sequence transitions.
EncodeResult encode_frame(const Message& message);

// Decode a complete payload of a known message after header framing succeeded.
// Unknown message type and incorrect exact payload length return CodecError.
// Semantic validation (enum/range/sequence/auth) remains with the caller.
DecodeResult decode_payload(std::uint8_t message_type,
                            const std::vector<std::uint8_t>& payload);

// API metadata helpers. For an unknown type expected_payload_size returns nullopt.
MessageType message_type(const Message& message) noexcept;
std::optional<std::size_t> expected_payload_size(std::uint8_t message_type) noexcept;

} // namespace vctl::protocol
