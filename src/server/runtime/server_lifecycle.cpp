#include "server/runtime/server_state.hpp"

#include <algorithm>
#include <iostream>
#include <utility>

namespace vctl::server_runtime {

// ONLINE chỉ khi hai session đã xác thực và gate không còn barrier cũ.
void Server::activate(Peer& peer) {
    PairFlow& state = flow(peer);
    if (state.active || state.gate.has_retiring_barrier() ||
        !registry.both_authenticated(peer.pair_id)) return;
    Peer* other = counterpart(peer);
    if (!other || other->closed || other->phase != Phase::Authenticated) return;
    // Không cho một phía nhận ONLINE nếu phía kia đã đầy event queue.
    if (peer.required.size() >= MAX_REQUIRED_EVENTS ||
        other->required.size() >= MAX_REQUIRED_EVENTS) {
        if (peer.required.size() >= MAX_REQUIRED_EVENTS) peer.closed = true;
        if (other->required.size() >= MAX_REQUIRED_EVENTS) other->closed = true;
        return;
    }
    (void)required(peer, protocol::PeerStatus{1, 1});
    (void)required(*other, protocol::PeerStatus{1, 1});
    state.active = true;
    std::cout << "PAIR_ACTIVE " << peer.pair_id << '\n';
}

// Giải phóng đúng generation của phiên đóng, dọn giao dịch và thông báo OFFLINE.
// Giữ barrier Controller cũ đến receipt; xử lý cả các lần đóng lan do hàng đợi đầy.
void Server::cleanup() {
    bool released;
    do {
        released = false;
        for (auto& peer : peers) {
            if (!peer.closed || peer.owner_id.empty()) continue;
            const auto id = std::move(peer.owner_id);
            peer.owner_id.clear();
            released = true;
            auto& state = flow(peer);
            state.active = false;
            const auto role = credentials.at(id).role;
            if (role == server::EndpointRole::Controller) {
                state.gate.retire_controller(peer.generation);
                state.controller_watermark = 0;
                // Còn UNSTOP chưa trả lời của phiên Controller cũ: fail closed
                // Vehicle thay vì chấp nhận kết quả muộn sang phiên mới.
                if (state.unstop && state.unstop->controller == peer.generation) {
                    const auto remote = registry.counterpart(id);
                    if (remote) {
                        if (auto* vehicle = find(*remote)) vehicle->closed = true;
                    }
                    state.unstop.reset();
                }
            } else {
                state.gate.reset_for_vehicle_disconnect();
                state.telemetry_watermark = 0;
                state.unstop.reset();
            }
            const auto remote_generation = registry.counterpart(id);
            if (!registry.detach(id, peer.generation)) continue;
            if (remote_generation) {
                if (Peer* other = find(*remote_generation)) {
                    (void)required(*other, protocol::PeerStatus{0, peer.disconnect_reason});
                    other->latest_telemetry.reset();
                    // Drop the retired peer's selected unsent telemetry too.
                    // A partial frame must finish before OFFLINE, never be requeued.
                    if (other->tx_kind == TxKind::Telemetry && !other->tx.started()) {
                        other->tx_telemetry.reset();
                        other->tx.clear();
                        other->tx_kind = TxKind::None;
                    }
                }
            }
        }
    } while (released);
    peers.erase(std::remove_if(peers.begin(), peers.end(),
                [](const Peer& p) { return p.closed; }), peers.end());
}

// Share the same expiry decisions between outer sweeps and dispatch boundaries.
bool Server::expire_tx(Peer& peer, Clock::time_point now) {
    update_tx_episode(peer, now);
    if (peer.tx_progress && now - *peer.tx_progress >= TX_STALL_TIMEOUT)
        peer.closed = true;
    return peer.closed;
}

bool Server::expire_auth(Peer& peer, Clock::time_point now) {
    if (peer.phase != Phase::AwaitResponse || now < peer.deadline) return false;
    failure(peer, protocol::AuthResult{4});
    return true;
}

// Kiểm tra hạn xác thực, TX không tiến triển, receipt và UNSTOP đã bị hủy.
// Đóng đúng kết nối lỗi theo thời gian đơn điệu, kể cả khi RX liên tục sẵn sàng.
void Server::deadlines(Clock::time_point now) {
    for (auto& peer : peers) {
        if (peer.closed) continue;
        if (expire_tx(peer, now)) continue;
        (void)expire_auth(peer, now);
    }
    // UNSTOP đã bị STOP hủy nhưng không có phản hồi: đóng Vehicle sau deadline.
    // Không để canceled correlation chiếm chỗ vô hạn hoặc cho arm bằng kết quả muộn.
    for (auto& item : flows) {
        auto& txn = item.second.unstop;
        if (!txn || !txn->canceled || now < txn->cancellation_deadline) continue;
        if (Peer* vehicle = find(txn->vehicle)) vehicle->closed = true;
        txn.reset();
    }
    // Check monotonic receipt deadline ngay cả khi RX đang liên tục readable.
    for (const auto& entry : flows) {
        if (!entry.second.gate.receipt_expired(now)) continue;
        for (auto& peer : peers) {
            if (!peer.closed && peer.phase == Phase::Authenticated &&
                peer.pair_id == entry.first &&
                credentials.at(peer.owner_id).role == server::EndpointRole::Vehicle) {
                peer.disconnect_reason = 3;
                peer.closed = true;
            }
        }
    }
}

// Tính thời gian chờ poll theo mốc hết hạn gần nhất, chặn trên 50 ms.
// Dùng chung đúng 4 hạn với deadlines(); làm tròn lên phần dương dưới 1 ms.
int Server::poll_timeout_ms(Clock::time_point now) const {
    auto wait = std::chrono::duration_cast<Clock::duration>(POLL_MAX_WAIT);
    auto consider = [&](Clock::time_point deadline) {
        if (deadline <= now) {
            wait = Clock::duration::zero();
            return;
        }
        const auto remaining = deadline - now;
        if (remaining < wait) wait = remaining;
    };
    for (const auto& peer : peers) {
        if (peer.closed) continue;
        if (peer.phase == Phase::AwaitResponse) consider(peer.deadline);
        if (peer.tx_progress) consider(*peer.tx_progress + TX_STALL_TIMEOUT);
    }
    for (const auto& entry : flows) {
        const auto& state = entry.second;
        if (const auto deadline = state.gate.receipt_deadline()) consider(*deadline);
        if (state.unstop && state.unstop->canceled)
            consider(state.unstop->cancellation_deadline);
    }
    if (wait <= Clock::duration::zero()) return 0;
    const auto ms = std::chrono::ceil<std::chrono::milliseconds>(wait);
    return static_cast<int>(std::min(ms, POLL_MAX_WAIT).count());
}

} // namespace vctl::server_runtime
