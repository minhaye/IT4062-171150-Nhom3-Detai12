#pragma once

// command.hpp — Bộ phân tích cú pháp lệnh người dùng cho Controller CLI
// Bóc tách chuỗi ký tự người dùng nhập từ bàn phím thành các kiểu Command cụ thể.

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace vctl::controller {

// ─── Các kiểu lệnh sau khi phân tích cú pháp ─────────────────────────────────

struct CmdHelp   {}; // Lệnh trợ giúp
struct CmdStop   {}; // Lệnh phanh khẩn cấp
struct CmdUnstop {}; // Lệnh yêu cầu mở khóa an toàn
struct CmdQuit   {}; // Lệnh thoát ứng dụng

struct CmdSet {
    int throttle = 0;  // Ga trong khoảng: -100..100
    int steering = 0;  // Lái trong khoảng: -100..100
};

// ParseError được trả về khi người dùng nhập có nội dung nhưng sai cú pháp/tham số.
// Các dòng trống hoặc chỉ chứa dấu cách sẽ bị bỏ qua trong im lặng (std::nullopt).
struct ParseError {
    std::string message;
};

using Command = std::variant<CmdHelp, CmdStop, CmdUnstop, CmdQuit, CmdSet>;
using ParseResult = std::variant<Command, ParseError>;

// ─── Các hàm bổ trợ xử lý chuỗi ─────────────────────────────────────────────

// Cắt bỏ khoảng trắng ở đầu và cuối chuỗi
inline std::string trim(const std::string& s) {
    std::size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    std::size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Thử chuyển đổi chuỗi thành số nguyên hệ thập phân, không chứa ký tự lạ.
// Trả về false nếu chuỗi không phải là số hợp lệ.
inline bool parse_int(const std::string& tok, int& out) {
    if (tok.empty()) return false;
    try {
        std::size_t pos = 0;
        long v = std::stol(tok, &pos);
        if (pos != tok.size()) return false;
        out = static_cast<int>(v);
        return true;
    } catch (...) {
        return false;
    }
}

// Tách chuỗi thành các từ cách nhau bởi khoảng trắng (tối đa max_parts từ)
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
//   std::nullopt         — Dòng trống hoặc toàn dấu cách (không làm gì, không báo lỗi)
//   ParseResult(Command) — Lệnh phân tích cú pháp thành công
//   ParseResult(ParseError) — Có nhập lệnh nhưng sai định dạng/tham số
inline std::optional<ParseResult> parse_command(const std::string& raw_line) {
    std::string line = trim(raw_line);
    if (line.empty()) return std::nullopt;

    auto parts = split(line);
    if (parts.empty()) return std::nullopt;

    const std::string& verb = parts[0];

    // Lệnh help
    if (verb == "help") {
        if (parts.size() != 1)
            return ParseResult{ParseError{"'help' takes no arguments"}};
        return ParseResult{Command{CmdHelp{}}};
    }

    // Lệnh stop (phanh khẩn cấp)
    if (verb == "stop") {
        if (parts.size() != 1)
            return ParseResult{ParseError{"'stop' takes no arguments"}};
        return ParseResult{Command{CmdStop{}}};
    }

    // Lệnh unstop (yêu cầu mở khóa)
    if (verb == "unstop") {
        if (parts.size() != 1)
            return ParseResult{ParseError{"'unstop' takes no arguments"}};
        return ParseResult{Command{CmdUnstop{}}};
    }

    // Lệnh quit/exit (thoát chương trình)
    if (verb == "quit" || verb == "exit") {
        if (parts.size() != 1)
            return ParseResult{ParseError{"'quit' takes no arguments"}};
        return ParseResult{Command{CmdQuit{}}};
    }

    // Lệnh set <ga> <lái>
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
        return ParseResult{Command{CmdSet{thr, str}}};
    }

    return ParseResult{ParseError{"Unknown command '" + verb + "'. Type 'help' for usage."}};
}

} // namespace vctl::controller
