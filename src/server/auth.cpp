#include "server/auth.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <sys/random.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstddef>

namespace vctl::server::auth {
namespace {

bool valid_id_char(std::uint8_t c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

} // namespace

bool encode_client_id(std::string_view id, ClientIdField& out) noexcept {
    out.fill(0);
    if (id.empty() || id.size() > out.size()) return false;
    for (std::size_t i = 0; i < id.size(); ++i) {
        const auto byte = static_cast<std::uint8_t>(id[i]);
        if (!valid_id_char(byte)) {
            out.fill(0);
            return false;
        }
        out[i] = byte;
    }
    return true;
}

std::optional<std::string> decode_client_id(const ClientIdField& field) {
    std::size_t length = 0;
    bool in_padding = false;
    for (const auto byte : field) {
        if (byte == 0) {
            in_padding = true;
        } else {
            if (in_padding || !valid_id_char(byte)) return std::nullopt;
            ++length;
        }
    }
    if (length == 0) return std::nullopt;
    return std::string(reinterpret_cast<const char*>(field.data()), length);
}

bool generate_nonce(Nonce& out) noexcept {
    out.fill(0);
    std::size_t written = 0;
    while (written < out.size()) {
        // getrandom(flags=0) lấy entropy trực tiếp từ hệ điều hành.
        const ssize_t n = ::getrandom(out.data() + written, out.size() - written, 0);
        if (n > 0) {
            written += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        out.fill(0);
        return false;
    }
    return true;
}

std::optional<Authenticator> compute_authenticator(
    const Secret& secret, const Nonce& nonce, const ClientIdField& id) {
    if (secret.empty() || secret.size() > static_cast<std::size_t>(INT_MAX)) {
        return std::nullopt;
    }

    // Input luôn đúng 64 byte theo VCTL v0.4, bao gồm NUL padding của ID.
    std::array<std::uint8_t, protocol::AUTH_NONCE_SIZE + protocol::CLIENT_ID_SIZE> input{};
    std::copy(nonce.begin(), nonce.end(), input.begin());
    std::copy(id.begin(), id.end(), input.begin() + nonce.size());

    Authenticator output{};
    unsigned int output_length = 0;
    auto* result = ::HMAC(::EVP_sha256(), secret.data(),
                          static_cast<int>(secret.size()), input.data(), input.size(),
                          output.data(), &output_length);
    if (result == nullptr || output_length != output.size()) return std::nullopt;
    return output;
}

bool verify_authenticator(const Secret& secret, const Nonce& nonce,
                          const ClientIdField& id, const Authenticator& received) {
    const auto expected = compute_authenticator(secret, nonce, id);
    if (!expected) return false;
    // CRYPTO_memcmp không dừng sớm ở byte khác đầu tiên.
    return ::CRYPTO_memcmp(expected->data(), received.data(), received.size()) == 0;
}

} // namespace vctl::server::auth
