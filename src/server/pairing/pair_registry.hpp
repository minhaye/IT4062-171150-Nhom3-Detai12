#pragma once

#include "server/auth/credentials.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace vctl::server {

// Generation là mã phiên TCP, KHÔNG phải raw fd (fd có thể được hệ điều hành tái sử dụng).
using ConnectionGeneration = std::uint64_t;

struct PairPresence {
    std::optional<ConnectionGeneration> controller;
    std::optional<ConnectionGeneration> vehicle;

    // Kiểm tra cả Controller và Vehicle đều có phiên xác thực đang giữ ô.
    bool both_authenticated() const noexcept {
        return controller.has_value() && vehicle.has_value();
    }
};

// Registry chỉ ghi nhận ownership/presence. M2-C chưa có routing, receipt barrier
// nên KHÔNG đánh dấu application-active hoặc phát PEER_STATUS(ONLINE).
class PairRegistry {
public:
    // Khởi tạo các cặp rỗng và giữ tham chiếu đến cấu hình xác thực.
    explicit PairRegistry(const CredentialMap& credentials);

    // Chỉ nhận client ID có trong config, generation khác 0, role chưa bị chiếm.
    bool attach(const std::string& client_id, ConnectionGeneration generation);

    // Chỉ xóa đúng phiên từng attach; teardown muộn không xóa owner mới.
    bool detach(const std::string& client_id, ConnectionGeneration generation) noexcept;

    // Tra phiên đối diện cùng pair_id; nullopt nếu chưa có peer.
    std::optional<ConnectionGeneration> counterpart(const std::string& client_id) const noexcept;

    // Đã có đủ socket xác thực; KHÔNG đồng nghĩa pair application-ready.
    bool both_authenticated(const std::string& pair_id) const noexcept;

private:
    const CredentialMap& credentials_;
    std::map<std::string, PairPresence> pairs_;
};

} // namespace vctl::server
