#pragma once

// M2-A: helper xác thực nội bộ của Server; không thay đổi VCTL wire contract.
#include "vctl/protocol.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vctl::server::auth {

using ClientIdField = std::array<std::uint8_t, protocol::CLIENT_ID_SIZE>;
using Nonce = std::array<std::uint8_t, protocol::AUTH_NONCE_SIZE>;
using Authenticator = std::array<std::uint8_t, protocol::AUTHENTICATOR_SIZE>;
using Secret = std::vector<std::uint8_t>;

// Chỉ cho phép ASCII [A-Za-z0-9_.-], độ dài 1..32; padding bằng 0x00.
bool encode_client_id(std::string_view id, ClientIdField& out) noexcept;

// Từ chối ID rỗng, byte lạ, hoặc nonzero xuất hiện sau NUL padding.
std::optional<std::string> decode_client_id(const ClientIdField& field);

// Lấy 32 byte entropy từ OS (Linux getrandom), không dùng rand()/thời gian.
bool generate_nonce(Nonce& out) noexcept;

// HMAC-SHA256(PSK, nonce[32] || client_id_field[32]); trả 32 raw bytes.
std::optional<Authenticator> compute_authenticator(
    const Secret& secret, const Nonce& nonce, const ClientIdField& id);

// So sánh MAC trong constant time; không so sánh bằng operator==/memcmp.
bool verify_authenticator(const Secret& secret, const Nonce& nonce,
                          const ClientIdField& id, const Authenticator& received);

} // namespace vctl::server::auth
