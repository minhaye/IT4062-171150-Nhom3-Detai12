#include "web_visualizer.hpp"
#include "web_assets.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace vctl::backends {

namespace {
constexpr int MAX_CLIENTS = 8;
constexpr std::size_t MAX_HEAD_BYTES = 4096;
constexpr std::size_t MAX_BODY_BYTES = 1024;

// Giá trị header (không phân biệt hoa/thường tên header); chuỗi rỗng nếu không có.
std::string header_value(const std::string& head, const char* name) {
    std::string lower(head);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string key = std::string("\r\n") + name + ":";
    const std::size_t pos = lower.find(key);
    if (pos == std::string::npos) return {};
    std::size_t begin = pos + key.size();
    while (begin < head.size() && (head[begin] == ' ' || head[begin] == '\t')) ++begin;
    const std::size_t end = head.find("\r\n", begin);
    std::string value = head.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
    return value;
}

// Đọc request: header (tối đa MAX_HEAD_BYTES) rồi body theo Content-Length (tối đa MAX_BODY_BYTES).
bool read_request(int fd, std::string& head, std::string& body) {
    std::string data;
    char buf[1024];
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    const auto receive = [&]() -> ssize_t {
        for (;;) {
            const auto now = Clock::now();
            if (now >= deadline) return -1;
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
            pollfd input{fd, POLLIN, 0};
            const int ready = ::poll(&input, 1, static_cast<int>(left.count()));
            if (ready < 0 && errno == EINTR) continue;
            if (ready <= 0 || Clock::now() >= deadline) return -1;
            const auto n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            return n;
        }
    };
    std::size_t end = std::string::npos;
    while ((end = data.find("\r\n\r\n")) == std::string::npos) {
        if (data.size() >= MAX_HEAD_BYTES) return false;
        const ssize_t n = receive();
        if (n <= 0) return false;
        data.append(buf, static_cast<std::size_t>(n));
    }
    if (end + 4 > MAX_HEAD_BYTES) return false;
    head = data.substr(0, end + 4);
    if (!header_value(head, "transfer-encoding").empty()) return false;
    body = data.substr(end + 4);
    const std::string length_text = header_value(head, "content-length");
    std::size_t length = 0;
    if (!length_text.empty()) {
        char* stop = nullptr;
        const unsigned long long parsed = std::strtoull(length_text.c_str(), &stop, 10);
        if (stop == length_text.c_str() || *stop != '\0' || parsed > MAX_BODY_BYTES) return false;
        length = static_cast<std::size_t>(parsed);
    }
    while (body.size() < length) {
        const ssize_t n = receive();
        if (n <= 0) return false;
        body.append(buf, static_cast<std::size_t>(n));
    }
    return body.size() == length;
}

// Lấy số nguyên của khóa JSON phẳng "key": <int>. false nếu thiếu hoặc không hợp lệ.
bool json_int(const std::string& body, const char* key, int& out) {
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

// Lấy chuỗi của khóa JSON phẳng "key": "value".
bool json_string(const std::string& body, const char* key, std::string& out) {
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

// Gửi hết buffer trên socket blocking (có timeout gửi); false nếu client lỗi/đóng.
bool send_all(int fd, const char* data, std::size_t size) noexcept {
    while (size > 0) {
        const ssize_t n = ::send(fd, data, size, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        data += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

void set_io_timeout(int fd, int seconds) noexcept {
    timeval tv{};
    tv.tv_sec = seconds;
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}
} // namespace

WebVisualizer::WebVisualizer(std::uint16_t port) noexcept : port_(port) {}

WebVisualizer::~WebVisualizer() {
    stop();
}

bool WebVisualizer::start() {
    if (running_.load()) return true;

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;

    int opt = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // chỉ máy cục bộ
    addr.sin_port = htons(port_);

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        ::listen(fd, 16) < 0) {
        ::close(fd);
        return false;
    }

    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        port_ = ntohs(addr.sin_port);
    }

    server_fd_ = fd;
    running_.store(true);
    try {
        thread_ = std::make_unique<std::thread>(&WebVisualizer::server_worker, this, fd);
    } catch (...) {
        running_.store(false);
        ::close(fd);
        server_fd_ = -1;
        return false;
    }
    return true;
}

void WebVisualizer::stop() noexcept {
    if (!running_.exchange(false)) return;

    // 1) Đánh thức accept(): shutdown() trước, close() chỉ sau khi luồng accept đã join (tránh tái sử dụng fd).
    if (server_fd_ >= 0) ::shutdown(server_fd_, SHUT_RDWR);
    if (thread_ && thread_->joinable()) thread_->join();
    thread_.reset();
    if (server_fd_ >= 0) {
        ::close(server_fd_);
        server_fd_ = -1;
    }

    // 2) Luồng accept đã dừng nên clients_ không còn bị thêm/gỡ. Ngắt MỌI client đang chờ recv/send (kể cả client
    //    treo không đọc) rồi join từng luồng. fd chỉ bị shutdown dưới mutex khi còn >= 0, nên không chạm fd đã đóng.
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        for (auto& c : clients_) if (c.fd >= 0) ::shutdown(c.fd, SHUT_RDWR);
    }
    for (auto& c : clients_) if (c.thread.joinable()) c.thread.join();
    clients_.clear();
}

void WebVisualizer::run_client(ClientSlot* slot) noexcept {
    const int fd = slot->fd;                 // fd không đổi cho đến khi chính luồng này đóng nó
    try { handle_client(fd); } catch (...) { /* viewer là phụ: không bao giờ làm hỏng tiến trình */ }
    {
        std::lock_guard<std::mutex> lock(clients_mutex_);
        ::close(fd);
        slot->fd = -1;
    }
    slot->done.store(true, std::memory_order_release);
}

// Chỉ gọi từ luồng accept: join và gỡ các client đã xong.
void WebVisualizer::reap_finished_clients() noexcept {
    for (auto it = clients_.begin(); it != clients_.end();) {
        if (it->done.load(std::memory_order_acquire)) {
            if (it->thread.joinable()) it->thread.join();
            it = clients_.erase(it);
        } else {
            ++it;
        }
    }
}

void WebVisualizer::update_state(const VehicleStateSnapshot& snapshot,
                                 std::uint8_t safety_status,
                                 std::chrono::steady_clock::time_point source_time,
                                 std::uint64_t source_sequence, bool valid) noexcept {
    try {
        // Observation drops a snapshot on contention; it never waits on a viewer.
        std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return;
        state_.snap = snapshot;
        state_.safety_status = safety_status;
        state_.valid = valid;
        state_.updated = source_time;
        state_.source_sequence = source_sequence ? source_sequence : state_.source_sequence + 1;
        seq_.fetch_add(1, std::memory_order_release);
    } catch (...) {
        // Visualizer là phụ: không bao giờ làm hỏng vòng lặp xe.
    }
}

void WebVisualizer::set_observer_identity(const std::string& vehicle_id, int spawn_slot) {
    vehicle_id_ = vehicle_id;
    spawn_slot_ = spawn_slot;
    incarnation_ = std::chrono::steady_clock::now();
}

void WebVisualizer::set_obstacles(const std::vector<Obstacle>& obstacles) {
    std::string json = "[";
    char item[160];
    bool first = true;
    for (const auto& o : obstacles) {
        const int n = std::snprintf(item, sizeof(item),
            "%s{\"x0\":%.3f,\"y0\":%.3f,\"x1\":%.3f,\"y1\":%.3f}",
            first ? "" : ",", o.min_x, o.min_y, o.max_x, o.max_y);
        if (n > 0 && static_cast<std::size_t>(n) < sizeof(item)) {
            json += item;
            first = false;
        }
    }
    json += "]";
    std::lock_guard<std::mutex> lock(mutex_);
    obstacles_json_ = std::move(json);
}

void WebVisualizer::set_arena(const SimulationConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    arena_config_ = config;
}

void WebVisualizer::set_drive_handler(DriveHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    drive_handler_ = std::move(handler);
}

std::string WebVisualizer::arena_json() const {
    SimulationConfig c;
    bool drive = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        c = arena_config_;
        drive = static_cast<bool>(drive_handler_);
    }
    char out[320];
    const int n = std::snprintf(out, sizeof(out),
        "{\"width\":%.3f,\"height\":%.3f,\"vehicle_length\":%.3f,\"vehicle_width\":%.3f,"
        "\"wheelbase\":%.3f,\"max_steering\":%.5f,\"max_speed\":%.3f,\"max_accel\":%.3f,"
        "\"friction\":%.3f,\"drive\":%s}",
        c.arena_width, c.arena_height, c.vehicle_length, c.vehicle_width,
        c.wheelbase, c.max_steering_angle, c.max_speed, c.max_accel, c.friction_decel,
        drive ? "true" : "false");
    return (n > 0 && static_cast<std::size_t>(n) < sizeof(out)) ? std::string(out) : std::string("{}");
}

std::string WebVisualizer::observation_json() const {
    SharedState copy;
    std::string obstacles;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        copy = state_;
        obstacles = obstacles_json_;
    }
    const auto ns = [](auto time) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
    };
    // vehicle_id_ comes from the validated VCTL CLI identity (restricted ASCII).
    std::string json = "{\"schema\":1,\"id\":\"" + vehicle_id_ + "\",\"slot\":" +
        std::to_string(spawn_slot_) + ",\"incarnation_ns\":" + std::to_string(ns(incarnation_)) +
        ",\"sample_ns\":" + std::to_string(ns(copy.updated)) +
        ",\"seq\":" + std::to_string(copy.source_sequence) + ",\"arena\":" + arena_json() +
        ",\"obstacles\":" + obstacles + ",\"pose\":";
    if (!copy.valid) return json + "null}";
    char pose[320];
    const int n = std::snprintf(pose, sizeof(pose),
        "{\"x\":%.6f,\"y\":%.6f,\"th\":%.6f,\"v\":%.6f,\"steer\":%.6f}",
        copy.snap.x, copy.snap.y, copy.snap.theta, copy.snap.velocity, copy.snap.steering_angle);
    return json + (n > 0 && static_cast<std::size_t>(n) < sizeof(pose) ? pose : "null") + "}";
}

void WebVisualizer::send_http_response(int client_fd, const char* status,
                                       const char* content_type, const std::string& body,
                                       bool cors) {
    char head[448];
    const int n = std::snprintf(head, sizeof(head),
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-store\r\n%sConnection: close\r\n\r\n",
        status, content_type, body.size(),
        cors ? "Access-Control-Allow-Origin: *\r\n"
               "Access-Control-Allow-Methods: GET, OPTIONS\r\n"
               "Access-Control-Max-Age: 600\r\n" : "");
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(head)) return;
    if (!send_all(client_fd, head, static_cast<std::size_t>(n))) return;
    (void)send_all(client_fd, body.data(), body.size());
}

// POST /api/drive: chỉ hoạt động khi bên gọi đặt handler (demo). Luôn yêu cầu cùng origin
// (Host/Origin trỏ về chính server này) để trang web khác hoặc DNS rebinding không điều khiển
// được; không bao giờ trả header CORS cho endpoint này.
void WebVisualizer::handle_drive_post(int client_fd, const std::string& request,
                                      const std::string& body) {
    DriveHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        handler = drive_handler_;
    }
    if (!handler) {
        send_http_response(client_fd, "404 Not Found", "text/plain; charset=utf-8", "Not found\n");
        return;
    }
    const std::string port_text = std::to_string(port_);
    const std::string host = header_value(request, "host");
    if (host != "127.0.0.1:" + port_text && host != "localhost:" + port_text) {
        send_http_response(client_fd, "403 Forbidden", "text/plain; charset=utf-8", "Forbidden host\n");
        return;
    }
    const std::string origin = header_value(request, "origin");
    if (!origin.empty() && origin != "http://" + host) {
        send_http_response(client_fd, "403 Forbidden", "text/plain; charset=utf-8", "Forbidden origin\n");
        return;
    }
    if (header_value(request, "content-type").rfind("application/json", 0) != 0) {
        send_http_response(client_fd, "415 Unsupported Media Type", "text/plain; charset=utf-8",
                           "Content-Type must be application/json\n");
        return;
    }
    DriveCommand cmd;
    std::string action;
    if (!json_string(body, "action", action)) action.clear();
    if (action == "stop") {
        cmd.action = DriveCommand::Action::Stop;
    } else if (action == "unstop") {
        cmd.action = DriveCommand::Action::Unstop;
    } else if (action == "set") {
        cmd.action = DriveCommand::Action::Set;
        if (!json_int(body, "throttle", cmd.throttle) || !json_int(body, "steering", cmd.steering) ||
            cmd.throttle < -100 || cmd.throttle > 100 || cmd.steering < -100 || cmd.steering > 100) {
            send_http_response(client_fd, "400 Bad Request", "application/json",
                               "{\"ok\":false,\"error\":\"throttle/steering must be integers in [-100,100]\"}");
            return;
        }
    } else {
        send_http_response(client_fd, "400 Bad Request", "application/json",
                           "{\"ok\":false,\"error\":\"action must be set, stop or unstop\"}");
        return;
    }
    handler(cmd);
    send_http_response(client_fd, "200 OK", "application/json", "{\"ok\":true}");
}

void WebVisualizer::stream_sse(int client_fd) {
    int nodelay = 1;
    (void)::setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    static const char headers[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Cache-Control: no-cache\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: keep-alive\r\n\r\n";
    if (!send_all(client_fd, headers, sizeof(headers) - 1)) return;

    std::uint64_t last_seen_seq = 0;
    auto last_send = std::chrono::steady_clock::now();
    char buffer[384];

    while (running_.load()) {
        const std::uint64_t current_seq = seq_.load(std::memory_order_acquire);
        const auto now = std::chrono::steady_clock::now();
        const bool changed = current_seq != last_seen_seq;
        // Có dữ liệu mới thì gửi ngay; không có thì gửi lại bản cũ mỗi 500 ms để `age_ms` tăng dần (viewer thấy
        // dữ liệu cũ/đứng) thay vì im lặng. Chưa từng có dữ liệu thì chỉ gửi keepalive.
        if (changed || now - last_send > std::chrono::milliseconds(500)) {
            last_seen_seq = current_seq;
            SharedState copy;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                copy = state_;
            }
            if (copy.valid) {
                const long long age = std::chrono::duration_cast<std::chrono::milliseconds>(now - copy.updated).count();
                const int len = std::snprintf(buffer, sizeof(buffer),
                    "data: {\"x\":%.3f,\"y\":%.3f,\"th\":%.3f,\"v\":%.3f,\"steer\":%.3f,"
                    "\"th_pct\":%d,\"st_pct\":%d,\"status\":%u,\"fault\":%d,"
                    "\"valid\":1,\"age_ms\":%lld,\"seq\":%llu}\n\n",
                    copy.snap.x, copy.snap.y, copy.snap.theta, copy.snap.velocity,
                    copy.snap.steering_angle, copy.snap.applied_throttle, copy.snap.applied_steering,
                    static_cast<unsigned>(copy.safety_status), copy.snap.collision_fault ? 1 : 0,
                    age < 0 ? 0LL : age, static_cast<unsigned long long>(copy.source_sequence));
                if (len > 0 && static_cast<std::size_t>(len) < sizeof(buffer)) {
                    if (!send_all(client_fd, buffer, static_cast<std::size_t>(len))) return;
                    last_send = std::chrono::steady_clock::now();
                }
            } else {
                static const char ka[] = ": keepalive\n\n";
                if (!send_all(client_fd, ka, sizeof(ka) - 1)) return;
                last_send = std::chrono::steady_clock::now();
            }
        }
        // Kiểm tra dữ liệu mới theo chu kỳ 50 ms (20 Hz).
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

void WebVisualizer::handle_client(int client_fd) {
    set_io_timeout(client_fd, 2);

    std::string request, body;
    if (!read_request(client_fd, request, body)) return;
    const char* req = request.c_str();

    if (std::strncmp(req, "GET /stream ", 12) == 0) {
        stream_sse(client_fd);
    } else if (std::strncmp(req, "GET /observation-v1 ", 20) == 0 && !vehicle_id_.empty()) {
        const auto host = "127.0.0.1:" + std::to_string(port_);
        if (header_value(request, "host") != host || !header_value(request, "origin").empty() || !body.empty())
            send_http_response(client_fd, "403 Forbidden", "text/plain", "Forbidden\n");
        else
            send_http_response(client_fd, "200 OK", "application/json", observation_json());
    } else if (std::strncmp(req, "GET /obstacles ", 15) == 0) {
        std::string json;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            json = obstacles_json_;
        }
        send_http_response(client_fd, "200 OK", "application/json", json, true);
    } else if (std::strncmp(req, "GET /arena ", 11) == 0) {
        send_http_response(client_fd, "200 OK", "application/json", arena_json(), true);
    } else if (std::strncmp(req, "OPTIONS /stream ", 16) == 0 ||
               std::strncmp(req, "OPTIONS /obstacles ", 19) == 0 ||
               std::strncmp(req, "OPTIONS /arena ", 15) == 0) {
        // Preflight cho các endpoint chỉ-đọc. /api/drive cố ý KHÔNG có preflight/CORS.
        send_http_response(client_fd, "204 No Content", "text/plain; charset=utf-8", "", true);
    } else if (std::strncmp(req, "POST /api/drive ", 16) == 0) {
        handle_drive_post(client_fd, request, body);
    } else if (std::strncmp(req, "GET / ", 6) == 0 ||
               std::strncmp(req, "GET /index.html ", 16) == 0) {
        send_http_response(client_fd, "200 OK", "text/html; charset=utf-8", INDEX_HTML);
    } else {
        send_http_response(client_fd, "404 Not Found", "text/plain; charset=utf-8", "Not found\n");
    }
}

void WebVisualizer::server_worker(int listen_fd) {
    while (running_.load()) {
        const int client_fd = ::accept(listen_fd, nullptr, nullptr);
        reap_finished_clients();
        if (client_fd < 0) {
            if (!running_.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        if (!running_.load() || clients_.size() >= static_cast<std::size_t>(MAX_CLIENTS)) {
            ::close(client_fd);
            continue;
        }

        try {
            clients_.emplace_back();
            ClientSlot* slot = &clients_.back();     // std::list: địa chỉ ổn định
            {
                std::lock_guard<std::mutex> lock(clients_mutex_);
                slot->fd = client_fd;
            }
            try {
                slot->thread = std::thread(&WebVisualizer::run_client, this, slot);
            } catch (...) {
                {
                    std::lock_guard<std::mutex> lock(clients_mutex_);
                    ::close(client_fd);
                    slot->fd = -1;
                }
                clients_.pop_back();
            }
        } catch (...) {
            ::close(client_fd);                      // emplace_back thất bại: chưa có slot nào giữ fd này
        }
    }
}

} // namespace vctl::backends
