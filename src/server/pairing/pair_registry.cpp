#include "server/pairing/pair_registry.hpp"

namespace vctl::server {

// Tạo các ô hiện diện rỗng cho những cặp trong cấu hình xác thực.
PairRegistry::PairRegistry(const CredentialMap& credentials) : credentials_(credentials) {
    // Dựng toàn bộ cặp từ cấu hình đã được validate trước khi listener chạy.
    for (const auto& entry : credentials_) {
        pairs_.try_emplace(entry.second.pair_id);
    }
}

// Gắn phiên khác 0 vào vai trò đã cấu hình; từ chối nếu ô đã có chủ sở hữu.
bool PairRegistry::attach(const std::string& client_id, ConnectionGeneration generation) {
    if (generation == 0) return false;
    const auto credential = credentials_.find(client_id);
    if (credential == credentials_.end()) return false;
    const auto pair = pairs_.find(credential->second.pair_id);
    if (pair == pairs_.end()) return false;

    auto& slot = credential->second.role == EndpointRole::Controller
                     ? pair->second.controller : pair->second.vehicle;
    if (slot.has_value()) return false; // Owner cũ vẫn giữ slot.
    slot = generation;
    return true;
}

// Giải phóng ô chỉ khi generation khớp, tránh dọn phiên cũ làm mất phiên mới.
bool PairRegistry::detach(const std::string& client_id,
                          ConnectionGeneration generation) noexcept {
    const auto credential = credentials_.find(client_id);
    if (credential == credentials_.end()) return false;
    const auto pair = pairs_.find(credential->second.pair_id);
    if (pair == pairs_.end()) return false;

    auto& slot = credential->second.role == EndpointRole::Controller
                     ? pair->second.controller : pair->second.vehicle;
    if (!slot || *slot != generation) return false;
    slot.reset();
    return true;
}

// Trả generation của peer đối diện cùng cặp, hoặc nullopt nếu không tìm thấy.
std::optional<ConnectionGeneration>
PairRegistry::counterpart(const std::string& client_id) const noexcept {
    const auto credential = credentials_.find(client_id);
    if (credential == credentials_.end()) return std::nullopt;
    const auto pair = pairs_.find(credential->second.pair_id);
    if (pair == pairs_.end()) return std::nullopt;
    return credential->second.role == EndpointRole::Controller
               ? pair->second.vehicle : pair->second.controller;
}

// Kiểm tra cả hai vai trò đã có phiên; không xác nhận cặp sẵn sàng định tuyến.
bool PairRegistry::both_authenticated(const std::string& pair_id) const noexcept {
    const auto pair = pairs_.find(pair_id);
    return pair != pairs_.end() && pair->second.both_authenticated();
}

} // namespace vctl::server
