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
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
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
        if (buffer_.size() - body_offset_ > content_length_) return fail(400);
        if (buffer_.size() - body_offset_ == content_length_) {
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
    static bool header_name_char(unsigned char c) {
        return std::isalnum(c) || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
    }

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
            if (!std::all_of(header.begin(), header.begin() + colon, header_name_char) ||
                !std::all_of(header.begin() + colon + 1, header.end(),
                             [](unsigned char c) { return c == '\t' || (c >= 0x20 && c != 0x7f); })) {
                fail(400);
                return false;
            }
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
    std::uint32_t epoch = 0;     // epoch quyền lái SAU khi áp dụng (0 = không áp dụng/không biết)
    std::uint32_t ticket = 0;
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

// Giá trị của một thành viên JSON phẳng: số nguyên hoặc chuỗi ngắn. Không có float/bool/null/lồng nhau.
struct JsonValue {
    bool is_string = false;
    long long number = 0;
    std::string text;
};
using JsonObject = std::vector<std::pair<std::string, JsonValue>>;

inline constexpr std::size_t MAX_JSON_MEMBERS = 8;
inline constexpr std::size_t MAX_JSON_TEXT = 16;

// Parser JSON phẳng NGHIÊM NGẶT cho body của /api/drive. Từ chối (trả false) mọi thứ mơ hồ: khóa trùng,
// số thực/mũ/dấu '+'/số 0 đứng đầu/số quá dài, chuỗi có escape hoặc ký tự điều khiển, giá trị lồng nhau,
// dấu phẩy thừa, và bất kỳ ký tự nào sau '}'. Không cắt cụt, không đoán.
inline bool parse_flat_json(const std::string& body, JsonObject& out) {
    out.clear();
    std::size_t i = 0;
    const auto ws = [&] {
        while (i < body.size() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n')) ++i;
    };
    const auto read_string = [&](std::string& dst) -> bool {
        if (i >= body.size() || body[i] != '"') return false;
        ++i;
        dst.clear();
        while (i < body.size() && body[i] != '"') {
            const unsigned char c = static_cast<unsigned char>(body[i]);
            if (c < 0x20 || c == '\\' || c >= 0x7f || dst.size() >= MAX_JSON_TEXT) return false;
            dst.push_back(static_cast<char>(c));
            ++i;
        }
        if (i >= body.size()) return false;
        ++i;   // dấu " đóng
        return true;
    };
    ws();
    if (i >= body.size() || body[i] != '{') return false;
    ++i;
    ws();
    if (i < body.size() && body[i] == '}') { ++i; ws(); return i == body.size(); }
    for (;;) {
        std::string key;
        ws();
        if (!read_string(key) || key.empty()) return false;
        for (const auto& m : out) if (m.first == key) return false;      // khóa trùng
        ws();
        if (i >= body.size() || body[i] != ':') return false;
        ++i;
        ws();
        JsonValue value;
        if (i < body.size() && body[i] == '"') {
            value.is_string = true;
            if (!read_string(value.text)) return false;
        } else {
            const std::size_t begin = i;
            if (i < body.size() && body[i] == '-') ++i;
            const std::size_t digits_begin = i;
            while (i < body.size() && body[i] >= '0' && body[i] <= '9') ++i;
            const std::size_t digits = i - digits_begin;
            if (digits == 0 || digits > 10) return false;
            if (digits > 1 && body[digits_begin] == '0') return false;   // 007
            if (i < body.size() && (body[i] == '.' || body[i] == 'e' || body[i] == 'E' ||
                                     body[i] == '+' || body[i] == '-')) return false;
            if (!parse_int_range(body.substr(begin, i - begin), -9999999999LL, 9999999999LL, value.number))
                return false;
        }
        if (out.size() >= MAX_JSON_MEMBERS) return false;
        out.emplace_back(std::move(key), std::move(value));
        ws();
        if (i >= body.size()) return false;
        if (body[i] == ',') { ++i; continue; }
        if (body[i] == '}') { ++i; break; }
        return false;
    }
    ws();
    return i == body.size();
}

inline const JsonValue* find_member(const JsonObject& obj, const char* key) {
    for (const auto& m : obj) if (m.first == key) return &m.second;
    return nullptr;
}

// Mọi khóa của object phải nằm trong danh sách cho phép (lược đồ đóng).
inline bool only_keys(const JsonObject& obj, std::initializer_list<const char*> allowed) {
    for (const auto& m : obj) {
        bool ok = false;
        for (const char* a : allowed) if (m.first == a) { ok = true; break; }
        if (!ok) return false;
    }
    return true;
}

inline bool int_member(const JsonObject& obj, const char* key, long long lo, long long hi, long long& out) {
    const JsonValue* v = find_member(obj, key);
    if (!v || v->is_string || v->number < lo || v->number > hi) return false;
    out = v->number;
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
        if (req.method != "POST" && !req.body.empty()) return error_response(400, "unexpected_body");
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
        if (req.content_type != "application/json" && req.content_type != "application/json; charset=utf-8")
            return error_response(415, "content_type_must_be_json");

        detail::JsonObject obj;
        if (!detail::parse_flat_json(req.body, obj)) return error_response(400, "bad_json");
        const detail::JsonValue* action = detail::find_member(obj, "action");
        if (!action || !action->is_string) return error_response(400, "missing_action");
        Command cmd;
        long long epoch = 0;
        if (action->text == "stop") {
            if (!detail::only_keys(obj, {"action"})) return error_response(400, "bad_schema");
            cmd = CmdStop{};
        } else if (action->text == "unstop" || action->text == "arm-keys1" || action->text == "arm-auto1") {
            if (!detail::only_keys(obj, {"action", "epoch"}) ||
                !detail::int_member(obj, "epoch", 1, 0xFFFFFFFFLL, epoch))
                return error_response(400, "bad_schema");
            CmdUnstop c;
            c.epoch = static_cast<std::uint32_t>(epoch);
            if (action->text == "arm-keys1") c.sampled_source = InputSource::Manual;
            if (action->text == "arm-auto1") c.sampled_source = InputSource::Auto;
            cmd = c;
        } else if (action->text == "keys-ticket1" || action->text == "keys1" || action->text == "auto1") {
            long long ticket = 0, mask = 0;
            if (!detail::int_member(obj, "epoch", 1, 0xFFFFFFFFLL, epoch))
                return error_response(400, "bad_schema");
            const bool is_auto = action->text == "auto1";
            if (action->text != "keys-ticket1") {
                if (!detail::only_keys(obj, {"action", "epoch", "ticket", "mask"}) ||
                    !detail::int_member(obj, "ticket", 1, 0xFFFFFFFFLL, ticket) ||
                    !detail::int_member(obj, "mask", 0, is_auto ? 3 : 7, mask))
                    return error_response(400, "bad_schema");
            } else if (!detail::only_keys(obj, {"action", "epoch"})) {
                return error_response(400, "bad_schema");
            }
            cmd = CmdKeys{static_cast<std::uint32_t>(epoch), static_cast<std::uint32_t>(ticket),
                          static_cast<std::uint8_t>(mask), is_auto ? InputSource::Auto : InputSource::Manual};
        } else if (action->text == "set" || action->text == "renew") {
            long long throttle = 0, steering = 0;
            if (!detail::only_keys(obj, {"action", "throttle", "steering", "epoch", "source"}))
                return error_response(400, "bad_schema");
            if (!detail::int_member(obj, "throttle", -100, 100, throttle) ||
                !detail::int_member(obj, "steering", -100, 100, steering))
                return error_response(400, "throttle_steering_out_of_range");
            const detail::JsonValue* source = detail::find_member(obj, "source");
            if (!detail::int_member(obj, "epoch", 1, 0xFFFFFFFFLL, epoch) || !source || !source->is_string ||
                (source->text != "manual" && source->text != "auto"))
                return error_response(400, "bad_schema");
            CmdSet c;
            c.throttle = static_cast<int>(throttle);
            c.steering = static_cast<int>(steering);
            c.epoch = static_cast<std::uint32_t>(epoch);
            c.source = source->text == "auto" ? InputSource::Auto : InputSource::Manual;
            c.renewal = action->text == "renew";
            cmd = c;
        } else {
            return error_response(400, "unknown_action");
        }

        const ApplyResult result = apply_(cmd);
        HttpResponse r;
        r.status = result.http_status;
        std::string tail = "\",\"epoch\":" + std::to_string(result.epoch);
        if (result.ticket) tail += ",\"ticket\":" + std::to_string(result.ticket);
        tail += "}";
        r.body = result.accepted
            ? std::string("{\"ok\":true,\"result\":\"") + result.code + tail
            : std::string("{\"ok\":false,\"error\":\"") + result.code + tail;
        return r;
    }

    Config config_;
    ApplyFn apply_;
    StatusFn status_;
};

} // namespace vctl::controller::web
