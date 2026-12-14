#pragma once

#include "physics_2d_model.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vctl::backends {

// Lệnh lái nhận từ trình duyệt (chỉ dùng cho demo độc lập, xem set_drive_handler).
struct DriveCommand {
    enum class Action { Set, Stop, Unstop };
    Action action = Action::Stop;
    int throttle = 0;   // [-100, 100], chỉ có nghĩa với Action::Set
    int steering = 0;   // [-100, 100], chỉ có nghĩa với Action::Set
};
using DriveHandler = std::function<void(const DriveCommand&)>;

// HTTP/SSE Web Server siêu nhẹ cho Visualizer Canvas.
// MẶC ĐỊNH CHỈ ĐỌC: không có đường nào gửi lệnh về xe (POST /api/drive trả 404).
// Chỉ khi bên gọi đặt set_drive_handler() (demo độc lập) thì mới nhận lệnh lái, và chỉ từ
// request cùng origin (kiểm tra Host/Origin). Chạy hoàn toàn trên thread riêng; lỗi hoặc
// việc đóng trình duyệt không ảnh hưởng vòng lặp xe hay kết nối TCP.
// Chỉ lắng nghe trên loopback (127.0.0.1), không mở ra mạng ngoài.
// Các endpoint chỉ-đọc (/stream, /obstacles, /arena) trả CORS `*` để dashboard nhiều xe
// ở origin khác đọc được; endpoint ghi lệnh KHÔNG bao giờ trả CORS.
class WebVisualizer {
public:
    // port = 0: hệ điều hành tự cấp cổng (dùng cho test); xem port() sau start().
    explicit WebVisualizer(std::uint16_t port = 8080) noexcept;
    ~WebVisualizer();

    WebVisualizer(const WebVisualizer&) = delete;
    WebVisualizer& operator=(const WebVisualizer&) = delete;

    // Khởi động HTTP/SSE server trên background thread. false nếu không bind được.
    bool start();

    // Dừng server: shutdown socket của MỌI client rồi join luồng accept và từng luồng client (không detach).
    void stop() noexcept;

    // Cập nhật snapshot mới nhất. Khóa mutex rất ngắn, không I/O, không chặn xe.
    // safety_status: 0 = SAFE, 1 = ARMED, 2 = CONTROLLED.
    void update_state(const VehicleStateSnapshot& snapshot, std::uint8_t safety_status,
                      std::chrono::steady_clock::time_point source_time = std::chrono::steady_clock::now(),
                      std::uint64_t source_sequence = 0, bool valid = true) noexcept;

    // Optional Agent-only metadata. Set once before start(); the sandbox never sets it.
    void set_observer_identity(const std::string& vehicle_id, int spawn_slot);

    // Đặt danh sách chướng ngại vật phục vụ cho GET /obstacles (gọi trước hoặc sau start()).
    void set_obstacles(const std::vector<Obstacle>& obstacles);

    // Kích thước sân và xe cho GET /arena (mặc định SimulationConfig{}: 20 x 15 m).
    void set_arena(const SimulationConfig& config);

    // Bật nhận lệnh lái qua POST /api/drive. Gọi TRƯỚC start(). Handler chạy trên thread
    // của client HTTP nên phải thread-safe và không chặn. Không đặt = hoàn toàn chỉ-đọc.
    void set_drive_handler(DriveHandler handler);

    // Cổng thực sự đang lắng nghe (khác cổng yêu cầu nếu truyền 0).
    std::uint16_t port() const noexcept { return port_; }
    bool is_running() const noexcept { return running_.load(); }

private:
    struct SharedState {
        VehicleStateSnapshot snap;
        std::uint8_t safety_status = 0;
        bool valid = false;                                  // false cho đến lần update_state đầu tiên
        std::chrono::steady_clock::time_point updated{};     // để SSE báo tuổi của dữ liệu
        std::uint64_t source_sequence = 0;
    };

    // Mỗi client có luồng riêng được THEO DÕI (không detach): stop() shutdown socket rồi join, nên không có luồng
    // nào còn chạy trên `this` sau khi đối tượng bị hủy, và mọi fd đều được đóng đúng một lần bởi chính luồng đó.
    struct ClientSlot {
        std::thread thread;
        int fd = -1;                                         // -1 sau khi luồng đã đóng; chỉ đổi dưới clients_mutex_
        std::atomic<bool> done{false};
    };

    void server_worker(int listen_fd);
    void handle_client(int client_fd);
    void send_http_response(int client_fd, const char* status, const char* content_type,
                            const std::string& body, bool cors = false);
    void handle_drive_post(int client_fd, const std::string& request, const std::string& body);
    std::string arena_json() const;
    std::string observation_json() const;
    void stream_sse(int client_fd);

    std::uint16_t port_;
    std::atomic<bool> running_{false};
    std::unique_ptr<std::thread> thread_;
    int server_fd_{-1};
    std::mutex clients_mutex_;
    std::list<ClientSlot> clients_;                          // chỉ luồng accept thêm/gỡ; stop() chỉ shutdown rồi join
    void reap_finished_clients() noexcept;
    void run_client(ClientSlot* slot) noexcept;

    // Dữ liệu chia sẻ giữa thread xe (ghi) và thread web (đọc), bảo vệ bằng mutex.
    // seq_ tăng sau mỗi lần ghi để reader biết có dữ liệu mới.
    mutable std::mutex mutex_;
    SharedState state_;
    SimulationConfig arena_config_;
    DriveHandler drive_handler_;
    std::string obstacles_json_ = "[]";
    std::string vehicle_id_;
    int spawn_slot_ = -1;
    std::chrono::steady_clock::time_point incarnation_{};
    std::atomic<std::uint64_t> seq_{0};
};

} // namespace vctl::backends
