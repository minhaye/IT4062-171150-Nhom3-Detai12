#pragma once

// command.hpp — Controller CLI command parser
// Parses user line input into typed Command variants.

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace vctl::controller {

// ─── Parsed command types ──────────────────────────────────────────────────

struct CmdHelp   {};
struct CmdStop   {};
struct CmdUnstop {};
struct CmdQuit   {};

struct CmdSet {
    int throttle = 0;  // -100..100
    int steering = 0;  // -100..100
};

// ParseError is returned when the input is non-empty but malformed.
// Empty / whitespace-only lines are silently ignored (nullopt).
struct ParseError {
    std::string message;
};

using Command = std::variant<CmdHelp, CmdStop, CmdUnstop, CmdQuit, CmdSet>;
using ParseResult = std::variant<Command, ParseError>;

// ─── Helpers ──────────────────────────────────────────────────────────────

// Trim leading/trailing whitespace.
inline std::string trim(const std::string& s) {
    std::size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    std::size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Try to parse a decimal integer with no extra text. Returns false on failure.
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

// Split a string into at most `max_parts` whitespace-delimited tokens.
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

// ─── Main parse function ───────────────────────────────────────────────────

// Returns:
//   nullopt              — empty / whitespace-only line (no effect, no error)
//   ParseResult(Command) — successfully parsed command
//   ParseResult(ParseError) — non-empty but invalid input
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
        return ParseResult{Command{CmdSet{thr, str}}};
    }

    return ParseResult{ParseError{"Unknown command '" + verb + "'. Type 'help' for usage."}};
}

} // namespace vctl::controller
