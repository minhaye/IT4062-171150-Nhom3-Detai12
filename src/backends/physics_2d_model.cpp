#include "physics_2d_model.hpp"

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

// Kiểm tra xem 2 đoạn [min1, max1] và [min2, max2] có giao nhau không
inline bool intervals_overlap(double min1, double max1, double min2, double max2) noexcept {
    return !(max1 < min2 || max2 < min1);
}

// Chiếu tập điểm lên một trục vector chuẩn hóa và tìm [min, max]
template <std::size_t N>
inline void project_points(const std::array<std::pair<double, double>, N>& pts,
                           double axis_x, double axis_y,
                           double& out_min, double& out_max) noexcept {
    out_min = out_max = pts[0].first * axis_x + pts[0].second * axis_y;
    for (std::size_t i = 1; i < N; ++i) {
        double proj = pts[i].first * axis_x + pts[i].second * axis_y;
        if (proj < out_min) out_min = proj;
        if (proj > out_max) out_max = proj;
    }
}

} // namespace

Physics2DModel::Physics2DModel(SimulationConfig config) noexcept
    : config_(config),
      x_(config.arena_width / 2.0),
      y_(config.arena_height / 2.0),
      theta_(0.0),
      v_(0.0),
      delta_(0.0) {}

void Physics2DModel::reset(double start_x, double start_y, double start_theta) noexcept {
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

void Physics2DModel::add_obstacle(const Obstacle& obs) {
    obstacles_.push_back(obs);
}

void Physics2DModel::clear_obstacles() noexcept {
    obstacles_.clear();
}

void Physics2DModel::apply_control(std::int16_t throttle, std::int16_t steering) noexcept {
    if (collision_fault_) {
        target_throttle_ = 0;
        target_steering_ = 0;
        return;
    }
    target_throttle_ = static_cast<std::int16_t>(clamp_val(throttle, -100, 100));
    target_steering_ = static_cast<std::int16_t>(clamp_val(steering, -100, 100));
    applied_throttle_ = target_throttle_;
    applied_steering_ = target_steering_;
}

void Physics2DModel::emergency_stop() noexcept {
    target_throttle_ = 0;
    target_steering_ = 0;
    applied_throttle_ = 0;
    applied_steering_ = 0;
    v_ = 0.0;
}

void Physics2DModel::clear_fault() noexcept {
    collision_fault_ = false;
}

double Physics2DModel::normalize_angle(double rad) noexcept {
    while (rad > PI) rad -= 2.0 * PI;
    while (rad < -PI) rad += 2.0 * PI;
    return rad;
}

bool Physics2DModel::check_collision(double cx, double cy, double heading) const noexcept {
    const double half_len = config_.vehicle_length / 2.0;
    const double half_wid = config_.vehicle_width / 2.0;

    const double cos_h = std::cos(heading);
    const double sin_h = std::sin(heading);

    // 4 đỉnh của xe OBB trong hệ tọa độ toàn cục
    const std::array<std::pair<double, double>, 4> car_corners = {{
        {cx + half_len * cos_h - half_wid * sin_h, cy + half_len * sin_h + half_wid * cos_h},
        {cx + half_len * cos_h + half_wid * sin_h, cy + half_len * sin_h - half_wid * cos_h},
        {cx - half_len * cos_h + half_wid * sin_h, cy - half_len * sin_h - half_wid * cos_h},
        {cx - half_len * cos_h - half_wid * sin_h, cy - half_len * sin_h + half_wid * cos_h}
    }};

    // 1. Kiểm tra va chạm biên sân [0, arena_width] x [0, arena_height]
    for (const auto& pt : car_corners) {
        if (pt.first < 0.0 || pt.first > config_.arena_width ||
            pt.second < 0.0 || pt.second > config_.arena_height) {
            return true;
        }
    }

    // 2. Kiểm tra va chạm chướng ngại vật bằng thuật toán Separating Axis Theorem (SAT)
    // Khắc phục triệt để lỗi bỏ sót vật cản nằm lọt thỏm trong footprint xe (containment)
    // Trục pháp tuyến dọc thân xe và ngang thân xe:
    const double axis1_x = cos_h;
    const double axis1_y = sin_h;
    const double axis2_x = -sin_h;
    const double axis2_y = cos_h;

    for (const auto& obs : obstacles_) {
        // 4 đỉnh của vật cản AABB
        const std::array<std::pair<double, double>, 4> obs_corners = {{
            {obs.min_x, obs.min_y},
            {obs.max_x, obs.min_y},
            {obs.max_x, obs.max_y},
            {obs.min_x, obs.max_y}
        }};

        // Trục 1: Trục X toàn cục (1, 0)
        double car_min_x, car_max_x;
        project_points(car_corners, 1.0, 0.0, car_min_x, car_max_x);
        if (!intervals_overlap(car_min_x, car_max_x, obs.min_x, obs.max_x)) {
            continue; // Tách rời trên trục X -> không va chạm với obs này
        }

        // Trục 2: Trục Y toàn cục (0, 1)
        double car_min_y, car_max_y;
        project_points(car_corners, 0.0, 1.0, car_min_y, car_max_y);
        if (!intervals_overlap(car_min_y, car_max_y, obs.min_y, obs.max_y)) {
            continue; // Tách rời trên trục Y -> không va chạm
        }

        // Trục 3: Trục dọc xe (axis1_x, axis1_y)
        double car_min_a1, car_max_a1;
        project_points(car_corners, axis1_x, axis1_y, car_min_a1, car_max_a1);
        double obs_min_a1, obs_max_a1;
        project_points(obs_corners, axis1_x, axis1_y, obs_min_a1, obs_max_a1);
        if (!intervals_overlap(car_min_a1, car_max_a1, obs_min_a1, obs_max_a1)) {
            continue; // Tách rời trên trục dọc xe
        }

        // Trục 4: Trục ngang xe (axis2_x, axis2_y)
        double car_min_a2, car_max_a2;
        project_points(car_corners, axis2_x, axis2_y, car_min_a2, car_max_a2);
        double obs_min_a2, obs_max_a2;
        project_points(obs_corners, axis2_x, axis2_y, obs_min_a2, obs_max_a2);
        if (!intervals_overlap(car_min_a2, car_max_a2, obs_min_a2, obs_max_a2)) {
            continue; // Tách rời trên trục ngang xe
        }

        // Nếu cả 4 trục đều giao nhau (overlap) -> Chắc chắn va chạm (kể cả containment)!
        return true;
    }

    return false;
}

bool Physics2DModel::step(double dt) noexcept {
    step_count_++;

    if (collision_fault_) {
        v_ = 0.0;
        applied_throttle_ = 0;
        applied_steering_ = 0;
        return false;
    }

    applied_throttle_ = target_throttle_;
    applied_steering_ = target_steering_;

    delta_ = (static_cast<double>(applied_steering_) / 100.0) * config_.max_steering_angle;

    const double target_speed = (static_cast<double>(applied_throttle_) / 100.0) * config_.max_speed;

    if (std::abs(target_speed) < 1e-4) {
        if (v_ > 0.0) {
            v_ = std::max(0.0, v_ - config_.friction_decel * dt);
        } else if (v_ < 0.0) {
            v_ = std::min(0.0, v_ + config_.friction_decel * dt);
        }
    } else {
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

    if (check_collision(next_x, next_y, next_theta)) {
        collision_fault_ = true;
        v_ = 0.0;
        applied_throttle_ = 0;
        applied_steering_ = 0;
        return true;
    }

    x_ = next_x;
    y_ = next_y;
    theta_ = next_theta;

    return false;
}

VehicleStateSnapshot Physics2DModel::get_snapshot() const noexcept {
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
