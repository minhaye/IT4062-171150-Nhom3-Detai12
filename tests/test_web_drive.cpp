// Kiểm thử Web Drive của Controller: parser HTTP, xác thực/định tuyến (Api) và DriveServer trên socket
// loopback thật. KHÔNG dùng ControllerStateMachine thật và KHÔNG có Server/Agent: callback apply là
// bản ghi lại lệnh. Việc lệnh đi đúng qua state machine/TX được kiểm ở test Python với mock Server.
#include "controller/web_drive.hpp"
#include "controller/web_drive_server.hpp"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <variant>
#include <vector>

using namespace vctl::controller;
using namespace vctl::controller::web;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static const std::string TOKEN = "test-token-0123456789abcdef";   // chỉ dùng cho test
static const std::uint16_t PORT = 9123;                            // Api chỉ so Host, không bind

struct Recorder {
    int calls = 0;
    Command last = CmdHelp{};
    ApplyResult next;   // kết quả trả về cho lần gọi tiếp theo
};

static Api make_api(Recorder& rec, const std::string& allow_origin = "http://127.0.0.1:8201",
                    std::uint16_t port = PORT) {
    Config cfg;
    cfg.port = port;
    cfg.token = TOKEN;
    cfg.allow_origin = allow_origin;
    return Api(cfg,
        [&rec](const Command& c) { ++rec.calls; rec.last = c; return rec.next; },
        [] { return std::string("{\"conn\":\"authenticated\",\"op\":\"stopped\"}"); });
}

static HttpRequest req(const char* method, const char* path, const std::string& body = "",
                       const std::string& token = TOKEN, const std::string& origin = "",
                       const std::string& host = "127.0.0.1:" + std::to_string(PORT),
                       const char* content_type = "application/json") {
    HttpRequest r;
    r.method = method; r.path = path; r.host = host; r.origin = origin;
    r.token = token; r.body = body; r.content_type = content_type;
    return r;
}

static HttpRequestParser::State feed_all(HttpRequestParser& p, const std::string& s) {
    return p.feed(s.data(), s.size());
}

// ---------------- parser ----------------

static void test_parser_complete_and_split() {
    HttpRequestParser whole;
    CHECK(feed_all(whole, "GET /api/status?x=1 HTTP/1.1\r\nHost: 127.0.0.1:9\r\nX-VCTL-Token: abc\r\n\r\n")
          == HttpRequestParser::State::Complete);
    CHECK(whole.request().method == "GET" && whole.request().path == "/api/status");
    CHECK(whole.request().host == "127.0.0.1:9" && whole.request().token == "abc");

    // Từng byte một, cả header lẫn body.
    const std::string text = "POST /api/drive HTTP/1.1\r\nhOsT:  h:1 \r\nContent-Type: application/json\r\n"
                             "Content-Length: 17\r\n\r\n{\"action\":\"stop\"}";
    HttpRequestParser slow;
    HttpRequestParser::State state = HttpRequestParser::State::NeedMore;
    for (std::size_t i = 0; i < text.size(); ++i) {
        CHECK(state == HttpRequestParser::State::NeedMore);
        state = slow.feed(&text[i], 1);
    }
    CHECK(state == HttpRequestParser::State::Complete);
    CHECK(slow.request().host == "h:1");                       // tên header không phân biệt hoa/thường, cắt khoảng trắng
    CHECK(slow.request().body == "{\"action\":\"stop\"}");
    CHECK(slow.request().content_type == "application/json");
}

static void expect_error(const std::string& raw, int status) {
    HttpRequestParser p;
    const auto state = feed_all(p, raw);
    CHECK(state == HttpRequestParser::State::Error);
    CHECK(p.error_status() == status);
}

static void test_parser_rejects_malformed_and_oversized() {
    expect_error("get / HTTP/1.1\r\nHost: x\r\n\r\n", 400);                         // method chữ thường
    expect_error("GET / HTTP/2\r\nHost: x\r\n\r\n", 400);                           // version lạ
    expect_error("GET /\r\nHost: x\r\n\r\n", 400);                                  // thiếu version
    expect_error("GET index HTTP/1.1\r\nHost: x\r\n\r\n", 400);                     // target không bắt đầu bằng /
    expect_error("GET / HTTP/1.1\r\nBadHeaderLine\r\n\r\n", 400);                   // header không có ':'
    expect_error("GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", 400);              // Host trùng
    expect_error("GET / HTTP/1.1\r\nOrigin: a\r\nOrigin: b\r\n\r\n", 400);          // Origin trùng
    expect_error("POST / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx", 400);
    expect_error("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", 400);     // không hỗ trợ chunked
    expect_error("POST / HTTP/1.1\r\nContent-Length: abc\r\n\r\n", 400);
    expect_error("POST / HTTP/1.1\r\nContent-Length: -1\r\n\r\n", 400);
    expect_error("POST / HTTP/1.1\r\nContent-Length: 1025\r\n\r\n", 413);            // body quá lớn
    expect_error("GET / HTTP/1.1\r\n" + std::string(5000, 'a'), 431);               // header quá lớn, chưa kết thúc
    expect_error("GET /" + std::string(300, 'a') + " HTTP/1.1\r\n\r\n", 400);        // target quá dài
    expect_error(std::string("GET /a\x01 HTTP/1.1\r\n\r\n"), 400);                  // ký tự điều khiển trong target

    // Body ngắn hơn Content-Length: chờ thêm, không Complete.
    HttpRequestParser partial;
    CHECK(feed_all(partial, "POST /x HTTP/1.1\r\nContent-Length: 5\r\n\r\nab") == HttpRequestParser::State::NeedMore);
    CHECK(feed_all(partial, "cde") == HttpRequestParser::State::Complete);
    CHECK(partial.request().body == "abcde");
}

// ---------------- helpers ----------------

static void test_helpers() {
    CHECK(constant_time_equal("abc", "abc"));
    CHECK(!constant_time_equal("abc", "abd"));
    CHECK(!constant_time_equal("abc", "abcd"));
    CHECK(!constant_time_equal("", "a"));
    CHECK(constant_time_equal("", ""));
    CHECK(valid_token(TOKEN));
    CHECK(!valid_token("short"));
    CHECK(!valid_token(std::string(129, 'a')));
    CHECK(!valid_token("has space in token 123456"));
    CHECK(!valid_token("line\nbreak0123456789ab"));
    CHECK(valid_origin("http://127.0.0.1:8201"));
    CHECK(valid_origin("http://localhost:8201"));
    CHECK(!valid_origin("https://127.0.0.1:8201"));
    CHECK(!valid_origin("http://127.0.0.1:8201/"));
    CHECK(!valid_origin("http://a b"));
    CHECK(!valid_origin("http://x\r\nSet-Cookie: a=b"));
    CHECK(!valid_origin(""));
}

// ---------------- Api ----------------

static void test_api_host_origin_and_token() {
    Recorder rec;
    const Api api = make_api(rec);
    const std::string set = "{\"action\":\"set\",\"throttle\":50,\"steering\":-75,\"epoch\":7,\"source\":\"manual\"}";

    // Host sai => 403, lệnh không được áp dụng.
    for (const char* host : {"evil.example:9123", "127.0.0.1:1", "127.0.0.1", "localhost", ""}) {
        CHECK(api.handle(req("POST", "/api/drive", set, TOKEN, "", host)).status == 403);
    }
    // Origin lạ / null / https => 403.
    for (const char* origin : {"http://evil.example", "null", "https://127.0.0.1:8201", "http://127.0.0.1:8202"}) {
        CHECK(api.handle(req("POST", "/api/drive", set, TOKEN, origin)).status == 403);
    }
    CHECK(rec.calls == 0);

    // Token thiếu / sai => 401.
    CHECK(api.handle(req("POST", "/api/drive", set, "")).status == 401);
    CHECK(api.handle(req("POST", "/api/drive", set, TOKEN + "x")).status == 401);
    CHECK(api.handle(req("GET", "/api/status", "", "wrong")).status == 401);
    CHECK(rec.calls == 0);

    // Hợp lệ: không Origin (curl / cùng origin), cùng origin, origin dashboard.
    CHECK(api.handle(req("POST", "/api/drive", set)).status == 200);
    CHECK(api.handle(req("POST", "/api/drive", set, TOKEN, "http://127.0.0.1:9123")).status == 200);
    const auto dash = api.handle(req("POST", "/api/drive", set, TOKEN, "http://127.0.0.1:8201"));
    CHECK(dash.status == 200);
    CHECK(dash.extra_headers.find("Access-Control-Allow-Origin: http://127.0.0.1:8201\r\n") != std::string::npos);
    CHECK(dash.extra_headers.find("Vary: Origin") != std::string::npos);
    CHECK(dash.extra_headers.find("Access-Control-Allow-Origin: *") == std::string::npos);
    CHECK(rec.calls == 3);

    // Không cấu hình allow_origin: origin dashboard bị từ chối.
    Recorder rec2;
    const Api strict = make_api(rec2, "");
    CHECK(strict.handle(req("POST", "/api/drive", set, TOKEN, "http://127.0.0.1:8201")).status == 403);
    CHECK(rec2.calls == 0);
}

static void test_api_preflight() {
    Recorder rec;
    const Api api = make_api(rec);
    auto pre = api.handle(req("OPTIONS", "/api/drive", "", "", "http://127.0.0.1:8201"));
    CHECK(pre.status == 204);                                            // preflight không mang token
    CHECK(pre.extra_headers.find("Access-Control-Allow-Origin: http://127.0.0.1:8201") != std::string::npos);
    CHECK(pre.extra_headers.find("Access-Control-Allow-Headers: Content-Type, X-VCTL-Token") != std::string::npos);
    CHECK(pre.extra_headers.find("Access-Control-Allow-Methods: GET, POST, OPTIONS") != std::string::npos);
    CHECK(api.handle(req("OPTIONS", "/api/status", "", "", "http://127.0.0.1:8201")).status == 204);
    CHECK(api.handle(req("OPTIONS", "/api/drive", "", "", "http://evil.example")).status == 403);
    CHECK(api.handle(req("OPTIONS", "/api/drive")).status == 403);        // không Origin: không phải preflight
    CHECK(api.handle(req("OPTIONS", "/nope", "", "", "http://127.0.0.1:8201")).status == 404);
    CHECK(rec.calls == 0);
}

static void test_api_commands_and_results() {
    Recorder rec;
    const Api api = make_api(rec);

    auto r = api.handle(req("POST", "/api/drive", "{\"action\":\"set\",\"throttle\":-100,\"steering\":100,\"epoch\":7,\"source\":\"auto\"}"));
    CHECK(r.status == 200 && rec.calls == 1);
    CHECK(std::holds_alternative<CmdSet>(rec.last));
    CHECK(std::get<CmdSet>(rec.last).throttle == -100 && std::get<CmdSet>(rec.last).steering == 100);
    CHECK(r.body == "{\"ok\":true,\"result\":\"ok\",\"epoch\":0}");
    CHECK(std::get<CmdSet>(rec.last).epoch == 7u && std::get<CmdSet>(rec.last).source == InputSource::Auto);

    r = api.handle(req("POST", "/api/drive", "{ \"action\" : \"stop\" }"));
    CHECK(r.status == 200 && std::holds_alternative<CmdStop>(rec.last));
    r = api.handle(req("POST", "/api/drive", "{\"action\":\"unstop\",\"epoch\":7}"));
    CHECK(std::holds_alternative<CmdUnstop>(rec.last));
    CHECK(std::get<CmdUnstop>(rec.last).epoch == 7u);

    // Kết quả từ chối của state machine được chuyển nguyên thành HTTP status + mã lỗi.
    rec.next = {false, 409, "not_armed"};
    r = api.handle(req("POST", "/api/drive", "{\"action\":\"set\",\"throttle\":10,\"steering\":0,\"epoch\":7,\"source\":\"manual\"}"));
    CHECK(r.status == 409 && r.body == "{\"ok\":false,\"error\":\"not_armed\",\"epoch\":0}");
    rec.next = {true, 202, "unstop_sent"};
    r = api.handle(req("POST", "/api/drive", "{\"action\":\"unstop\",\"epoch\":7}"));
    CHECK(r.status == 202 && r.body == "{\"ok\":true,\"result\":\"unstop_sent\",\"epoch\":0}");
    const int before = rec.calls;

    // Đầu vào sai: không bao giờ gọi apply.
    const char* bad_bodies[] = {
        "", "{}", "not json", "{\"action\":\"fly\"}", "{\"action\":\"set\"}",
        "{\"action\":\"set\",\"throttle\":10}", "{\"action\":\"set\",\"throttle\":101,\"steering\":0}",
        "{\"action\":\"set\",\"throttle\":0,\"steering\":-101}", "{\"action\":\"set\",\"throttle\":\"x\",\"steering\":0}",
        "{\"action\":\"quit\"}", "{\"action\":\"help\"}"};
    for (const char* body : bad_bodies) {
        CHECK(api.handle(req("POST", "/api/drive", body)).status == 400);
    }
    CHECK(rec.calls == before);

    CHECK(api.handle(req("POST", "/api/drive", "{\"action\":\"stop\"}", TOKEN, "", "127.0.0.1:" + std::to_string(PORT),
                         "text/plain")).status == 415);
    CHECK(api.handle(req("GET", "/api/drive")).status == 405);
    CHECK(api.handle(req("POST", "/api/status", "{}")).status == 405);
    CHECK(api.handle(req("DELETE", "/api/drive")).status == 405);
    CHECK(api.handle(req("GET", "/api/other")).status == 404);
    CHECK(rec.calls == before);
}

static void test_api_status_and_index() {
    Recorder rec;
    const Api api = make_api(rec);
    auto status = api.handle(req("GET", "/api/status"));
    CHECK(status.status == 200 && status.body.find("\"conn\":\"authenticated\"") != std::string::npos);

    // Trang chủ không cần token (dashboard phải tải được trước khi biết token) nhưng vẫn kiểm Host/Origin.
    auto index = api.handle(req("GET", "/", "", ""));
    CHECK(index.status == 200 && index.content_type.find("text/html") != std::string::npos);
    CHECK(api.handle(req("GET", "/", "", "", "", "evil.example:9123")).status == 403);
    CHECK(api.handle(req("POST", "/", "{}", "")).status == 405);
    const std::string wire = serialize(status);
    CHECK(wire.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    CHECK(wire.find("Content-Length: " + std::to_string(status.body.size())) != std::string::npos);
    CHECK(wire.find("Connection: close") != std::string::npos);
    CHECK(wire.find("Cache-Control: no-store") != std::string::npos);
}

// ---------------- F08: lược đồ JSON chặt ----------------
static void test_f08_strict_schema() {
    Recorder rec;
    const Api api = make_api(rec);
    const std::string ok_set = "{\"action\":\"set\",\"throttle\":10,\"steering\":-5,\"epoch\":9,\"source\":\"manual\"}";
    CHECK(api.handle(req("POST", "/api/drive", ok_set)).status == 200);
    CHECK(rec.calls == 1);
    const int base = rec.calls;
    // Mọi biến thể mơ hồ/lệch lược đồ đều bị 400 và KHÔNG được gọi apply.
    const char* bad[] = {
        // khóa trùng
        "{\"action\":\"set\",\"throttle\":10,\"throttle\":20,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        "{\"action\":\"stop\",\"action\":\"set\"}",
        // khóa lạ / thiếu epoch / thiếu source / nguồn lạ
        "{\"action\":\"stop\",\"extra\":1}",
        "{\"action\":\"set\",\"throttle\":1,\"steering\":0,\"epoch\":9}",
        "{\"action\":\"set\",\"throttle\":1,\"steering\":0,\"source\":\"manual\"}",
        "{\"action\":\"set\",\"throttle\":1,\"steering\":0,\"epoch\":9,\"source\":\"robot\"}",
        "{\"action\":\"unstop\"}", "{\"action\":\"unstop\",\"epoch\":0}", "{\"action\":\"unstop\",\"epoch\":-1}",
        "{\"action\":\"unstop\",\"epoch\":4294967296}", "{\"action\":\"unstop\",\"epoch\":1,\"throttle\":0}",
        // số không hợp lệ: thực, mũ, +, 0 đứng đầu, partial token, tràn
        "{\"action\":\"set\",\"throttle\":1.5,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        "{\"action\":\"set\",\"throttle\":1e1,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        "{\"action\":\"set\",\"throttle\":+1,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        "{\"action\":\"set\",\"throttle\":010,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        "{\"action\":\"set\",\"throttle\":10abc,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        "{\"action\":\"set\",\"throttle\":4294967296,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        "{\"action\":\"set\",\"throttle\":99999999999999999999,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        "{\"action\":\"set\",\"throttle\":-,\"steering\":0,\"epoch\":9,\"source\":\"manual\"}",
        // cấu trúc JSON hỏng / thừa
        "{\"action\":\"stop\"} garbage", "{\"action\":\"stop\"}}", "{\"action\":\"stop\",}", "[\"action\"]",
        "{\"action\":\"stop\"", "{action:\"stop\"}", "{\"action\":\"st\\u006fp\"}", "{\"action\":\"stop\\\"}",
        "{\"action\":null}", "{\"action\":true}", "{\"action\":[\"stop\"]}", "{\"action\":{\"a\":1}}",
        "{\"a\":1,\"b\":2,\"c\":3,\"d\":4,\"e\":5,\"f\":6,\"g\":7,\"h\":8,\"i\":9}",
        "{\"action\":\"averyveryveryverylongstring\"}"};
    for (const char* body : bad) {
        const int status = api.handle(req("POST", "/api/drive", body)).status;
        if (status != 400) std::fprintf(stderr, "unexpected status %d for %s\n", status, body);
        CHECK(status == 400);
    }
    CHECK(rec.calls == base);
    // Biên hợp lệ: epoch tối đa 2^32-1, -100/100, khoảng trắng và xuống dòng giữa các token.
    CHECK(api.handle(req("POST", "/api/drive",
        "{\n \"action\" : \"set\" , \"throttle\" : -100 , \"steering\" : 100 , \"epoch\" : 4294967295 , \"source\" : \"auto\" \n}"))
        .status == 200);
    CHECK(std::get<CmdSet>(rec.last).epoch == 4294967295u);
    CHECK(rec.calls == base + 1);
}

// ---------------- DriveServer trên socket loopback ----------------

static int connect_loopback(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    timeval tv{1, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { ::close(fd); return -1; }
    return fd;
}

// Một vòng poll + service như main.cpp (stdin/socket giả không có: chỉ pollfd của DriveServer).
static void pump(DriveServer& server, const Api& api, int rounds,
                 DriveServer::Clock::time_point now = DriveServer::Clock::now()) {
    for (int i = 0; i < rounds; ++i) {
        std::vector<pollfd> fds;
        server.append_pollfds(fds);
        ::poll(fds.data(), static_cast<nfds_t>(fds.size()), 10);
        server.service(fds, now, api);
    }
}

static std::string read_all(int fd) {
    std::string out;
    char buf[2048];
    ssize_t n;
    while ((n = ::recv(fd, buf, sizeof(buf), 0)) > 0) out.append(buf, static_cast<std::size_t>(n));
    return out;
}

static std::string exchange(DriveServer& server, const Api& api, const std::string& raw) {
    const int fd = connect_loopback(server.port());
    if (fd < 0) return {};
    ::send(fd, raw.data(), raw.size(), 0);
    pump(server, api, 6);
    std::string out = read_all(fd);
    ::close(fd);
    return out;
}

static std::string post_raw(std::uint16_t port, const std::string& body, const std::string& token = TOKEN) {
    return "POST /api/drive HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
           "\r\nContent-Type: application/json\r\nX-VCTL-Token: " + token +
           "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

static void test_server_roundtrip_and_loopback_bind() {
    DriveServer server;
    CHECK(!server.enabled());
    CHECK(server.start(0) && server.enabled() && server.port() != 0);
    Recorder rec;
    const Api api = make_api(rec, "", server.port());

    const std::string good = exchange(server, api, post_raw(server.port(), "{\"action\":\"unstop\",\"epoch\":3}"));
    CHECK(good.rfind("HTTP/1.1 200 OK", 0) == 0);
    CHECK(good.find("{\"ok\":true,\"result\":\"ok\",\"epoch\":0}") != std::string::npos);
    CHECK(rec.calls == 1 && std::holds_alternative<CmdUnstop>(rec.last));

    const std::string denied = exchange(server, api, post_raw(server.port(), "{\"action\":\"stop\"}", "wrong-token-wrong-token"));
    CHECK(denied.find("401") != std::string::npos);
    CHECK(rec.calls == 1);

    // Cổng đã bị chiếm => start thất bại, server cũ không bị ảnh hưởng.
    DriveServer second;
    CHECK(!second.start(server.port()));
    CHECK(!second.enabled());
}

static void test_server_split_request_and_errors() {
    DriveServer server;
    CHECK(server.start(0));
    Recorder rec;
    const Api api = make_api(rec, "", server.port());

    // Request đến thành hai mảnh, giữa hai mảnh server vẫn chạy bình thường.
    const int fd = connect_loopback(server.port());
    const std::string raw = post_raw(server.port(), "{\"action\":\"stop\"}");
    ::send(fd, raw.data(), 30, 0);
    pump(server, api, 3);
    CHECK(rec.calls == 0);
    ::send(fd, raw.data() + 30, raw.size() - 30, 0);
    pump(server, api, 6);
    CHECK(read_all(fd).find("200 OK") != std::string::npos);
    CHECK(rec.calls == 1);
    ::close(fd);

    // Request hỏng / quá lớn nhận được mã lỗi và không gọi apply.
    CHECK(exchange(server, api, "garbage\r\n\r\n").find("400") != std::string::npos);
    CHECK(exchange(server, api, "POST /api/drive HTTP/1.1\r\nContent-Length: 999999\r\n\r\n").find("413") != std::string::npos);
    CHECK(exchange(server, api, "GET / HTTP/1.1\r\n" + std::string(5000, 'a')).find("431") != std::string::npos);
    CHECK(rec.calls == 1);
}

static void test_server_slow_clients_and_capacity() {
    DriveServer server;
    CHECK(server.start(0));
    Recorder rec;
    const Api api = make_api(rec, "", server.port());

    // Client im lặng bị cắt sau CLIENT_LIFETIME (dùng đồng hồ giả, không cần chờ thật).
    const int idle = connect_loopback(server.port());
    pump(server, api, 3);
    CHECK(server.client_count() == 1);
    pump(server, api, 2, DriveServer::Clock::now() + std::chrono::seconds(3));
    CHECK(server.client_count() == 0);
    char c;
    CHECK(::recv(idle, &c, 1, 0) == 0);                                     // server đã đóng
    ::close(idle);

    // Đủ MAX_CLIENTS client im lặng: client thứ 9 KHÔNG được phục vụ (không accept, tránh tốn tài nguyên),
    // nhưng được phục vụ ngay khi có chỗ trống. Số client không bao giờ vượt MAX_CLIENTS.
    std::vector<int> fds;
    for (std::size_t i = 0; i < DriveServer::MAX_CLIENTS; ++i) {
        fds.push_back(connect_loopback(server.port()));
        pump(server, api, 2);
    }
    CHECK(server.client_count() == DriveServer::MAX_CLIENTS);
    const int extra = connect_loopback(server.port());
    const std::string raw = post_raw(server.port(), "{\"action\":\"stop\"}");
    ::send(extra, raw.data(), raw.size(), 0);
    pump(server, api, 6);
    CHECK(server.client_count() <= DriveServer::MAX_CLIENTS);
    CHECK(rec.calls == 0);                                                   // chưa được phục vụ khi đầy
    ::close(fds.back());                                                     // giải phóng một chỗ
    fds.pop_back();
    pump(server, api, 8);
    CHECK(rec.calls == 1);                                                   // giờ client thừa được phục vụ
    CHECK(read_all(extra).find("200 OK") != std::string::npos);
    for (int fd : fds) ::close(fd);
    ::close(extra);
    pump(server, api, 4);
    CHECK(server.client_count() == 0);                                       // client đóng thì được dọn

    // Server vẫn phục vụ bình thường sau tất cả.
    CHECK(exchange(server, api, post_raw(server.port(), "{\"action\":\"stop\"}")).find("200 OK") != std::string::npos);
    server.close_all();
    CHECK(!server.enabled());
}

int main() {
    test_parser_complete_and_split();
    test_parser_rejects_malformed_and_oversized();
    test_helpers();
    test_api_host_origin_and_token();
    test_api_preflight();
    test_api_commands_and_results();
    test_api_status_and_index();
    test_f08_strict_schema();
    test_server_roundtrip_and_loopback_bind();
    test_server_split_request_and_errors();
    test_server_slow_clients_and_capacity();
    if (failures) { std::fprintf(stderr, "test_web_drive: %d failure(s)\n", failures); return 1; }
    std::puts("test_web_drive: ALL 11 TESTS PASSED");
    return 0;
}
