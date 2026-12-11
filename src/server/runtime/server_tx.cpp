#include "server/runtime/server_state.hpp"

#include <utility>
#include <variant>

namespace vctl::server_runtime {

// Xếp sự kiện bắt buộc không gộp; đánh dấu đóng kết nối nếu hàng đợi đầy.
bool Server::required(Peer& peer, const protocol::Message& message) {
    if (peer.closed || peer.required.size() >= MAX_REQUIRED_EVENTS) {
        peer.closed = true;
        return false;
    }
    peer.required.push_back(message);
    update_tx_episode(peer, Clock::now());
    return true;
}

// Xếp ERROR cho loại thông điệp liên quan qua hàng đợi sự kiện bắt buộc.
void Server::error(Peer& peer, std::uint8_t code, std::uint8_t related) {
    (void)required(peer, protocol::ErrorMessage{code, related});
}

// Xếp phản hồi cuối và chuyển sang đóng sau khi gửi, nếu còn chỗ trong hàng đợi.
void Server::failure(Peer& peer, const protocol::Message& message) {
    if (required(peer, message)) peer.phase = Phase::Closing;
}

// Kiểm tra Vehicle của cặp ACTIVE có snapshot được gate cho phép gửi hay không.
bool Server::has_control_work(const Peer& peer) {
    if (peer.phase != Phase::Authenticated || peer.owner_id.empty()) return false;
    const auto c = credentials.find(peer.owner_id);
    if (c == credentials.end() || c->second.role != server::EndpointRole::Vehicle) return false;
    const auto& state = flows.at(peer.pair_id);
    if (!state.active || state.gate.stage() != server::ControlGate::Stage::Selected)
        return false;
    const auto& selected = state.gate.selected();
    // Không bắt đầu gửi CONTROL_STATE từ Controller đã đóng trong cùng lượt poll.
    const Peer* controller = counterpart(peer);
    return selected && controller &&
           controller->generation == selected->controller_generation;
}

// Cho biết còn khung, sự kiện hoặc snapshot cần gửi để đăng ký POLLOUT.
bool Server::has_tx_work(const Peer& peer) {
    return !peer.tx.empty() || !peer.required.empty() ||
           peer.latest_telemetry.has_value() || has_control_work(peer);
}

// Start on newly pending work, end on drain/retirement, otherwise retain the
// continuous no-positive-progress interval across zero-byte replacements.
void Server::update_tx_episode(Peer& peer, Clock::time_point now) {
    if (!has_tx_work(peer)) peer.tx_progress.reset();
    else if (!peer.tx_progress) peer.tx_progress = now;
}

// Control/telemetry chưa gửi byte nào được thay thế hoặc ưu tiên event bắt buộc.
void Server::sync_zero_byte_tx(Peer& peer) {
    if (peer.tx.empty() || peer.tx.started()) return;
    if (peer.tx_kind == TxKind::Control) {
        const auto& state = flow(peer);
        const auto& selected = state.gate.selected();
        const Peer* controller = counterpart(peer);
        if (!state.active || !selected || !controller ||
            controller->generation != selected->controller_generation ||
            selected->control.control_seq != peer.tx_control_seq ||
            selected->controller_generation != peer.tx_controller_generation ||
            !peer.required.empty()) {
            peer.tx.clear();
            peer.tx_kind = TxKind::None;
        }
    } else if (peer.tx_kind == TxKind::Telemetry &&
               (!peer.required.empty() || peer.latest_telemetry)) {
        if (peer.tx_telemetry && !peer.latest_telemetry)
            peer.latest_telemetry = peer.tx_telemetry;
        peer.tx_telemetry.reset();
        peer.tx.clear();
        peer.tx_kind = TxKind::None;
    }
}

// Giữ khung hiện tại hoặc chọn sự kiện trước control/telemetry khi TX rỗng.
// Mã hóa khung và ghi thông tin tương quan; đóng kết nối nếu không cài được khung.
bool Server::choose_next(Peer& peer) {
    if (!peer.tx.empty()) return true;
    peer.tx_kind = TxKind::None;
    protocol::Message message;
    if (!peer.required.empty()) {
        message = std::move(peer.required.front());
        peer.required.pop_front();
        peer.tx_kind = TxKind::Required;
        if (const auto* u = std::get_if<protocol::Unstop>(&message))
            peer.tx_unstop_seq = u->command_seq;
        else peer.tx_unstop_seq.reset();
    } else if (has_control_work(peer)) {
        const auto& selected = flow(peer).gate.selected();
        if (!selected) { peer.closed = true; return false; }
        message = selected->control;
        peer.tx_control_seq = selected->control.control_seq;
        peer.tx_controller_generation = selected->controller_generation;
        peer.tx_kind = TxKind::Control;
    } else if (peer.latest_telemetry) {
        peer.tx_telemetry = peer.latest_telemetry;
        peer.latest_telemetry.reset();
        message = *peer.tx_telemetry;
        peer.tx_kind = TxKind::Telemetry;
    } else {
        return false;
    }
    const auto encoded = protocol::encode_frame(message);
    const auto* bytes = std::get_if<std::vector<std::uint8_t>>(&encoded);
    if (!bytes || !peer.tx.set_unsent_frame(*bytes)) {
        peer.closed = true;
        return false;
    }
    return true;
}

// Gửi có giới hạn, không thay khung dở; giữ barrier từ byte control đầu tiên.
// Chỉ bắt đầu hạn receipt sau khi gửi trọn control và ghi nhận tiến độ UNSTOP.
void Server::flush(Peer& peer) {
    for (int budget = 0; budget < 4 && !peer.closed; ++budget) {
        sync_zero_byte_tx(peer);
        // Late writable dispatch cannot rescue an already-expired TX episode.
        if (expire_tx(peer, Clock::now())) return;
        if (!choose_next(peer)) {
            if (peer.phase == Phase::SendingChallenge) {
                peer.phase = Phase::AwaitResponse;
                peer.deadline = Clock::now() + AUTH_TIMEOUT;
            } else if (peer.phase == Phase::Closing) {
                peer.closed = true;
            }
            return;
        }
        const auto io = net::send_some(peer.socket.get(), peer.tx.current_data(), peer.tx.remaining());
        if (io.status == net::IoStatus::WouldBlock) return;
        if (io.status == net::IoStatus::Interrupted) continue;
        if (io.status != net::IoStatus::Progress || io.bytes == 0) {
            peer.closed = true;
            return;
        }
        if (peer.tx_unstop_seq) {
            auto& txn = flow(peer).unstop;
            if (!txn || txn->sequence != *peer.tx_unstop_seq) {
                peer.closed = true; return;
            }
            txn->started = true;
        }
        if (peer.tx_kind == TxKind::Control &&
            !flow(peer).gate.on_positive_tx(io.bytes)) {
            peer.closed = true;
            return;
        }
        if (!peer.tx.advance(io.bytes)) { peer.closed = true; return; }
        peer.tx_progress = Clock::now();
        if (peer.tx.empty()) {
            if (peer.tx_kind == TxKind::Control &&
                !flow(peer).gate.on_full_tx(Clock::now())) {
                peer.closed = true;
                return;
            }
            if (peer.tx_unstop_seq) {
                auto& txn = flow(peer).unstop;
                if (!txn || txn->sequence != *peer.tx_unstop_seq) {
                    peer.closed = true; return;
                }
                txn->sent = true;
                peer.tx_unstop_seq.reset();
            }
            peer.tx_kind = TxKind::None;
            peer.tx_telemetry.reset();
        }
        update_tx_episode(peer, Clock::now());
    }
    if (!peer.closed && peer.tx.empty() && !has_tx_work(peer)) {
        if (peer.phase == Phase::SendingChallenge) {
            peer.phase = Phase::AwaitResponse;
            peer.deadline = Clock::now() + AUTH_TIMEOUT;
        } else if (peer.phase == Phase::Closing) peer.closed = true;
    }
}

} // namespace vctl::server_runtime
