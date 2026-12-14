#pragma once

// command.hpp — Bộ phân tích cú pháp lệnh người dùng cho Controller CLI
// Bóc tách chuỗi ký tự người dùng nhập từ bàn phím thành các kiểu Command cụ thể.

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace vctl::controller {

// ─── Các kiểu lệnh sau khi phân tích cú pháp ─────────────────────────────────

struct CmdHelp   {}; // Lệnh trợ giúp
struct CmdStop   {}; // Lệnh phanh khẩn cấp
struct CmdQuit   {}; // Lệnh thoát ứng dụng

// Nguồn đầu vào của lệnh lái từ Web Drive (stdin luôn là "console", không mang epoch).
enum class InputSource : std::uint8_t { Manual, Auto };

struct CmdUnstop {
    // Chỉ Web Drive điền: epoch quyền lái mà trình duyệt nhìn thấy. stdin để trống.
    std::optional<std::uint32_t> epoch;
    std::optional<InputSource> sampled_source = std::nullopt;
}; // Lệnh yêu cầu mở khóa an toàn

struct CmdKeys {
    std::uint32_t epoch;
    std::uint32_t ticket;  // zero requests a new capture ticket
    std::uint8_t mask;
    InputSource source = InputSource::Manual;
};

struct CmdSet {
    int throttle = 0;  // Ga trong khoảng: -100..100
    int steering = 0;  // Lái trong khoảng: -100..100
    std::optional<std::uint32_t> epoch;     // chỉ Web Drive điền (xem input_authority.hpp)
    InputSource source = InputSource::Manual;
    bool renewal = false;                // Web heartbeat; cannot refresh operator idle.
};

// ParseError được trả về khi người dùng nhập có nội dung nhưng sai cú pháp/tham số.
// Các dòng trống hoặc chỉ chứa dấu cách sẽ bị bỏ qua trong im lặng (std::nullopt).
struct ParseError {
    std::string message;
};

using Command = std::variant<CmdHelp, CmdStop, CmdUnstop, CmdQuit, CmdSet, CmdKeys>;
using ParseResult = std::variant<Command, ParseError>;

// ─── Các hàm bổ trợ xử lý chuỗi ─────────────────────────────────────────────

// Cắt bỏ khoảng trắng ở đầu và cuối chuỗi.
inline std::string trim(const std::string& s) {
    std::size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    std::size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Phân tích số nguyên thập phân HOÀN CHỈNH và kiểm tra khoảng [lo, hi] TRƯỚC khi thu hẹp kiểu.
// Chấp nhận: dấu '-' tùy chọn rồi 1..18 chữ số. Từ chối: rỗng, khoảng trắng, dấu '+', token dở
// ("12x"), tràn số (kể cả 4294967296 từng bị thu hẹp thành 0), hex/thập phân/mũ.
inline bool parse_int_range(const std::string& tok, long long lo, long long hi, long long& out) {
    if (tok.empty()) return false;
    std::size_t i = 0;
    const bool negative = tok[0] == '-';
    if (negative) i = 1;
    const std::size_t digits = tok.size() - i;
    if (digits == 0 || digits > 18) return false;      // 18 chữ số luôn vừa long long
    long long value = 0;
    for (; i < tok.size(); ++i) {
        const char c = tok[i];
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    if (negative) value = -value;
    if (value < lo || value > hi) return false;
    out = value;
    return true;
}

// Thử chuyển đổi chuỗi thành số nguyên `int`; false nếu sai cú pháp hoặc ngoài khoảng của int.
inline bool parse_int(const std::string& tok, int& out) {
    long long v = 0;
    if (!parse_int_range(tok, std::numeric_limits<int>::min(), std::numeric_limits<int>::max(), v))
        return false;
    out = static_cast<int>(v);
    return true;
}

// Tách chuỗi thành các từ cách nhau bởi khoảng trắng (tối đa `max_parts` từ).
inline std::vector<std::string> split(const std::string& s, int max_parts = 8) {
    std::vector<std::string> parts;
    std::size_t i = 0;
    while (i < s.size() && static_cast<int>(parts.size()) < max_parts) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        if (i >= s.size()) break;
        std::size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != '\t') ++j;
        parts.push_back(s.substr(i, j - i));
        i = j;
    }
    return parts;
}

// ─── Hàm phân tích cú pháp chính ────────────────────────────────────────────

// Giá trị trả về:
//   nullopt              — Dòng trống / toàn dấu cách (không làm gì, không báo lỗi)
//   ParseResult(Command) — Lệnh phân tích cú pháp thành công
//   ParseResult(ParseError) — Có nhập nội dung nhưng không hợp lệ

inline std::optional<ParseResult> parse_command(const std::string& raw_line) {
    std::string line = trim(raw_line);
    if (line.empty()) return std::nullopt;

    auto parts = split(line);
    if (parts.empty()) return std::nullopt;

    const std::string& verb = parts[0];

    if (verb == "help") {
        if (parts.size() != 1)
            return ParseResult{ParseError{"'help' takes no arguments"}};
        return ParseResult{Command{CmdHelp{}}};
    }

    if (verb == "stop") {
        if (parts.size() != 1)
            return ParseResult{ParseError{"'stop' takes no arguments"}};
        return ParseResult{Command{CmdStop{}}};
    }

    if (verb == "unstop") {
        if (parts.size() != 1)
            return ParseResult{ParseError{"'unstop' takes no arguments"}};
        return ParseResult{Command{CmdUnstop{}}};
    }

    if (verb == "quit" || verb == "exit") {
        if (parts.size() != 1)
            return ParseResult{ParseError{"'quit' takes no arguments"}};
        return ParseResult{Command{CmdQuit{}}};
    }

    if (verb == "set") {
        if (parts.size() != 3)
            return ParseResult{ParseError{"Usage: set <throttle> <steering>  (integers -100..100)"}};
        int thr = 0, str = 0;
        if (!parse_int(parts[1], thr))
            return ParseResult{ParseError{"throttle must be an integer in [-100, 100]"}};
        if (!parse_int(parts[2], str))
            return ParseResult{ParseError{"steering must be an integer in [-100, 100]"}};
        if (thr < -100 || thr > 100)
            return ParseResult{ParseError{"throttle out of range [-100, 100]"}};
        if (str < -100 || str > 100)
            return ParseResult{ParseError{"steering out of range [-100, 100]"}};
        CmdSet set;
        set.throttle = thr;
        set.steering = str;
        return ParseResult{Command{set}};
    }

    return ParseResult{ParseError{"Unknown command '" + verb + "'. Type 'help' for usage."}};
}

} // namespace vctl::controller
