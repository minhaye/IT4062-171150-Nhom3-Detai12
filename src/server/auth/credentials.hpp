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

// M2-B internal config (KHÔNG phải wire protocol):
// client_id ROLE pair_id PSK_HEX, cách nhau bằng whitespace.
// PSK là dữ liệu nhị phân được biểu diễn hex trong file chỉ đọc bởi owner.
// Đọc thất bại không trả partial config và không in secret ra stderr.
bool load_credentials(const std::string& path, CredentialMap& out,
                      std::string& error);

} // namespace vctl::server
