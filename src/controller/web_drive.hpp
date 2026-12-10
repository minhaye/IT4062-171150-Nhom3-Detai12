#pragma once

// web_drive.hpp — Logic "Web Drive" của Controller: parser HTTP tăng dần, xác thực, định tuyến, JSON.
//
// THUẦN LOGIC: không socket, không thread, không chạm ControllerStateMachine. Mọi lệnh lái đi
// qua callback ApplyFn do main.cpp cung cấp, và callback đó dùng đúng cửa xử lý như stdin
// (handle_user_unstop / handle_user_set / handle_user_stop). Quy tắc an toàn (STOP, idle,
// receipt, thứ tự frame) vì vậy vẫn nằm hoàn toàn trong state machine, không bị vòng qua.
//
// Mô hình đe dọa: chỉ lắng nghe loopback; mỗi request phải đúng Host, Origin hợp lệ (cùng origin
// hoặc origin dashboard được cấu hình), và (với /api/*) token bí mật. Không dùng CORS "*".

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "command.hpp"
#include "web_dashboard_assets.hpp"

namespace vctl::controller::web {

inline constexpr std::size_t MAX_HEAD_BYTES = 4096;
inline constexpr std::size_t MAX_BODY_BYTES = 1024;
inline constexpr std::size_t MIN_TOKEN_LENGTH = 16;
inline constexpr std::size_t MAX_TOKEN_LENGTH = 128;

struct HttpRequest {
    std::string method;
    std::string path;          // không gồm query
    std::string host;
    std::string origin;
    std::string content_type;
    std::string token;         // header X-VCTL-Token
    std::string body;
};

// Parser tăng dần cho một request (không keep-alive, không chunked). Có giới hạn kích thước.
class HttpRequestParser {
public:
    enum class State { NeedMore, Complete, Error };

    State feed(const char* data, std::size_t size) {
        if (state_ != State::NeedMore) return state_;
        buffer_.append(data, size);
        if (!head_done_) {
            const std::size_t end = buffer_.find("\r\n\r\n");
            if (end == std::string::npos) {
                if (buffer_.size() > MAX_HEAD_BYTES) return fail(431);
                return State::NeedMore;
            }
            if (end + 4 > MAX_HEAD_BYTES) return fail(431);
            if (!parse_head(buffer_.substr(0, end + 2))) return state_;   // đã đặt Error
            body_offset_ = end + 4;
            head_done_ = true;
        }
        if (buffer_.size() - body_offset_ >= content_length_) {
            request_.body = buffer_.substr(body_offset_, content_length_);
            state_ = State::Complete;
        }
        return state_;
    }

    const HttpRequest& request() const noexcept { return request_; }
    int error_status() const noexcept { return error_status_; }

private:
    State fail(int status) {
        state_ = State::Error;
        error_status_ = status;
        return state_;
    }

    static std::string lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }

    static bool valid_token_char(unsigned char c) { return c >= 0x21 && c <= 0x7e; }

    // head = request line + header lines, mỗi dòng kết thúc "\r\n".
    bool parse_head(const std::string& head) {
        const std::size_t line_end = head.find("\r\n");
        const std::string line = head.substr(0, line_end);
        const std::size_t sp1 = line.find(' ');
        const std::size_t sp2 = sp1 == std::string::npos ? std::string::npos : line.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) { fail(400); return false; }
        request_.method = line.substr(0, sp1);
        std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
        const std::string version = line.substr(sp2 + 1);
        if (request_.method.empty() || request_.method.size() > 8 ||
            !std::all_of(request_.method.begin(), request_.method.end(),
                         [](unsigned char c) { return std::isupper(c) != 0; })) { fail(400); return false; }
        if (version != "HTTP/1.1" && version != "HTTP/1.0") { fail(400); return false; }
        if (target.empty() || target[0] != '/' || target.size() > 256 ||
            !std::all_of(target.begin(), target.end(), valid_token_char)) { fail(400); return false; }
        const std::size_t query = target.find('?');
        request_.path = query == std::string::npos ? target : target.substr(0, query);

        bool seen_host = false, seen_origin = false, seen_type = false, seen_token = false,
             seen_length = false;
        std::size_t pos = line_end + 2;
        while (pos < head.size()) {
            const std::size_t end = head.find("\r\n", pos);
            const std::string header = head.substr(pos, end - pos);
            pos = end + 2;
            if (header.empty()) break;
            const std::size_t colon = header.find(':');
            if (colon == std::string::npos || colon == 0) { fail(400); return false; }
            const std::string name = lower(header.substr(0, colon));
            std::string value = header.substr(colon + 1);
            const std::size_t first = value.find_first_not_of(" \t");
            const std::size_t last = value.find_last_not_of(" \t");
            value = first == std::string::npos ? std::string() : value.substr(first, last - first + 1);

            auto take = [&](bool& seen, std::string& out) -> bool {
                if (seen) return false;           // header trùng lặp: từ chối (chống smuggling)
                seen = true;
                out = value;
                return true;
            };
            if (name == "host") { if (!take(seen_host, request_.host)) { fail(400); return false; } }
            else if (name == "origin") { if (!take(seen_origin, request_.origin)) { fail(400); return false; } }
            else if (name == "content-type") { if (!take(seen_type, request_.content_type)) { fail(400); return false; } }
            else if (name == "x-vctl-token") { if (!take(seen_token, request_.token)) { fail(400); return false; } }
            else if (name == "content-length") {
                if (seen_length) { fail(400); return false; }
                seen_length = true;
                if (value.empty() || value.size() > 9 ||
                    !std::all_of(value.begin(), value.end(),
                                 [](unsigned char c) { return std::isdigit(c) != 0; })) { fail(400); return false; }
                const unsigned long parsed = std::strtoul(value.c_str(), nullptr, 10);
                if (parsed > MAX_BODY_BYTES) { fail(413); return false; }
                content_length_ = static_cast<std::size_t>(parsed);
            } else if (name == "transfer-encoding") {
                fail(400); return false;          // không hỗ trợ chunked
            }
        }
        return true;
    }

    std::string buffer_;
    HttpRequest request_;
    State state_ = State::NeedMore;
    bool head_done_ = false;
    std::size_t body_offset_ = 0;
    std::size_t content_length_ = 0;
    int error_status_ = 0;
};

struct Config {
    std::uint16_t port = 0;
    std::string token;           // bí mật dùng chung với dashboard; bắt buộc
    std::string allow_origin;    // origin dashboard được phép gọi cross-origin (vd http://127.0.0.1:8201)
};

// Kết quả áp dụng một lệnh vào state machine (do main.cpp tạo).
struct ApplyResult {
    bool accepted = true;
    int http_status = 200;
    std::string code = "ok";     // định danh ngắn: "publishing", "not_armed", "offline", ...
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
    std::string extra_headers;   // mỗi dòng kết thúc bằng \r\n
};

inline const char* status_text(int status) {
    switch (status) {
        case 200: return "OK";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type";
        case 431: return "Request Header Fields Too Large";
        case 503: return "Service Unavailable";
        default:  return "Error";
    }
}

inline std::string serialize(const HttpResponse& r) {
    std::string out = "HTTP/1.1 " + std::to_string(r.status) + " " + status_text(r.status) + "\r\n";
    out += "Content-Type: " + r.content_type + "\r\n";
    out += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
    out += "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n";
    out += r.extra_headers;
    out += "\r\n";
    out += r.body;
    return out;
}

inline HttpResponse error_response(int status, const char* code) {
    HttpResponse r;
    r.status = status;
    r.body = std::string("{\"ok\":false,\"error\":\"") + code + "\"}";
    return r;
}

// So sánh thời gian không phụ thuộc vị trí byte khác nhau đầu tiên.
inline bool constant_time_equal(const std::string& a, const std::string& b) {
    unsigned char diff = static_cast<unsigned char>(a.size() != b.size());
    const std::size_t n = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char x = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        const unsigned char y = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff |= static_cast<unsigned char>(x ^ y);
    }
    return diff == 0;
}

// Token hợp lệ: 16..128 ký tự in được, không khoảng trắng (an toàn khi đặt trong header).
inline bool valid_token(const std::string& t) {
    return t.size() >= MIN_TOKEN_LENGTH && t.size() <= MAX_TOKEN_LENGTH &&
           std::all_of(t.begin(), t.end(), [](unsigned char c) { return c >= 0x21 && c <= 0x7e; });
}

// Origin cấu hình: "http://host[:port]" không có path, không ký tự điều khiển/khoảng trắng.
inline bool valid_origin(const std::string& o) {
    if (o.rfind("http://", 0) != 0 || o.size() < 9 || o.size() > 100) return false;
    return std::all_of(o.begin() + 7, o.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '.' || c == '-' || c == ':' || c == '[' || c == ']';
    });
}

namespace detail {

inline bool json_int(const std::string& body, const char* key, int& out) {
    const std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = body.find(needle);
    if (pos == std::string::npos) return false;
    pos = body.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < body.size() && body[pos] == ' ') ++pos;
    char* stop = nullptr;
    const long value = std::strtol(body.c_str() + pos, &stop, 10);
    if (stop == body.c_str() + pos || value < -1000000 || value > 1000000) return false;
    out = static_cast<int>(value);
    return true;
}

inline bool json_string(const std::string& body, const char* key, std::string& out) {
    const std::string needle = std::string("\"") + key + "\"";
    std::size_t pos = body.find(needle);
    if (pos == std::string::npos) return false;
    pos = body.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    pos = body.find('"', pos);
    if (pos == std::string::npos) return false;
    const std::size_t end = body.find('"', pos + 1);
    if (end == std::string::npos) return false;
    out = body.substr(pos + 1, end - pos - 1);
    return true;
}

} // namespace detail

class Api {
public:
    using ApplyFn = std::function<ApplyResult(const Command&)>;
    using StatusFn = std::function<std::string()>;

    Api(Config config, ApplyFn apply, StatusFn status)
        : config_(std::move(config)), apply_(std::move(apply)), status_(std::move(status)) {}

    HttpResponse handle(const HttpRequest& req) const {
        const std::string port = std::to_string(config_.port);
        // 1. Host phải là loopback đúng cổng (chặn DNS rebinding).
        if (req.host != "127.0.0.1:" + port && req.host != "localhost:" + port)
            return error_response(403, "forbidden_host");

        // 2. Origin (nếu có) phải là cùng origin hoặc origin dashboard được cấu hình.
        std::string cors;
        if (!req.origin.empty()) {
            const bool same_origin = req.origin == "http://" + req.host;
            const bool dashboard = !config_.allow_origin.empty() && req.origin == config_.allow_origin;
            if (!same_origin && !dashboard) return error_response(403, "forbidden_origin");
            cors = "Access-Control-Allow-Origin: " + req.origin + "\r\nVary: Origin\r\n";
        }

        HttpResponse resp = route(req, !cors.empty());
        resp.extra_headers += cors;
        return resp;
    }

private:
    HttpResponse route(const HttpRequest& req, bool has_origin) const {
        if (req.path == "/" || req.path == "/index.html") {
            if (req.method != "GET") return error_response(405, "method_not_allowed");
            HttpResponse r;
            r.content_type = "text/html; charset=utf-8";
            r.body = DASHBOARD_HTML;
            // Trang chỉ được chạy script nội tuyến của chính nó và chỉ gọi tới loopback; không nhúng, không rò referrer
            // (token nằm trong URL fragment nên không bao giờ gửi đi, nhưng vẫn tắt referrer cho chắc).
            r.extra_headers = "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
                              "style-src 'unsafe-inline'; connect-src http://127.0.0.1:*; base-uri 'none'; "
                              "form-action 'none'; frame-ancestors 'none'\r\n"
                              "X-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n";
            return r;
        }
        const bool drive = req.path == "/api/drive";
        const bool status = req.path == "/api/status";
        if (!drive && !status) return error_response(404, "not_found");

        if (req.method == "OPTIONS") {
            // Preflight: chỉ có nghĩa khi có Origin đã được chấp nhận ở bước trước.
            if (!has_origin) return error_response(403, "forbidden_origin");
            HttpResponse r;
            r.status = 204;
            r.extra_headers = "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                              "Access-Control-Allow-Headers: Content-Type, X-VCTL-Token\r\n"
                              "Access-Control-Max-Age: 600\r\n";
            return r;
        }
        if (!constant_time_equal(req.token, config_.token)) return error_response(401, "bad_token");

        if (status) {
            if (req.method != "GET") return error_response(405, "method_not_allowed");
            HttpResponse r;
            r.body = status_ ? status_() : std::string("{}");
            return r;
        }
        if (req.method != "POST") return error_response(405, "method_not_allowed");
        if (req.content_type.rfind("application/json", 0) != 0)
            return error_response(415, "content_type_must_be_json");

        std::string action;
        if (!detail::json_string(req.body, "action", action)) return error_response(400, "missing_action");
        Command cmd;
        if (action == "stop") {
            cmd = CmdStop{};
        } else if (action == "unstop") {
            cmd = CmdUnstop{};
        } else if (action == "set") {
            int throttle = 0, steering = 0;
            if (!detail::json_int(req.body, "throttle", throttle) ||
                !detail::json_int(req.body, "steering", steering) ||
                throttle < -100 || throttle > 100 || steering < -100 || steering > 100)
                return error_response(400, "throttle_steering_out_of_range");
            cmd = CmdSet{throttle, steering};
        } else {
            return error_response(400, "unknown_action");
        }

        const ApplyResult result = apply_(cmd);
        HttpResponse r;
        r.status = result.http_status;
        r.body = result.accepted
            ? std::string("{\"ok\":true,\"result\":\"") + result.code + "\"}"
            : std::string("{\"ok\":false,\"error\":\"") + result.code + "\"}";
        return r;
    }

    Config config_;
    ApplyFn apply_;
    StatusFn status_;
};

} // namespace vctl::controller::web
