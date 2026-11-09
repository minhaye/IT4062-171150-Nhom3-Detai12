#include "server/auth/credentials.hpp"

#include <sys/stat.h>

#include <array>
#include <fstream>
#include <set>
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

// Giải mã khóa hex đúng 32 byte theo DIC-1; trả false nếu độ dài hoặc ký tự sai.
bool parse_hex(const std::string& text, auth::Secret& out) {
    if (text.size() != 64) return false;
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
    std::set<std::string> pairs;
    std::string line;
    std::size_t number = 0;
    while (std::getline(input, line)) {
        ++number;
        if (line.size() > 1024) {
            error = "credential line too long at line " + std::to_string(number);
            return false;
        }
        // Accept LF/CRLF line endings, but never trim fields or replace TABs with spaces.
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.front() == '#') continue;
        std::array<std::string, 5> columns;
        std::size_t start = 0;
        for (std::size_t i = 0; i < columns.size(); ++i) {
            const auto end = line.find('\t', start);
            if ((i < 4 && end == std::string::npos) ||
                (i == 4 && end != std::string::npos)) {
                error = "expected five TAB-separated columns at line " + std::to_string(number);
                return false;
            }
            columns[i] = line.substr(start, end == std::string::npos ? end : end - start);
            if (end != std::string::npos) start = end + 1;
        }
        const auto& pair = columns[0];
        const auto& controller_id = columns[1];
        const auto& vehicle_id = columns[3];
        auth::ClientIdField field{};
        if (!valid_pair_id(pair) || !auth::encode_client_id(controller_id, field) ||
            !auth::encode_client_id(vehicle_id, field)) {
            error = "invalid client or pair ID at line " + std::to_string(number);
            return false;
        }
        Credential controller{EndpointRole::Controller, pair, {}};
        Credential vehicle{EndpointRole::Vehicle, pair, {}};
        if (!parse_hex(columns[2], controller.secret) || !parse_hex(columns[4], vehicle.secret)) {
            error = "invalid PSK format at line " + std::to_string(number);
            return false;
        }
        if (controller_id == vehicle_id || parsed.count(controller_id) || parsed.count(vehicle_id)) {
            error = "duplicate identity at line " + std::to_string(number);
            return false;
        }
        if (!pairs.insert(pair).second) {
            error = "duplicate pair ID at line " + std::to_string(number);
            return false;
        }
        parsed.emplace(controller_id, std::move(controller));
        parsed.emplace(vehicle_id, std::move(vehicle));
        if (parsed.size() > 128 || pairs.size() > 64) {
            error = "credential capacity exceeded";
            return false;
        }
    }
    if (!input.eof()) { error = "credential read error"; return false; }
    if (parsed.empty()) { error = "credential file is empty"; return false; }
    out = std::move(parsed);
    error.clear();
    return true;
}

} // namespace vctl::server
