#pragma once

#include "simulated_backend.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace vctl::backends {

// HTTP/SSE Web Server siêu nhẹ cho Visualizer Canvas
// Chạy hoàn toàn trên thread riêng biệt, không chặn vòng lặp xe và TCP.
class WebVisualizer {
public:
    explicit WebVisualizer(std::uint16_t port = 8080) noexcept;
    ~WebVisualizer();

    // Khởi động HTTP/SSE server trên background thread
    bool start();

    // Dừng Web server
    void stop() noexcept;

    // Cập nhật snapshot mới nhất từ SimulatedBackend (Lock-free atomic update)
    void update_state(const VehicleStateSnapshot& snapshot, std::uint8_t safety_status) noexcept;

    std::uint16_t port() const noexcept { return port_; }
    bool is_running() const noexcept { return running_.load(); }

private:
    void server_worker();
    void handle_client(int client_fd);
    void send_http_response(int client_fd, const std::string& content_type, const std::string& body);
    void stream_sse(int client_fd);

    std::uint16_t port_;
    std::atomic<bool> running_{false};
    std::unique_ptr<std::thread> thread_;
    int server_fd_{-1};

    // Snapshot dữ liệu chia sẻ giữa 2 thread
    struct SharedState {
        VehicleStateSnapshot snap;
        std::uint8_t safety_status = 0;
        std::uint64_t update_time_ms = 0;
    };

    // Dùng double-buffering hoặc atomic pointer để đọc/ghi lock-free an toàn
    alignas(64) std::atomic<uint64_t> seq_{0};
    SharedState buffers_[2];
};

} // namespace vctl::backends
