#include "server/auth/credentials.hpp"

#include <sys/stat.h>

#include <cctype>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

namespace vctl::server {
namespace {

// Đổi một ký tự hex thành giá trị 0–15; trả -1 nếu không hợp lệ.
int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Giải mã khóa hex dài 32–128 byte; trả false nếu độ dài hoặc ký tự sai.
bool parse_hex(const std::string& text, auth::Secret& out) {
    // Tối thiểu 32 byte PSK thử nghiệm; tối đa 128 byte để chặn cấp phát không giới hạn.
    if (text.size() < 64 || text.size() > 256 || text.size() % 2 != 0) return false;
    out.clear();
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int hi = hex_value(text[i]);
        const int lo = hex_value(text[i + 1]);
        if (hi < 0 || lo < 0) {
            out.clear();
            return false;
        }
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

// Kiểm tra ID cặp dài 1–32 ký tự và chỉ chứa chữ, số, gạch dưới, gạch nối, dấu chấm.
bool valid_pair_id(std::string_view pair) {
    if (pair.empty() || pair.size() > 32) return false;
    for (const char c : pair) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

} // namespace

// Đọc cấu hình xác thực từ tệp chỉ chủ sở hữu được truy cập, kiểm tra ID và vai trò.
// Chỉ thay out khi toàn bộ tệp hợp lệ; trả false kèm mô tả lỗi không chứa khóa.
bool load_credentials(const std::string& path, CredentialMap& out,
                      std::string& error) {
    struct stat info{};
    if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
        error = "credential file missing or not regular";
        return false;
    }
    // Ngăn file PSK vô tình cho group/other đọc. Không ghi secret vào repo.
    if ((info.st_mode & 0077) != 0) {
        error = "credential file must be owner-only (chmod 600)";
        return false;
    }
    std::ifstream input(path);
    if (!input) { error = "cannot open credential file"; return false; }
    CredentialMap parsed;
    std::map<std::string, unsigned> pair_roles;
    std::string line;
    std::size_t number = 0;
    while (std::getline(input, line)) {
        ++number;
        if (line.size() > 1024) {
            error = "credential line too long at line " + std::to_string(number);
            return false;
        }
        const auto start = line.find_first_not_of(" \t\r");
        if (start == std::string::npos || line[start] == '#') continue;
        std::istringstream words(line);
        std::string id, role_text, pair, key, extra;
        if (!(words >> id >> role_text >> pair >> key) || (words >> extra)) {
            error = "invalid credential line " + std::to_string(number);
            return false;
        }
        auth::ClientIdField field{};
        if (!auth::encode_client_id(id, field) || !valid_pair_id(pair)) {
            error = "invalid client or pair ID at line " + std::to_string(number);
            return false;
        }
        Credential credential{};
        if (role_text == "CONTROLLER") credential.role = EndpointRole::Controller;
        else if (role_text == "VEHICLE") credential.role = EndpointRole::Vehicle;
        else {
            error = "invalid endpoint role at line " + std::to_string(number);
            return false;
        }
        credential.pair_id = pair;
        if (!parse_hex(key, credential.secret)) {
            error = "invalid PSK format at line " + std::to_string(number);
            return false;
        }
        const unsigned bit = credential.role == EndpointRole::Controller ? 1u : 2u;
        if ((pair_roles[pair] & bit) != 0 || parsed.find(id) != parsed.end()) {
            error = "duplicate identity or role in pair at line " + std::to_string(number);
            return false;
        }
        pair_roles[pair] |= bit;
        parsed.emplace(std::move(id), std::move(credential));
        if (parsed.size() > 128 || pair_roles.size() > 64) {
            error = "credential capacity exceeded";
            return false;
        }
    }
    if (!input.eof()) { error = "credential read error"; return false; }
    if (parsed.empty()) { error = "credential file is empty"; return false; }
    out = std::move(parsed);
    return true;
}

} // namespace vctl::server
