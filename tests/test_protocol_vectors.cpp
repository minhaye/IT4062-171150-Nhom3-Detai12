#include "vctl/protocol.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <variant>
#include <vector>

using namespace vctl::protocol;

// Decode toàn bộ frame đã encode; header phải được kiểm tra trước bởi parser.
Message roundtrip(const Message& original) {
    const auto encoded = encode_frame(original);
    const auto* bytes = std::get_if<std::vector<std::uint8_t>>(&encoded);
    assert(bytes && bytes->size() >= HEADER_SIZE);
    assert(std::equal(MAGIC_BYTES.begin(), MAGIC_BYTES.end(), bytes->begin()));
    assert((*bytes)[4] == WIRE_VERSION);
    const std::size_t length = (static_cast<std::size_t>((*bytes)[6]) << 8) | (*bytes)[7];
    assert(length == bytes->size() - HEADER_SIZE);
    std::vector<std::uint8_t> payload(bytes->begin() + HEADER_SIZE, bytes->end());
    const auto decoded = decode_payload((*bytes)[5], payload);
    const auto* message = std::get_if<Message>(&decoded);
    assert(message);
    return *message;
}

int main() {
    // Reference bytes lấy trực tiếp từ VCTL v0.4 Section 27, không tính lại bằng codec.
    const std::vector<std::uint8_t> reference{
        0x56, 0x43, 0x54, 0x4c, 0x03, 0x05, 0x00, 0x08,
        0x00, 0x00, 0x00, 0x2a, 0x00, 0x14, 0xff, 0xf1
    };
    const auto encoded = encode_frame(Message{ControlState{42, 20, -15}});
    assert(std::get<std::vector<std::uint8_t>>(encoded) == reference);

    const auto control = std::get<ControlState>(roundtrip(ControlState{42, 20, -15}));
    assert(control.control_seq == 42 && control.throttle == 20 && control.steering == -15);

    const auto extremes = std::get<ControlState>(roundtrip(ControlState{0x12345678, -32768, 32767}));
    assert(extremes.control_seq == 0x12345678 && extremes.throttle == -32768 && extremes.steering == 32767);

    const auto received = std::get<ControlReceived>(roundtrip(ControlReceived{0xabcdef01}));
    assert(received.control_seq == 0xabcdef01);
    const auto stop = std::get<Stop>(roundtrip(Stop{102, 3}));
    assert(stop.command_seq == 102 && stop.reason == 3);
    const auto unstop = std::get<Unstop>(roundtrip(Unstop{103}));
    assert(unstop.command_seq == 103);
    const auto unstop_result = std::get<UnstopResult>(roundtrip(UnstopResult{103, 0}));
    assert(unstop_result.command_seq == 103 && unstop_result.result_code == 0);
    const auto auth_result = std::get<AuthResult>(roundtrip(AuthResult{7}));
    assert(auth_result.result_code == 7); // Codec không tự validate enum.
    const auto peer = std::get<PeerStatus>(roundtrip(PeerStatus{1, 2}));
    assert(peer.peer_state == 1 && peer.reason == 2);
    const auto status = std::get<VehicleStatus>(roundtrip(VehicleStatus{1, 4}));
    assert(status.control_mode == 1 && status.reason == 4);
    const auto error = std::get<ErrorMessage>(roundtrip(ErrorMessage{8, 5}));
    assert(error.error_code == 8 && error.related_message_type == 5);
    const auto telemetry = std::get<Telemetry>(roundtrip(Telemetry{1, 2, -100, 100}));
    assert(telemetry.telemetry_seq == 1 && telemetry.last_applied_control_seq == 2);
    assert(telemetry.applied_throttle == -100 && telemetry.applied_steering == 100);

    AuthChallenge challenge{};
    for (std::size_t i = 0; i < challenge.nonce.size(); ++i)
        challenge.nonce[i] = static_cast<std::uint8_t>(i);
    assert(std::get<AuthChallenge>(roundtrip(challenge)).nonce == challenge.nonce);
    AuthResponse response{};
    for (std::size_t i = 0; i < response.client_id_field.size(); ++i) {
        response.client_id_field[i] = static_cast<std::uint8_t>(i + 10);
        response.authenticator[i] = static_cast<std::uint8_t>(255 - i);
    }
    const auto decoded_auth = std::get<AuthResponse>(roundtrip(response));
    assert(decoded_auth.client_id_field == response.client_id_field);
    assert(decoded_auth.authenticator == response.authenticator);

    // Known type / wrong size khác với unknown bounded type.
    assert(std::get<CodecError>(decode_payload(0x05, {0, 1})) == CodecError::WrongPayloadSize);
    assert(std::get<CodecError>(decode_payload(0x05, {})) == CodecError::WrongPayloadSize);
    assert(std::get<CodecError>(decode_payload(0xFF, {0})) == CodecError::UnknownMessageType);
    assert(std::get<CodecError>(decode_payload(0x00, {})) == CodecError::UnknownMessageType);
    std::cout << "PASS M1 codec: all 12 DTO roundtrips, signed extrema, golden bytes, invalid type/size\n";
}
