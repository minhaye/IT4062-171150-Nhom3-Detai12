#include "server/runtime/server_state.hpp"


namespace vctl::server_runtime {

// Giữ cấu hình xác thực và tạo trạng thái luồng riêng cho từng cặp.
Server::Server(const server::CredentialMap& config) : credentials(config), registry(config) {
    for (const auto& entry : config) flows.try_emplace(entry.second.pair_id);
}

// Tìm phiên đã xác thực còn sống theo generation, không dựa trên fd tái sử dụng.
Peer* Server::find(server::ConnectionGeneration generation) {
    if (generation == 0) return nullptr;
    for (auto& peer : peers)
        if (!peer.closed && peer.generation == generation &&
            peer.phase == Phase::Authenticated) return &peer;
    return nullptr;
}

// Tìm peer đối diện cùng cặp qua generation đang được registry giữ.
Peer* Server::counterpart(const Peer& peer) {
    const auto generation = registry.counterpart(peer.owner_id);
    return generation ? find(*generation) : nullptr;
}

// Trả trạng thái luồng của cặp đã gắn với peer.
PairFlow& Server::flow(const Peer& peer) { return flows.at(peer.pair_id); }

} // namespace vctl::server_runtime
