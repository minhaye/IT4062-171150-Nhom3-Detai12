#pragma once

#include "server/auth/auth.hpp"

#include <map>
#include <string>
#include <string_view>

namespace vctl::server {

enum class EndpointRole { Controller, Vehicle };

struct Credential {
    EndpointRole role = EndpointRole::Controller;
    std::string pair_id;
    auth::Secret secret;
};

using CredentialMap = std::map<std::string, Credential>;

// DIC-1 internal config (KHÔNG phải wire protocol):
// PSK là dữ liệu nhị phân được biểu diễn hex trong file chỉ đọc bởi owner.
// Đọc thất bại không trả partial config và không in secret ra stderr.
// Exactly five TAB-separated columns:
// pair_id, controller_id, controller_psk_hex, vehicle_id, vehicle_psk_hex.
// Each PSK is exactly 64 hex digits; each row defines one complete pair.
bool load_credentials(const std::string& path, CredentialMap& out,
                      std::string& error);

} // namespace vctl::server
