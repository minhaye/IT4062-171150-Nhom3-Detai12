#pragma once

// SpatialBackend — backend không gian DUY NHẤT của Agent (DEV2-FINAL-01 F01).
//
// Ghép `SimulatedBackend` (giữ NGUYÊN toàn bộ logic acceptance / SAFE fence / lỗi / HW01) với
// `Physics2DModel` (động học xe + va chạm tĩnh). Hai thành phần cùng nằm trong một đối tượng do Agent sở hữu
// và được gọi bởi đúng một luồng (luồng chủ của Agent), nên chỉ có MỘT nguồn sự thật:
//   * setpoint chỉ được áp vào vật lý SAU khi backend logic đã chấp nhận (Accepted) — không có "shadow actuator"
//     do viewer điều khiển, và không có đường nào đi vòng qua submit_control();
//   * request_safe() dừng xe NGAY (v = 0) trước khi SafeApplied có thể được xác nhận; trong mọi trạng thái
//     chưa-sẵn-sàng / SAFE chờ / lỗi, mỗi lần service() đều ép v = 0, nên SAFE đã xác nhận ⇒ pose đứng yên,
//     không có trôi/coasting sau xác nhận;
//   * va chạm đi vào đường lỗi sẵn có (`raise_fault(DeviceFault)`): neutralize, ready=false, phát Fault; telemetry
//     (lấy từ Snapshot của backend) trở về 0 ngay, không còn setpoint nào "được chấp nhận" mâu thuẫn với pose;
//   * va chạm được chốt (latch): pose đứng yên tại điểm va chạm và KHÔNG nhận setpoint nào (submit_control trả Faulted)
//     cho đến khi Agent yêu cầu một SAFE fence MỚI; chỉ lúc đó pose mới về điểm xuất phát (vẫn đứng yên). Bản thân
//     backend logic còn chốt lỗi riêng của nó (ready=false) đến Recovered như HW01 quy định.
// Không có va chạm giữa các xe và không có điều hướng: mỗi Agent chỉ mô phỏng một xe trong thế giới tĩnh.
//
// Quan sát (viewer) là TÙY CHỌN và CHỈ ĐỌC: `pose()` trả bản sao có giới hạn kèm hợp lệ/tuổi/số bước; việc viewer
// vắng mặt, chậm, khởi động lại hay đóng không ảnh hưởng chuyển động, an toàn hay telemetry vì vật lý chạy trong
// service() bất kể có viewer hay không. Gia tốc/vận tốc là của mô hình vật lý, không phải đo đạc thật.

#include "backends/physics_2d_model.hpp"
#include "backends/simulated_backend.hpp"
#include "backends/simulation_bridge.hpp"   // SimulationScenario (điểm xuất phát + vật cản tĩnh)

#include <chrono>
#include <cstdint>
#include <optional>
#include <utility>

namespace vctl::backend {

// Bản quan sát chỉ đọc, có giới hạn (một giá trị, không hàng đợi). Không đi qua giao thức VCTL.
struct PoseObservation {
    bool valid = false;                      // false cho đến lần vật lý đầu tiên chạy
    backends::VehicleStateSnapshot state{};  // x, y, theta, v, góc lái, ga/lái thực tế, cờ va chạm, số bước
    std::uint64_t sequence = 0;              // tăng sau mỗi lần cập nhật
    TimePoint updated{};                     // thời điểm backend cập nhật (đồng hồ của Agent)
};

class SpatialBackend final : public VehicleHardwareInterface {
public:
    static constexpr double STEP_SECONDS = backends::SimulationBridge::STEP_SECONDS;      // 50 ms
    static constexpr int MAX_STEPS_PER_SERVICE = backends::SimulationBridge::MAX_STEPS_PER_CALL;

    SpatialBackend(backends::SimulationScenario scenario = backends::SimulationScenario::default_arena(),
                   backends::SimulationConfig config = backends::SimulationConfig{})
        : scenario_(std::move(scenario)), model_(config) {
        reset_world();
        pose_.state = model_.get_snapshot();
    }
    SpatialBackend(const SpatialBackend&) = delete;
    SpatialBackend& operator=(const SpatialBackend&) = delete;

    void initialize(TimePoint now) noexcept override {
        logic_.initialize(now);
        last_ = now;
        started_ = true;
    }

    SubmitResult submit_control(const Command& command, TimePoint now) noexcept override {
        // Va chạm đang chốt: không chấp nhận setpoint nào (tránh "đã chấp nhận" mà vật lý không thể áp dụng).
        if (model_.has_fault()) return SubmitResult::Faulted;
        return logic_.submit_control(command, now);
    }

    void request_safe(SafeRequest request, TimePoint now) noexcept override {
        logic_.request_safe(request, now);
        model_.emergency_stop();            // v = 0 ngay, TRƯỚC khi SafeApplied có thể được phát
        if (request.request_id != 0 && request.request_id > latest_fence_) {
            latest_fence_ = request.request_id;
            if (model_.has_fault()) {       // SAFE fence MỚI sau va chạm: xóa va chạm chốt, pose về điểm xuất phát
                reset_world();
                collision_reported_ = false;
            }
        }
        if (started_) refresh_pose(now);
    }

    void service(TimePoint now) noexcept override {
        logic_.service(now);
        advance_physics(now);
    }

    std::optional<Event> take_event() noexcept override { return logic_.take_event(); }

    Snapshot snapshot() const noexcept override { return logic_.snapshot(); }

    std::optional<TimePoint> next_deadline() const noexcept override {
        auto deadline = logic_.next_deadline();
        const auto snap = model_.get_snapshot();
        const bool moving = snap.velocity != 0.0 || snap.applied_throttle != 0 || snap.applied_steering != 0;
        if (started_ && moving) {
            const auto next = last_ + std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double>(STEP_SECONDS));
            if (!deadline || next < *deadline) deadline = next;
        }
        return deadline;
    }

    void shutdown(TimePoint now) noexcept override {
        logic_.shutdown(now);
        model_.emergency_stop();
        if (started_) refresh_pose(now);
    }

    // Quan sát chỉ đọc; chỉ gọi từ luồng chủ của Agent (cùng luồng gọi service()).
    PoseObservation pose() const noexcept { return pose_; }
    const std::vector<backends::Obstacle>& obstacles() const noexcept { return scenario_.obstacles; }
    const backends::SimulationConfig& config() const noexcept { return model_.config(); }

private:
    void reset_world() noexcept {
        model_.reset(scenario_.start_x, scenario_.start_y, scenario_.start_theta);
        model_.clear_obstacles();
        for (const auto& o : scenario_.obstacles) model_.add_obstacle(o);
        accumulator_ = 0.0;
    }

    void refresh_pose(TimePoint now) noexcept {
        pose_.state = model_.get_snapshot();
        pose_.valid = true;
        pose_.updated = now;
        ++pose_.sequence;
    }

    void advance_physics(TimePoint now) noexcept {
        if (!started_) return;
        const double elapsed = std::chrono::duration<double>(now - last_).count();
        last_ = now;
        if (elapsed > 0.0) accumulator_ += elapsed;
        const double cap = STEP_SECONDS * MAX_STEPS_PER_SERVICE;     // chặn "đuổi kịp" vô hạn
        if (accumulator_ > cap) accumulator_ = cap;

        // Chỉ khi backend sẵn sàng, không SAFE chờ và không lỗi thì setpoint ĐÃ CHẤP NHẬN mới được áp vào vật lý.
        const auto snap = logic_.snapshot();
        const bool active = snap.ready && !snap.safe_pending && !snap.faulted;
        if (active) model_.apply_control(snap.throttle, snap.steering);
        else model_.emergency_stop();

        while (accumulator_ >= STEP_SECONDS) {
            if (!active) model_.emergency_stop();
            model_.step(STEP_SECONDS);
            accumulator_ -= STEP_SECONDS;
        }

        if (model_.has_fault() && !collision_reported_) {
            collision_reported_ = true;
            logic_.raise_fault(FaultCode::DeviceFault);   // đường lỗi sẵn có: neutralize + Fault + chờ SAFE fence
        }
        refresh_pose(now);
    }

    SimulatedBackend logic_;
    backends::SimulationScenario scenario_;
    backends::Physics2DModel model_;
    PoseObservation pose_{};
    TimePoint last_{};
    double accumulator_ = 0.0;
    bool started_ = false;
    bool collision_reported_ = false;
    std::uint64_t latest_fence_ = 0;
};

} // namespace vctl::backend
