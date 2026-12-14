#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace vctl::backends {

// Cấu hình vật lý và sân chạy mô phỏng
struct SimulationConfig {
    double arena_width = 20.0;       // Chiều rộng sân (m), x in [0, arena_width]
    double arena_height = 15.0;      // Chiều dài sân (m), y in [0, arena_height]
    double vehicle_length = 0.50;     // Chiều dài thân xe (m)
    double vehicle_width = 0.25;      // Chiều rộng thân xe (m)
    double wheelbase = 0.35;          // Chiều dài cơ sở L giữa 2 trục bánh xe (m)
    
    double max_speed = 3.0;           // Vận tốc cực đại (m/s) khi throttle = 100
    double max_accel = 2.0;           // Gia tốc cực đại (m/s^2)
    double friction_decel = 0.8;      // Gia tốc ma sát làm chậm xe khi thả ga (m/s^2)
    double max_steering_angle = 0.52359877559; // 30 độ tính theo radian

    // Cấu hình sân rộng cho nhiều xe (xe lớn hơn để dễ quan sát). Mặc định KHÔNG đổi:
    // chỉ dùng khi gọi tường minh, các test/demo cũ vẫn dùng SimulationConfig{}.
    static SimulationConfig open_arena_defaults(double width = 120.0, double height = 90.0) noexcept {
        SimulationConfig c;
        c.arena_width = width;
        c.arena_height = height;
        c.vehicle_length = 1.2;
        c.vehicle_width = 0.6;
        c.wheelbase = 0.85;
        return c;
    }
};

// Chướng ngại vật hình hộp chữ nhật AABB trong sân
struct Obstacle {
    double min_x = 0.0;
    double min_y = 0.0;
    double max_x = 0.0;
    double max_y = 0.0;
};

// Ảnh chụp trạng thái tức thời của xe mô phỏng
struct VehicleStateSnapshot {
    double x = 0.0;             // Tọa độ tâm xe x (m)
    double y = 0.0;             // Tọa độ tâm xe y (m)
    double theta = 0.0;         // Hướng xe (rad), 0 là hướng trục +X
    double velocity = 0.0;      // Vận tốc dài (m/s)
    double steering_angle = 0.0;// Góc bánh lái trước (rad)
    
    std::int16_t applied_throttle = 0; // Throttle thực tế [-100, 100]
    std::int16_t applied_steering = 0; // Steering thực tế [-100, 100]
    
    bool collision_fault = false;      // Đã va chạm tường / chướng ngại vật
    uint64_t step_count = 0;           // Số bước mô phỏng đã chạy
};

// Mô hình động học xe 2D (Kinematic Bicycle Model) với thuật toán SAT phát hiện va chạm
class Physics2DModel {
public:
    explicit Physics2DModel(SimulationConfig config = SimulationConfig{}) noexcept;

    // Thiết lập vị trí và hướng xuất phát của xe
    void reset(double start_x, double start_y, double start_theta) noexcept;

    // Thêm chướng ngại vật vào sân
    void add_obstacle(const Obstacle& obs);

    // Xóa toàn bộ chướng ngại vật
    void clear_obstacles() noexcept;

    // Đặt lệnh điều khiển mục tiêu từ VehicleSafety/Controller
    // throttle in [-100, 100], steering in [-100, 100]
    void apply_control(std::int16_t throttle, std::int16_t steering) noexcept;

    // Dừng khẩn cấp: ngắt ga, phanh ngay lập tức
    void emergency_stop() noexcept;

    // Tích phân bước thời gian dt (mặc định 0.05s = 50ms)
    // Trả về true nếu phát hiện va chạm mới trong bước này
    bool step(double dt = 0.05) noexcept;

    // Xóa cờ lỗi va chạm (sau khi phục hồi)
    void clear_fault() noexcept;

    // Kiểm tra cờ lỗi va chạm
    bool has_fault() const noexcept { return collision_fault_; }

    // Lấy ảnh chụp trạng thái hiện tại (dùng cho Telemetry và Visualizer)
    VehicleStateSnapshot get_snapshot() const noexcept;

    const SimulationConfig& config() const noexcept { return config_; }

    // Kiểm tra va chạm footprint xe với biên sân và vật cản (SAT collision check)
    bool check_collision(double cx, double cy, double heading) const noexcept;

private:
    // Chuẩn hóa góc theta về [-pi, pi]
    static double normalize_angle(double rad) noexcept;

    SimulationConfig config_;
    std::vector<Obstacle> obstacles_;

    double x_ = 0.0;
    double y_ = 0.0;
    double theta_ = 0.0;
    double v_ = 0.0;
    double delta_ = 0.0;

    std::int16_t target_throttle_ = 0;
    std::int16_t target_steering_ = 0;

    std::int16_t applied_throttle_ = 0;
    std::int16_t applied_steering_ = 0;

    bool collision_fault_ = false;
    uint64_t step_count_ = 0;
};

} // namespace vctl::backends
