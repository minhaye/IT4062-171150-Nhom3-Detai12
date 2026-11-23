#pragma once

// hmac_sha256.hpp — Thư viện tính băm SHA-256 và mã xác thực thông điệp HMAC-SHA256
// Hiện thực độc lập bằng chuẩn C++17 thuần túy, không cần thư viện ngoài (như OpenSSL).
// Tuân theo các tiêu chuẩn quốc tế FIPS 180-4 (SHA-256) và RFC 2104 (HMAC).

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace vctl::crypto {

// ─── Thuật toán băm SHA-256 ──────────────────────────────────────────────────

namespace detail {

// Bảng hằng số K trong thuật toán SHA-256 (32 bit đầu phần thập phân căn bậc ba của 64 số nguyên tố đầu tiên)
inline constexpr std::uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

// Giá trị băm khởi tạo ban đầu H0 (32 bit đầu phần thập phân căn bậc hai của 8 số nguyên tố đầu tiên)
inline constexpr std::uint32_t H0[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

// Các phép toán thao tác bit logic của SHA-256
inline constexpr std::uint32_t rotr32(std::uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32u - n));
}
inline constexpr std::uint32_t ch(std::uint32_t e, std::uint32_t f, std::uint32_t g) noexcept {
    return (e & f) ^ (~e & g);
}
inline constexpr std::uint32_t maj(std::uint32_t a, std::uint32_t b, std::uint32_t c) noexcept {
    return (a & b) ^ (a & c) ^ (b & c);
}
inline constexpr std::uint32_t sigma0(std::uint32_t x) noexcept {
    return rotr32(x, 2) ^ rotr32(x, 13) ^ rotr32(x, 22);
}
inline constexpr std::uint32_t sigma1(std::uint32_t x) noexcept {
    return rotr32(x, 6) ^ rotr32(x, 11) ^ rotr32(x, 25);
}
inline constexpr std::uint32_t gamma0(std::uint32_t x) noexcept {
    return rotr32(x, 7) ^ rotr32(x, 18) ^ (x >> 3);
}
inline constexpr std::uint32_t gamma1(std::uint32_t x) noexcept {
    return rotr32(x, 17) ^ rotr32(x, 19) ^ (x >> 10);
}

// Cấu trúc trạng thái luồng tính toán SHA-256
struct Sha256State {
    std::uint32_t h[8];
    std::uint8_t  buf[64];
    std::uint64_t total_bytes = 0;
    std::size_t   buf_len     = 0;

    Sha256State() noexcept {
        for (int i = 0; i < 8; ++i) h[i] = H0[i];
    }

    // Hàm nén một khối dữ liệu 64 bytes
    void compress(const std::uint8_t block[64]) noexcept {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4])     << 24) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) <<  8) |
                   (static_cast<std::uint32_t>(block[i * 4 + 3]));
        }
        for (int i = 16; i < 64; ++i) {
            w[i] = gamma1(w[i - 2]) + w[i - 7] + gamma0(w[i - 15]) + w[i - 16];
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t t1 = hh + sigma1(e) + ch(e, f, g) + K[i] + w[i];
            std::uint32_t t2 = sigma0(a) + maj(a, b, c);
            hh = g; g = f; f = e; e = d + t1;
            d  = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    // Nạp thêm dữ liệu vào bộ đệm băm
    void update(const std::uint8_t* data, std::size_t len) noexcept {
        total_bytes += len;
        while (len > 0) {
            std::size_t copy = 64 - buf_len;
            if (copy > len) copy = len;
            std::memcpy(buf + buf_len, data, copy);
            buf_len += copy;
            data    += copy;
            len     -= copy;
            if (buf_len == 64) {
                compress(buf);
                buf_len = 0;
            }
        }
    }

    // Hoàn tất băm và trả về mảng kết quả 32 bytes (256 bits)
    std::array<std::uint8_t, 32> finalize() noexcept {
        std::uint64_t bits = total_bytes * 8;
        // Chèn byte padding 0x80
        std::uint8_t pad = 0x80;
        update(&pad, 1);
        // Đệm các byte 0 cho đến khi độ dài bộ đệm đạt 56 bytes
        static const std::uint8_t zeros[64] = {};
        while (buf_len != 56) {
            std::uint8_t z = 0;
            update(&z, 1);
        }
        // Gắn thêm độ dài tổng số bit theo chuẩn Big-Endian (8 bytes)
        std::uint8_t len_be[8];
        for (int i = 7; i >= 0; --i) {
            len_be[i] = static_cast<std::uint8_t>(bits & 0xFF);
            bits >>= 8;
        }
        update(len_be, 8);

        std::array<std::uint8_t, 32> out{};
        for (int i = 0; i < 8; ++i) {
            out[i * 4 + 0] = static_cast<std::uint8_t>(h[i] >> 24);
            out[i * 4 + 1] = static_cast<std::uint8_t>(h[i] >> 16);
            out[i * 4 + 2] = static_cast<std::uint8_t>(h[i] >>  8);
            out[i * 4 + 3] = static_cast<std::uint8_t>(h[i]);
        }
        return out;
    }
};

} // namespace detail

// Hàm tính nhanh mã băm SHA-256 cho một mảng bộ nhớ liền kề
inline std::array<std::uint8_t, 32> sha256(const std::uint8_t* data, std::size_t len) noexcept {
    detail::Sha256State st;
    st.update(data, len);
    return st.finalize();
}

// ─── Thuật toán mã xác thực thông điệp HMAC-SHA256 (RFC 2104) ────────────────
// Độ dài khóa (key_len) có thể tùy ý; nếu vượt quá 64 bytes sẽ được tự động băm trước.
inline std::array<std::uint8_t, 32> hmac_sha256(
    const std::uint8_t* key,  std::size_t key_len,
    const std::uint8_t* data, std::size_t data_len) noexcept
{
    // Kích thước khối (block size) của SHA-256 là 64 bytes
    std::uint8_t k[64] = {};

    if (key_len > 64) {
        // Nếu khóa dài hơn kích thước khối: băm khóa trước
        auto hk = sha256(key, key_len);
        std::memcpy(k, hk.data(), 32);
    } else {
        std::memcpy(k, key, key_len);
    }

    // Chuẩn bị các khóa lót nội bộ ipad (0x36) và opad (0x5C)
    std::uint8_t k_ipad[64], k_opad[64];
    for (int i = 0; i < 64; ++i) {
        k_ipad[i] = static_cast<std::uint8_t>(k[i] ^ 0x36u);
        k_opad[i] = static_cast<std::uint8_t>(k[i] ^ 0x5Cu);
    }

    // Băm vòng trong: SHA-256(k_ipad || data)
    detail::Sha256State inner;
    inner.update(k_ipad, 64);
    inner.update(data, data_len);
    auto inner_hash = inner.finalize();

    // Băm vòng ngoài: SHA-256(k_opad || inner_hash)
    detail::Sha256State outer;
    outer.update(k_opad, 64);
    outer.update(inner_hash.data(), 32);
    return outer.finalize();
}

} // namespace vctl::crypto
