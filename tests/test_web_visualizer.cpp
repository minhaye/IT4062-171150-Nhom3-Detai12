// Real loopback HTTP/SSE tests for WebVisualizer (no mocks of the server itself).
// Browser rendering is NOT covered here: only bytes served over a real TCP socket.
#include "backends/web_visualizer.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <cstdlib>

using namespace vctl::backends;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static int connect_to(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    timeval tv{2, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { ::close(fd); return -1; }
    return fd;
}

// Reads until `needle` appears or timeout/EOF; returns everything read.
static std::string read_until(int fd, const char* needle) {
    std::string out;
    char buf[2048];
    while (out.find(needle) == std::string::npos) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<std::size_t>(n));
    }
    return out;
}

static std::string http_get(std::uint16_t port, const char* path) {
    const int fd = connect_to(port);
    if (fd < 0) return {};
    const std::string req = std::string("GET ") + path + " HTTP/1.1\r\nHost: x\r\n\r\n";
    ::send(fd, req.data(), req.size(), 0);
    std::string out;
    char buf[4096];
    ssize_t n;
    while ((n = ::recv(fd, buf, sizeof(buf), 0)) > 0) out.append(buf, static_cast<std::size_t>(n));
    ::close(fd);
    return out;
}

static void test_pages_and_obstacles() {
    WebVisualizer viz(0);
    viz.set_obstacles({{12.0, 6.0, 13.0, 9.0}});
    CHECK(viz.start());
    CHECK(viz.port() != 0);

    const auto index = http_get(viz.port(), "/");
    CHECK(index.find("200 OK") != std::string::npos);
    CHECK(index.find("text/html") != std::string::npos);
    CHECK(index.find("VCTL Vehicle Visualizer") != std::string::npos);

    const auto obs = http_get(viz.port(), "/obstacles");
    CHECK(obs.find("application/json") != std::string::npos);
    CHECK(obs.find("\"x0\":12.000") != std::string::npos);
    CHECK(obs.find("\"y1\":9.000") != std::string::npos);

    const auto missing = http_get(viz.port(), "/nope");
    CHECK(missing.find("404") != std::string::npos);
    viz.stop();
}

static void test_sse_stream_delivers_updates() {
    WebVisualizer viz(0);
    CHECK(viz.start());

    const int fd = connect_to(viz.port());
    CHECK(fd >= 0);
    const char req[] = "GET /stream HTTP/1.1\r\nHost: x\r\n\r\n";
    ::send(fd, req, sizeof(req) - 1, 0);

    VehicleStateSnapshot snap;
    snap.x = 4.25; snap.y = 7.5; snap.theta = 0.5; snap.velocity = 1.5;
    snap.applied_throttle = 60; snap.collision_fault = true;
    viz.update_state(snap, 2);

    const std::string all = read_until(fd, "\"fault\":1,");
    CHECK(all.find("text/event-stream") != std::string::npos);
    CHECK(all.find("data: {\"x\":4.250,\"y\":7.500,\"th\":0.500,\"v\":1.500") != std::string::npos);
    CHECK(all.find("\"th_pct\":60") != std::string::npos);
    CHECK(all.find("\"status\":2") != std::string::npos);
    CHECK(all.find("\"fault\":1") != std::string::npos);
    ::close(fd);
    viz.stop();
}

static void test_loopback_only_and_port_conflict() {
    WebVisualizer first(0);
    CHECK(first.start());
    WebVisualizer second(first.port());            // cổng đã bị chiếm
    CHECK(!second.start());
    CHECK(!second.is_running());
    first.stop();
}

static void test_stop_with_open_stream_client_is_bounded() {
    WebVisualizer viz(0);
    CHECK(viz.start());
    const int fd = connect_to(viz.port());
    const char req[] = "GET /stream HTTP/1.1\r\nHost: x\r\n\r\n";
    ::send(fd, req, sizeof(req) - 1, 0);
    read_until(fd, "\r\n\r\n");
    const auto t0 = std::chrono::steady_clock::now();
    viz.stop();                                    // client vẫn đang mở: stop() không được treo
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    CHECK(ms < 1500);
    CHECK(!viz.is_running());
    ::close(fd);
}

static void test_update_state_without_clients_and_restart() {
    WebVisualizer viz(0);
    viz.update_state(VehicleStateSnapshot{}, 0);   // trước start(): không lỗi
    CHECK(viz.start());
    for (int i = 0; i < 1000; ++i) viz.update_state(VehicleStateSnapshot{}, 0);
    viz.stop();
    viz.stop();                                    // idempotent
    CHECK(!viz.is_running());
}

// ---- Giai đoạn 2: CORS, /arena, POST /api/drive ----

static std::string http_raw(std::uint16_t port, const std::string& raw) {
    const int fd = connect_to(port);
    if (fd < 0) return {};
    ::send(fd, raw.data(), raw.size(), 0);
    std::string out;
    char buf[4096];
    ssize_t n;
    while ((n = ::recv(fd, buf, sizeof(buf), 0)) > 0) out.append(buf, static_cast<std::size_t>(n));
    ::close(fd);
    return out;
}

static std::string post_drive(std::uint16_t port, const std::string& body,
                              const std::string& host_override = "",
                              const std::string& origin = "",
                              const char* content_type = "application/json") {
    const std::string host = host_override.empty() ? "127.0.0.1:" + std::to_string(port) : host_override;
    std::string req = "POST /api/drive HTTP/1.1\r\nHost: " + host + "\r\n";
    if (!origin.empty()) req += "Origin: " + origin + "\r\n";
    req += std::string("Content-Type: ") + content_type + "\r\n";
    req += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    return http_raw(port, req);
}

static void test_cors_and_preflight_only_on_read_endpoints() {
    WebVisualizer viz(0);
    viz.set_obstacles({{1.0, 1.0, 2.0, 2.0}});
    CHECK(viz.start());
    for (const char* path : {"/obstacles", "/arena"}) {
        const auto r = http_get(viz.port(), path);
        CHECK(r.find("200 OK") != std::string::npos);
        CHECK(r.find("Access-Control-Allow-Origin: *") != std::string::npos);
    }
    const int fd = connect_to(viz.port());
    const char req[] = "GET /stream HTTP/1.1\r\nHost: x\r\n\r\n";
    ::send(fd, req, sizeof(req) - 1, 0);
    CHECK(read_until(fd, "\r\n\r\n").find("Access-Control-Allow-Origin: *") != std::string::npos);
    ::close(fd);

    for (const char* path : {"/obstacles", "/arena", "/stream"}) {
        const auto r = http_raw(viz.port(), std::string("OPTIONS ") + path +
            " HTTP/1.1\r\nHost: x\r\nOrigin: http://other.example\r\n"
            "Access-Control-Request-Method: GET\r\n\r\n");
        CHECK(r.find("204") != std::string::npos);
        CHECK(r.find("Access-Control-Allow-Origin: *") != std::string::npos);
        CHECK(r.find("Access-Control-Allow-Methods: GET, OPTIONS") != std::string::npos);
    }
    // Endpoint ghi lệnh không có preflight/CORS: trình duyệt khác origin không thể gọi.
    const auto drive_pre = http_raw(viz.port(),
        "OPTIONS /api/drive HTTP/1.1\r\nHost: x\r\nOrigin: http://other.example\r\n\r\n");
    CHECK(drive_pre.find("404") != std::string::npos);
    CHECK(drive_pre.find("Access-Control-Allow-Origin") == std::string::npos);
    viz.stop();
}

static void test_arena_endpoint() {
    WebVisualizer viz(0);
    CHECK(viz.start());
    const auto def = http_get(viz.port(), "/arena");
    CHECK(def.find("\"width\":20.000") != std::string::npos);
    CHECK(def.find("\"height\":15.000") != std::string::npos);
    CHECK(def.find("\"vehicle_length\":0.500") != std::string::npos);
    CHECK(def.find("\"drive\":false") != std::string::npos);

    viz.set_arena(SimulationConfig::open_arena_defaults());
    const auto wide = http_get(viz.port(), "/arena");
    CHECK(wide.find("\"width\":120.000") != std::string::npos);
    CHECK(wide.find("\"height\":90.000") != std::string::npos);
    CHECK(wide.find("\"vehicle_length\":1.200") != std::string::npos);
    CHECK(wide.find("\"wheelbase\":0.850") != std::string::npos);
    CHECK(wide.find("\"drive\":false") != std::string::npos);
    viz.stop();
}

static void test_drive_is_read_only_without_handler() {
    WebVisualizer viz(0);
    CHECK(viz.start());
    const auto r = post_drive(viz.port(), "{\"action\":\"stop\"}");
    CHECK(r.find("404") != std::string::npos);
    CHECK(http_get(viz.port(), "/arena").find("\"drive\":false") != std::string::npos);
    viz.stop();
}

static void test_drive_accepts_valid_commands_same_origin() {
    WebVisualizer viz(0);
    DriveCommand last;
    int calls = 0;
    std::mutex m;
    viz.set_drive_handler([&](const DriveCommand& c) { std::lock_guard<std::mutex> l(m); last = c; ++calls; });
    CHECK(viz.start());
    CHECK(http_get(viz.port(), "/arena").find("\"drive\":true") != std::string::npos);

    auto r = post_drive(viz.port(), "{\"action\":\"set\",\"throttle\":50,\"steering\":-75}");
    CHECK(r.find("200 OK") != std::string::npos && r.find("{\"ok\":true}") != std::string::npos);
    CHECK(r.find("Access-Control-Allow-Origin") == std::string::npos);   // không CORS cho ghi
    { std::lock_guard<std::mutex> l(m);
      CHECK(calls == 1 && last.action == DriveCommand::Action::Set && last.throttle == 50 && last.steering == -75); }

    r = post_drive(viz.port(), "{\"action\":\"unstop\"}", "localhost:" + std::to_string(viz.port()),
                   "http://localhost:" + std::to_string(viz.port()));
    CHECK(r.find("200 OK") != std::string::npos);
    r = post_drive(viz.port(), "{ \"action\" : \"stop\" }");
    CHECK(r.find("200 OK") != std::string::npos);
    { std::lock_guard<std::mutex> l(m);
      CHECK(calls == 3 && last.action == DriveCommand::Action::Stop); }

    // Body đến sau header trong một lần gửi khác (TCP có thể tách).
    const int fd = connect_to(viz.port());
    const std::string body = "{\"action\":\"set\",\"throttle\":-100,\"steering\":100}";
    const std::string head = "POST /api/drive HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(viz.port()) +
        "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    ::send(fd, head.data(), head.size(), 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ::send(fd, body.data(), body.size(), 0);
    std::string out; char buf[1024]; ssize_t n;
    while ((n = ::recv(fd, buf, sizeof(buf), 0)) > 0) out.append(buf, static_cast<std::size_t>(n));
    ::close(fd);
    CHECK(out.find("200 OK") != std::string::npos);
    { std::lock_guard<std::mutex> l(m);
      CHECK(calls == 4 && last.throttle == -100 && last.steering == 100); }
    viz.stop();
}

static void test_drive_rejects_bad_requests() {
    WebVisualizer viz(0);
    int calls = 0;
    std::mutex m;
    viz.set_drive_handler([&](const DriveCommand&) { std::lock_guard<std::mutex> l(m); ++calls; });
    CHECK(viz.start());
    const std::string good = "{\"action\":\"set\",\"throttle\":10,\"steering\":0}";

    CHECK(post_drive(viz.port(), good, "evil.example:80").find("403") != std::string::npos);       // Host lạ
    CHECK(post_drive(viz.port(), good, "127.0.0.1:1").find("403") != std::string::npos);            // sai cổng
    CHECK(post_drive(viz.port(), good, "", "http://evil.example").find("403") != std::string::npos); // Origin lạ
    CHECK(post_drive(viz.port(), good, "", "null").find("403") != std::string::npos);
    CHECK(post_drive(viz.port(), good, "", "", "text/plain").find("415") != std::string::npos);
    CHECK(post_drive(viz.port(), "{\"action\":\"fly\"}").find("400") != std::string::npos);
    CHECK(post_drive(viz.port(), "{}").find("400") != std::string::npos);
    CHECK(post_drive(viz.port(), "not json").find("400") != std::string::npos);
    CHECK(post_drive(viz.port(), "{\"action\":\"set\",\"throttle\":10}").find("400") != std::string::npos);
    CHECK(post_drive(viz.port(), "{\"action\":\"set\",\"throttle\":101,\"steering\":0}").find("400") != std::string::npos);
    CHECK(post_drive(viz.port(), "{\"action\":\"set\",\"throttle\":0,\"steering\":-101}").find("400") != std::string::npos);
    CHECK(post_drive(viz.port(), "{\"action\":\"set\",\"throttle\":\"x\",\"steering\":0}").find("400") != std::string::npos);

    // Content-Length quá lớn: đóng kết nối, không gọi handler.
    const std::string huge = "POST /api/drive HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(viz.port()) +
        "\r\nContent-Type: application/json\r\nContent-Length: 999999\r\n\r\n{}";
    CHECK(http_raw(viz.port(), huge).find("200") == std::string::npos);
    { std::lock_guard<std::mutex> l(m); CHECK(calls == 0); }

    // GET vào /api/drive không phải là lệnh.
    CHECK(http_get(viz.port(), "/api/drive").find("404") != std::string::npos);
    { std::lock_guard<std::mutex> l(m); CHECK(calls == 0); }
    viz.stop();
}

// ---- DEV2-FINAL-01 F06: vòng đời client, dữ liệu cũ, không còn luồng detach ----

static void test_f06_stream_reports_validity_and_age() {
    WebVisualizer viz(0);
    CHECK(viz.start());
    const int fd = connect_to(viz.port());
    const char req[] = "GET /stream HTTP/1.1\r\nHost: x\r\n\r\n";
    ::send(fd, req, sizeof(req) - 1, 0);
    read_until(fd, "\r\n\r\n");
    // Chưa có dữ liệu: chỉ keepalive, KHÔNG có "valid":1 giả.
    const std::string idle = read_until(fd, "keepalive");
    CHECK(idle.find("keepalive") != std::string::npos && idle.find("\"valid\":1") == std::string::npos);
    viz.update_state(VehicleStateSnapshot{}, 1);
    const std::string first = read_until(fd, "\"seq\"");
    CHECK(first.find("\"valid\":1") != std::string::npos && first.find("\"age_ms\":") != std::string::npos);
    // Không có cập nhật mới: dữ liệu vẫn được gửi lại và age_ms phải tăng (viewer thấy dữ liệu đứng).
    std::this_thread::sleep_for(std::chrono::milliseconds(1300));
    const std::string later = read_until(fd, "\"seq\"");
    const auto pos = later.rfind("\"age_ms\":");
    CHECK(pos != std::string::npos && std::atoll(later.c_str() + pos + 9) >= 400);
    ::close(fd);
    viz.stop();
}

static void test_f06_many_and_stalled_clients_teardown() {
    std::vector<int> fds;
    {
        WebVisualizer viz(0);
        CHECK(viz.start());
        const char req[] = "GET /stream HTTP/1.1\r\nHost: x\r\n\r\n";
        for (int i = 0; i < 12; ++i) {                  // vượt MAX_CLIENTS: phần dư bị từ chối, không rò luồng
            const int fd = connect_to(viz.port());
            ::send(fd, req, sizeof(req) - 1, 0);        // gửi request nhưng KHÔNG BAO GIỜ đọc (client treo)
            fds.push_back(fd);
        }
        const int silent = connect_to(viz.port());      // kết nối không gửi gì (slow-loris)
        fds.push_back(silent);
        for (int i = 0; i < 200; ++i) viz.update_state(VehicleStateSnapshot{}, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const auto t0 = std::chrono::steady_clock::now();
        viz.stop();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ms < 1500);
        CHECK(!viz.is_running());
    }                                                   // destructor chạy với client còn mở: không UAF/hang
    for (int fd : fds) ::close(fd);
}

static void test_f06_destroy_with_open_clients_and_churn() {
    // 25 vòng: vòng lẻ client đóng TRƯỚC khi viewer bị hủy, vòng chẵn viewer bị hủy (chỉ destructor, không gọi
    // stop()) trong khi client còn mở. Mỗi vòng phải kết thúc nhanh; ASan/UBSan bắt use-after-free nếu còn luồng
    // client chạy trên `this` sau destructor.
    const char req[] = "GET /stream HTTP/1.1\r\nHost: x\r\n\r\n";
    for (int round = 0; round < 25; ++round) {
        std::vector<int> fds;
        const auto t0 = std::chrono::steady_clock::now();
        {
            WebVisualizer viz(0);
            CHECK(viz.start());
            for (int i = 0; i < 3; ++i) {
                const int fd = connect_to(viz.port());
                CHECK(fd >= 0);
                ::send(fd, req, sizeof(req) - 1, 0);
                fds.push_back(fd);
            }
            viz.update_state(VehicleStateSnapshot{}, 0);
            if (round % 2) {
                for (int fd : fds) ::close(fd);
                fds.clear();
            }
        }   // destructor: shutdown + join mọi luồng client
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        CHECK(ms < 1500);
        for (int fd : fds) ::close(fd);   // client của vòng chẵn chỉ đóng SAU khi viewer đã bị hủy
    }
}

int main() {
    test_cors_and_preflight_only_on_read_endpoints();
    test_arena_endpoint();
    test_drive_is_read_only_without_handler();
    test_drive_accepts_valid_commands_same_origin();
    test_drive_rejects_bad_requests();
    test_pages_and_obstacles();
    test_sse_stream_delivers_updates();
    test_loopback_only_and_port_conflict();
    test_stop_with_open_stream_client_is_bounded();
    test_update_state_without_clients_and_restart();
    test_f06_stream_reports_validity_and_age();
    test_f06_many_and_stalled_clients_teardown();
    test_f06_destroy_with_open_clients_and_churn();
    if (failures) { std::fprintf(stderr, "test_web_visualizer: %d failure(s)\n", failures); return 1; }
    std::puts("test_web_visualizer: ALL 13 TESTS PASSED");
    return 0;
}
