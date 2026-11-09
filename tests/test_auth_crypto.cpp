#include "server/auth/auth.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>

int main() {
    using namespace vctl::server::auth;

    ClientIdField id{};
    assert(encode_client_id("controller_01", id));
    assert(id[0] == 'c' && id[12] == '1' && id[13] == 0);
    assert(decode_client_id(id) == std::string("controller_01"));

    // ID đủ 32 ký tự không bắt buộc có NUL kết thúc.
    const std::string max_id(32, 'Z');
    assert(encode_client_id(max_id, id));
    assert(decode_client_id(id) == max_id);
    assert(!encode_client_id("", id));
    assert(!encode_client_id(std::string(33, 'x'), id));
    assert(!encode_client_id("wrong id", id));
    assert(!encode_client_id("../bad/path", id));
    assert(!encode_client_id("a@b", id));
    assert(!decode_client_id(id)); // encode lỗi trả mảng 0.

    ClientIdField malformed{};
    malformed[0] = 'a';
    malformed[1] = 0;
    malformed[2] = 'b';
    assert(!decode_client_id(malformed)); // Không được có byte khác 0 sau padding.
    malformed.fill(0);
    assert(!decode_client_id(malformed));
    malformed[0] = 0xFF;
    assert(!decode_client_id(malformed));

    assert(encode_client_id("controller_01", id));
    Nonce nonce{};
    for (std::size_t i = 0; i < nonce.size(); ++i) {
        nonce[i] = static_cast<std::uint8_t>(i);
    }
    const std::string test_key = "demo-psk-only-for-unit-tests";
    const Secret secret(test_key.begin(), test_key.end());

    // Known-answer test tính độc lập bằng Python hashlib/hmac, không dùng code C++ đang test.
    const Authenticator expected{{
        0x5c, 0xfa, 0xaf, 0x66, 0x1d, 0x69, 0xc2, 0x4c,
        0x05, 0x85, 0x06, 0x1b, 0x8d, 0x4f, 0x43, 0x15,
        0x0d, 0x1a, 0x8c, 0x72, 0xb9, 0xe8, 0x6f, 0xac,
        0xa2, 0x59, 0x09, 0x8e, 0x70, 0xd0, 0x82, 0xd1
    }};
    const auto actual = compute_authenticator(secret, nonce, id);
    assert(actual.has_value());
    assert(*actual == expected);
    assert(verify_authenticator(secret, nonce, id, expected));

    auto corrupted = expected;
    corrupted[0] ^= 0x01;
    assert(!verify_authenticator(secret, nonce, id, corrupted));
    corrupted = expected;
    corrupted[31] ^= 0x01;
    assert(!verify_authenticator(secret, nonce, id, corrupted));

    auto different_nonce = nonce;
    different_nonce[0] ^= 0x80;
    assert(!verify_authenticator(secret, different_nonce, id, expected));
    ClientIdField different_id{};
    assert(encode_client_id("vehicle_01", different_id));
    assert(!verify_authenticator(secret, nonce, different_id, expected));
    assert(!verify_authenticator(Secret{}, nonce, id, expected));

    // Nonce không được tái sử dụng theo cách sinh cố định từ timestamp/rand().
    Nonce a{}, b{};
    assert(generate_nonce(a));
    assert(generate_nonce(b));
    assert(a != b); // Xác suất va chạm 2^-256; fail nếu entropy không phù hợp.

    std::cout << "PASS M2-A auth crypto: canonical ID, HMAC known-answer, invalid MAC, OS nonce\n";
}
