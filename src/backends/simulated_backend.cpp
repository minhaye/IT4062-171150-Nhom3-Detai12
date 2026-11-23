#include "simulated_backend.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace vctl::backends {

namespace {
constexpr double PI = 3.14159265358979323846;

inline double clamp_val(double val, double min_val, double max_val) noexcept {
    if (val < min_val) return min_val;
    if (val > max_val) return max_val;
    return val;
}
} // namespace

SimulatedBackend::SimulatedBackend(SimulationConfig config) noexcept
    : config_(config),
      x_(config.arena_width / 2.0),
      y_(config.arena_height / 2.0),
      theta_(0.0),
      v_(0.0),
      delta_(0.0) {}

void SimulatedBackend::reset(double start_x, double start_y, double start_theta) noexcept {
    x_ = start_x;
    y_ = start_y;
    theta_ = normalize_angle(start_theta);
    v_ = 0.0;
    delta_ = 0.0;
    target_throttle_ = 0;
    target_steering_ = 0;
    applied_throttle_ = 0;
    applied_steering_ = 0;
    collision_fault_ = false;
    step_count_ = 0;
}

void SimulatedBackend::add_obstacle(const Obstacle& obs) {
    obstacles_.push_back(obs);
}

void SimulatedBackend::clear_obstacles() noexcept {
    obstacles_.clear();
}

void SimulatedBackend::apply_control(std::int16_t throttle, std::int16_t steering) noexcept {
    // Nếu đang trong trạng thái va chạm lỗi, từ chối nhận lệnh ga
    if (collision_fault_) {
        target_throttle_ = 0;
        target_steering_ = 0;
        return;
    }
    target_throttle_ = static_cast<std::int16_t>(clamp_val(throttle, -100, 100));
    target_steering_ = static_cast<std::int16_t>(clamp_val(steering, -100, 100));
}

void SimulatedBackend::emergency_stop() noexcept {
    target_throttle_ = 0;
    target_steering_ = 0;
    applied_throttle_ = 0;
    applied_steering_ = 0;
    v_ = 0.0;
}

void SimulatedBackend::clear_fault() noexcept {
    collision_fault_ = false;
}

double SimulatedBackend::normalize_angle(double rad) noexcept {
    while (rad > PI) rad -= 2.0 * PI;
    while (rad < -PI) rad += 2.0 * PI;
    return rad;
}

bool SimulatedBackend::check_collision(double cx, double cy, double heading) const noexcept {
    // 4 đỉnh của xe trong hệ tọa độ cục bộ (tâm tại 0,0)
    const double half_len = config_.vehicle_length / 2.0;
    const double half_wid = config_.vehicle_width / 2.0;

    const double cos_h = std::cos(heading);
    const double sin_h = std::sin(heading);

    // Tính tọa độ toàn cục của 4 đỉnh
    const std::array<std::pair<double, double>, 4> corners = {{
        {cx + half_len * cos_h - half_wid * sin_h, cy + half_len * sin_h + half_wid * cos_h},
        {cx + half_len * cos_h + half_wid * sin_h, cy + half_len * sin_h - half_wid * cos_h},
        {cx - half_len * cos_h - half_wid * sin_h, cy - half_len * sin_h + half_wid * cos_h},
        {cx - half_len * cos_h + half_wid * sin_h, cy - half_len * sin_h - half_wid * cos_h}
    }};

    // 1. Kiểm tra va chạm biên sân [0, arena_width] x [0, arena_height]
    for (const auto& pt : corners) {
        if (pt.first < 0.0 || pt.first > config_.arena_width ||
            pt.second < 0.0 || pt.second > config_.arena_height) {
            return true;
        }
    }

    // 2. Kiểm tra va chạm các chướng ngại vật chữ nhật
    for (const auto& obs : obstacles_) {
        for (const auto& pt : corners) {
            if (pt.first >= obs.min_x && pt.first <= obs.max_x &&
                pt.second >= obs.min_y && pt.second <= obs.max_y) {
                return true;
            }
        }
    }

    return false;
}

bool SimulatedBackend::step(double dt) noexcept {
    step_count_++;

    if (collision_fault_) {
        // Đã va chạm thì xe giữ nguyên vị trí dừng hẳn
        v_ = 0.0;
        applied_throttle_ = 0;
        applied_steering_ = 0;
        return false;
    }

    // Cập nhật applied throttle/steering theo target
    applied_throttle_ = target_throttle_;
    applied_steering_ = target_steering_;

    // Tính góc bẻ lái trước delta
    delta_ = (static_cast<double>(applied_steering_) / 100.0) * config_.max_steering_angle;

    // Vận tốc mong muốn tỷ lệ với throttle
    const double target_speed = (static_cast<double>(applied_throttle_) / 100.0) * config_.max_speed;

    // Cập nhật vận tốc có tính quán tính gia tốc và ma sát
    if (std::abs(target_speed) < 1e-4) {
        // Thả ga: ma sát làm chậm xe dần về 0
        if (v_ > 0.0) {
            v_ = std::max(0.0, v_ - config_.friction_decel * dt);
        } else if (v_ < 0.0) {
            v_ = std::min(0.0, v_ + config_.friction_decel * dt);
        }
    } else {
        // Nhấn ga: tiến tới target_speed với max_accel
        const double speed_diff = target_speed - v_;
        const double max_step = config_.max_accel * dt;
        if (std::abs(speed_diff) <= max_step) {
            v_ = target_speed;
        } else {
            v_ += (speed_diff > 0.0 ? max_step : -max_step);
        }
    }

    // Kinematic Bicycle Model:
    // x_dot = v * cos(theta)
    // y_dot = v * sin(theta)
    // theta_dot = (v / L) * tan(delta)
    const double theta_dot = (v_ / config_.wheelbase) * std::tan(delta_);
    const double next_theta = normalize_angle(theta_ + theta_dot * dt);
    const double next_x = x_ + v_ * std::cos(theta_) * dt;
    const double next_y = y_ + v_ * std::sin(theta_) * dt;

    // Kiểm tra va chạm ở vị trí mới
    if (check_collision(next_x, next_y, next_theta)) {
        collision_fault_ = true;
        v_ = 0.0;
        applied_throttle_ = 0;
        applied_steering_ = 0;
        return true; // Phát hiện va chạm mới!
    }

    // Nếu an toàn, cập nhật trạng thái mới
    x_ = next_x;
    y_ = next_y;
    theta_ = next_theta;

    return false;
}

VehicleStateSnapshot SimulatedBackend::get_snapshot() const noexcept {
    VehicleStateSnapshot snap;
    snap.x = x_;
    snap.y = y_;
    snap.theta = theta_;
    snap.velocity = v_;
    snap.steering_angle = delta_;
    snap.applied_throttle = applied_throttle_;
    snap.applied_steering = applied_steering_;
    snap.collision_fault = collision_fault_;
    snap.step_count = step_count_;
    return snap;
}

} // namespace vctl::backends
