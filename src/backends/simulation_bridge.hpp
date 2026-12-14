#pragma once

// Cầu nối QUAN SÁT-CHỈ-ĐỌC giữa SimulatedBackend và mô hình vật lý 2D.
//
// Backend logic (src/backends/simulated_backend.*) vẫn là nguồn sự thật duy nhất về
// setpoint đã được chấp nhận và SAFE. Cầu nối này chỉ ĐỌC Snapshot của backend rồi
// chạy Physics2DModel để có vị trí/hướng/vận tốc cho Visualizer. Nó:
//   - KHÔNG gọi submit_control/request_safe và không sửa interface backend,
//   - KHÔNG đưa va chạm ngược lại thành BackendFault (chỉ hiển thị trên Visualizer),
//   - KHÔNG phát telemetry hay thay đổi VehicleSafety.
// Gia tốc/vận tốc mô phỏng là của mô hình vật lý, không phải đo đạc thật.

#include "backends/physics_2d_model.hpp"
#include "backends/vehicle_hardware_interface.hpp"

#include <cstddef>
#include <utility>
#include <vector>

namespace vctl::backends {

struct SimulationScenario {
    double start_x = 3.0;
    double start_y = 7.5;
    double start_theta = 0.0;
    std::vector<Obstacle> obstacles;

    // Sân mặc định cho demo: hai vật cản, một cái nằm thẳng hướng xuất phát.
    static SimulationScenario default_arena() {
        SimulationScenario s;
        s.obstacles.push_back({12.0, 6.0, 13.0, 9.0});
        s.obstacles.push_back({5.0, 2.0, 7.0, 3.0});
        return s;
    }

    // Sân rộng không vật cản cho nhiều xe. Lưới 4x4 (tối đa 16 xe), cách nhau 8 m, đặt
    // quanh tâm sân, hướng +X. spawn_index được lấy theo modulo 16 (bên gọi nên kiểm tra
    // phạm vi trước). Sân phải đủ rộng chứa lưới: tối thiểu OPEN_ARENA_MIN_SIZE mỗi chiều.
    static constexpr std::size_t OPEN_ARENA_SPAWN_SLOTS = 16;
    static constexpr std::size_t OPEN_ARENA_GRID_COLUMNS = 4;
    static constexpr double OPEN_ARENA_SPAWN_SPACING = 8.0;
    static constexpr double OPEN_ARENA_MIN_SIZE = 40.0;

    static SimulationScenario open_arena(std::size_t spawn_index,
                                         double width = 120.0, double height = 90.0) {
        const std::size_t slot = spawn_index % OPEN_ARENA_SPAWN_SLOTS;
        const double col = static_cast<double>(slot % OPEN_ARENA_GRID_COLUMNS);
        const double row = static_cast<double>(slot / OPEN_ARENA_GRID_COLUMNS);
        const double half_span = OPEN_ARENA_SPAWN_SPACING * 1.5; // (4 - 1) / 2 khoảng cách
        SimulationScenario s;
        s.start_x = width / 2.0 - half_span + col * OPEN_ARENA_SPAWN_SPACING;
        s.start_y = height / 2.0 - half_span + row * OPEN_ARENA_SPAWN_SPACING;
        s.start_theta = 0.0;
        return s; // không có vật cản
    }
};

class SimulationBridge {
public:
    static constexpr double STEP_SECONDS = 0.05;   // bước tích phân cố định 50 ms
    static constexpr int MAX_STEPS_PER_CALL = 5;   // chặn thời gian xử lý mỗi lần gọi

    explicit SimulationBridge(SimulationScenario scenario = SimulationScenario::default_arena(),
                              SimulationConfig config = SimulationConfig{})
        : scenario_(std::move(scenario)), model_(config) {
        model_.reset(scenario_.start_x, scenario_.start_y, scenario_.start_theta);
        for (const auto& o : scenario_.obstacles) model_.add_obstacle(o);
        latest_ = model_.get_snapshot();
    }

    // Tiến mô phỏng theo thời gian thực đã trôi qua. Thời gian xử lý bị chặn:
    // tối đa MAX_STEPS_PER_CALL bước, phần dư bị bỏ (không "đuổi kịp" vô hạn).
    // SAFE / chưa sẵn sàng / lỗi backend => phanh ngay (vận tốc về 0).
    // Va chạm chỉ được xóa (đưa xe về điểm xuất phát) khi backend vào một SAFE fence mới.
    const VehicleStateSnapshot& advance(const backend::Snapshot& backend_state,
                                        double elapsed_seconds) noexcept {
        const bool safe = backend_state.safe_pending || backend_state.faulted ||
                          !backend_state.ready;
        if (safe && !previous_safe_ && model_.has_fault()) {
            model_.reset(scenario_.start_x, scenario_.start_y, scenario_.start_theta);
            accumulator_ = 0.0;
        }
        previous_safe_ = safe;

        if (elapsed_seconds > 0.0) accumulator_ += elapsed_seconds;
        const double cap = STEP_SECONDS * MAX_STEPS_PER_CALL;
        if (accumulator_ > cap) accumulator_ = cap;

        while (accumulator_ >= STEP_SECONDS) {
            if (safe) model_.emergency_stop();
            else model_.apply_control(backend_state.throttle, backend_state.steering);
            model_.step(STEP_SECONDS);
            accumulator_ -= STEP_SECONDS;
        }
        latest_ = model_.get_snapshot();
        return latest_;
    }

    const VehicleStateSnapshot& snapshot() const noexcept { return latest_; }
    const std::vector<Obstacle>& obstacles() const noexcept { return scenario_.obstacles; }

private:
    SimulationScenario scenario_;
    Physics2DModel model_;
    VehicleStateSnapshot latest_{};
    double accumulator_ = 0.0;
    bool previous_safe_ = true;
};

} // namespace vctl::backends
