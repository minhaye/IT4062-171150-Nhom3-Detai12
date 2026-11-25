#include "server/runtime/server_state.hpp"

#include <array>
#include <variant>

namespace vctl::server_runtime {

// Giải mã rồi xử lý xác thực hoặc phân luồng theo vai trò lấy từ cấu hình.
// Giữ AUTH_RESULT trước trạng thái peer và chỉ kích hoạt khi barrier cũ đã hết.
void Server::handle_frame(Peer& peer, const protocol::RawFrame& raw) {
    if (peer.closed || peer.phase == Phase::Closing) return;
    const auto decoded = protocol::decode_payload(raw.message_type, raw.payload);
    if (const auto* codec_error = std::get_if<protocol::CodecError>(&decoded)) {
        const std::uint8_t code = peer.phase == Phase::Authenticated &&
                          *codec_error == protocol::CodecError::UnknownMessageType ? 6 : 7;
        if (peer.phase == Phase::Authenticated) error(peer, code, raw.message_type);
        else failure(peer, protocol::ErrorMessage{code, raw.message_type});
        return;
    }
    const auto& message = std::get<protocol::Message>(decoded);
    if (peer.phase == Phase::AwaitResponse) {
        if (expire_auth(peer, Clock::now())) return;
        const auto* response = std::get_if<protocol::AuthResponse>(&message);
        if (!response) { failure(peer, protocol::ErrorMessage{1, raw.message_type}); return; }
        const auto id = auth::decode_client_id(response->client_id_field);
        if (!id) { failure(peer, protocol::ErrorMessage{7, raw.message_type}); return; }
        const auto identity = credentials.find(*id);
        if (identity == credentials.end()) {
            failure(peer, protocol::AuthResult{1}); return;
        }
        if (!auth::verify_authenticator(identity->second.secret, peer.nonce,
                                        response->client_id_field, response->authenticator)) {
            failure(peer, protocol::AuthResult{2}); return;
        }
        for (const auto& old : peers) {
            if (&old != &peer && !old.closed && old.phase == Phase::Authenticated &&
                old.owner_id == *id) {
                failure(peer, protocol::AuthResult{3}); return;
            }
        }
        // Credential verification must not carry acceptance across the deadline.
        if (expire_auth(peer, Clock::now())) return;
        if (!registry.attach(*id, peer.generation)) {
            failure(peer, protocol::AuthResult{3}); return;
        }
        peer.owner_id = *id;
        peer.pair_id = identity->second.pair_id;
        peer.phase = Phase::Authenticated;
        if (identity->second.role == server::EndpointRole::Controller)
            flow(peer).controller_watermark = 0;
        else flow(peer).telemetry_watermark = 0;
        if (!required(peer, protocol::AuthResult{0}) ||
            !required(peer, protocol::PeerStatus{0, 0})) return;
        activate(peer);
        return;
    }
    if (peer.phase == Phase::Authenticated) {
        const auto identity = credentials.find(peer.owner_id);
        if (identity == credentials.end()) { peer.closed = true; return; }
        if (identity->second.role == server::EndpointRole::Controller)
            handle_controller(peer, message);
        else handle_vehicle(peer, message);
    }
}

// Nhận tối đa bốn lượt không chặn và xử lý các khung đầy đủ của riêng peer.
// Đánh dấu đóng khi EOF, lỗi socket hoặc framing hỏng.
void Server::receive(Peer& peer) {
    std::array<std::uint8_t, 1024> buffer{};
    for (int i = 0; i < 4 && !peer.closed; ++i) {
        const auto io = net::recv_some(peer.socket.get(), buffer.data(), buffer.size());
        if (io.status == net::IoStatus::WouldBlock) return;
        if (io.status == net::IoStatus::Interrupted) continue;
        if (io.status == net::IoStatus::Closed) {
            peer.disconnect_reason = peer.parser.finish_on_eof() == protocol::ParseStatus::Ok
                                        ? 2 : 3;
            peer.closed = true;
            return;
        }
        if (io.status != net::IoStatus::Progress) { peer.closed = true; return; }
        const auto parsed = peer.parser.feed(buffer.data(), io.bytes,
            [&](protocol::RawFrame&& raw) { handle_frame(peer, raw); });
        if (parsed.status != protocol::ParseStatus::Ok) {
            peer.closed = true; return;
        }
    }
}

} // namespace vctl::server_runtime
