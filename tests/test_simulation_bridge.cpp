// Các bài kiểm thử xác định cho SimulationBridge: chỉ quan sát, có giới hạn bước, không dùng socket/luồng.
// Snapshot của backend là giá trị dựng thủ công; đây KHÔNG phải SimulatedBackend production.
#include "backends/simulated_backend.hpp"
#include "backends/simulation_bridge.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace vctl::backends;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static vctl::backend::Snapshot controlled(std::int16_t throttle, std::int16_t steering) {
    vctl::backend::Snapshot s;
    s.ready = true; s.faulted = false; s.applied_known = true; s.safe_pending = false;
    s.throttle = throttle; s.steering = steering;
    return s;
}

static vctl::backend::Snapshot safe_state() {
    vctl::backend::Snapshot s; // mặc định: chưa sẵn sàng, safe_pending = true
    return s;
}

static void test_safe_means_no_motion() {
    SimulationBridge bridge;
    const auto start = bridge.snapshot();
    for (int i = 0; i < 40; ++i) bridge.advance(safe_state(), 0.05);
    const auto& now = bridge.snapshot();
    CHECK(now.x == start.x && now.y == start.y);
    CHECK(now.velocity == 0.0);
    CHECK(!now.collision_fault);
}

static void test_accepted_setpoint_moves_vehicle() {
    SimulationBridge bridge;
    const double x0 = bridge.snapshot().x;
    for (int i = 0; i < 20; ++i) bridge.advance(controlled(50, 0), 0.05);
    const auto& s = bridge.snapshot();
    CHECK(s.x > x0 + 0.5);
    CHECK(std::fabs(s.y - 7.5) < 1e-6);
    CHECK(s.velocity > 0.5);
    CHECK(s.applied_throttle == 50);
}

static void test_fixed_step_accumulator() {
    SimulationBridge bridge;
    bridge.advance(controlled(50, 0), 0.02);
    CHECK(bridge.snapshot().step_count == 0);      // 20 ms: chưa đủ một bước
    bridge.advance(controlled(50, 0), 0.02);
    CHECK(bridge.snapshot().step_count == 0);      // 40 ms
    bridge.advance(controlled(50, 0), 0.02);
    CHECK(bridge.snapshot().step_count == 1);      // 60 ms: đúng một bước
    bridge.advance(controlled(50, 0), -1.0);       // thời gian âm bị bỏ qua
    CHECK(bridge.snapshot().step_count == 1);
}

static void test_bounded_catch_up() {
    SimulationBridge bridge;
    bridge.advance(controlled(50, 0), 10.0);       // 10 s trôi qua trong một lần gọi
    CHECK(bridge.snapshot().step_count == SimulationBridge::MAX_STEPS_PER_CALL);
}

static void test_safe_brakes_immediately() {
    SimulationBridge bridge;
    for (int i = 0; i < 20; ++i) bridge.advance(controlled(100, 0), 0.05);
    CHECK(bridge.snapshot().velocity > 1.0);
    bridge.advance(safe_state(), 0.05);
    CHECK(bridge.snapshot().velocity == 0.0);
    CHECK(bridge.snapshot().applied_throttle == 0);
}

static void test_collision_latches_then_safe_fence_resets() {
    SimulationBridge bridge;
    bool faulted = false;
    for (int i = 0; i < 400 && !faulted; ++i) {
        faulted = bridge.advance(controlled(100, 0), 0.05).collision_fault;
    }
    CHECK(faulted);                                 // đâm vào vật cản ở x = 12
    const double x_hit = bridge.snapshot().x;
    CHECK(x_hit < 12.0);
    for (int i = 0; i < 10; ++i) bridge.advance(controlled(100, 0), 0.05);
    CHECK(bridge.snapshot().x == x_hit);            // khóa lỗi: không tiến thêm
    CHECK(bridge.snapshot().collision_fault);
    CHECK(bridge.snapshot().velocity == 0.0);

    bridge.advance(safe_state(), 0.05);             // SAFE fence mới (vd. operator STOP)
    const auto& after = bridge.snapshot();
    CHECK(!after.collision_fault);
    CHECK(std::fabs(after.x - 3.0) < 1e-9 && std::fabs(after.y - 7.5) < 1e-9);
}

static void test_collision_does_not_touch_backend_state() {
    // Cầu nối chỉ nhận const Snapshot&: không có đường ghi ngược về backend.
    SimulationBridge bridge;
    const auto before = controlled(100, 0);
    for (int i = 0; i < 400; ++i) bridge.advance(before, 0.05);
    CHECK(before.ready && !before.faulted && before.throttle == 100);
}

// SimulatedBackend production thật được điều khiển qua đúng interface, và cầu nối chỉ quan sát.
// Chứng minh trạng thái thật của backend (Accepted / SAFE) mới là thứ cho xe chạy hoặc phanh.
static void test_real_simulated_backend_drives_bridge() {
    using namespace vctl::backend;
    SimulatedBackend backend;
    SimulationBridge bridge;
    auto now = Clock::now();
    auto drain = [&] { while (backend.take_event()) {} };

    backend.initialize(now);
    backend.request_safe({1, SafeCause::Startup}, now);
    backend.service(now); drain();
    CHECK(backend.snapshot().ready && !backend.snapshot().safe_pending);

    bridge.advance(backend.snapshot(), 0.05);
    CHECK(bridge.snapshot().velocity == 0.0);          // Ready nhưng chưa có setpoint: đứng yên

    Command command;
    command.sequence = 1; command.throttle = 80; command.steering = 0; command.epoch = 1;
    CHECK(backend.submit_control(command, now) == SubmitResult::Queued);
    bridge.advance(backend.snapshot(), 0.05);
    CHECK(bridge.snapshot().velocity == 0.0);          // Queued chưa phải Accepted: chưa chạy
    backend.service(now); drain();
    CHECK(backend.snapshot().throttle == 80);
    for (int i = 0; i < 10; ++i) bridge.advance(backend.snapshot(), 0.05);
    // 10 bước x (max_accel 2.0 * 0.05 s) = 1.0 m/s về lý thuyết; dùng ngưỡng có dung sai
    // vì tổng dấu phẩy động ra 0.99999999999999989, không thỏa "> 1.0".
    CHECK(bridge.snapshot().velocity > 0.99);
    CHECK(bridge.snapshot().x > 3.2);

    backend.request_safe({2, SafeCause::Stop}, now);    // STOP: trung hòa logic ngay lập tức
    CHECK(backend.snapshot().throttle == 0 && backend.snapshot().safe_pending);
    bridge.advance(backend.snapshot(), 0.05);
    CHECK(bridge.snapshot().velocity == 0.0);
    const double stopped_x = bridge.snapshot().x;
    for (int i = 0; i < 10; ++i) bridge.advance(backend.snapshot(), 0.05);
    CHECK(bridge.snapshot().x == stopped_x);
}

// ---- Sân rộng nhiều xe (open_arena) ----

static void test_default_arena_is_unchanged() {
    const auto s = SimulationScenario::default_arena();
    CHECK(s.start_x == 3.0 && s.start_y == 7.5 && s.start_theta == 0.0);
    CHECK(s.obstacles.size() == 2);
    const SimulationConfig c;
    CHECK(c.arena_width == 20.0 && c.arena_height == 15.0);
    CHECK(c.vehicle_length == 0.50 && c.vehicle_width == 0.25 && c.wheelbase == 0.35);
    SimulationBridge bridge; // mặc định vẫn là sân cũ
    CHECK(bridge.snapshot().x == 3.0 && bridge.obstacles().size() == 2);
}

static void test_open_arena_16_spawns_do_not_overlap() {
    const auto config = SimulationConfig::open_arena_defaults();
    CHECK(config.arena_width == 120.0 && config.arena_height == 90.0);
    CHECK(config.vehicle_length == 1.2 && config.vehicle_width == 0.6 && config.wheelbase == 0.85);

    Physics2DModel model(config);
    std::vector<SimulationScenario> spawns;
    for (std::size_t i = 0; i < 16; ++i) {
        spawns.push_back(SimulationScenario::open_arena(i));
        const auto& s = spawns.back();
        CHECK(s.obstacles.empty());
        CHECK(s.start_theta == 0.0);
        CHECK(!model.check_collision(s.start_x, s.start_y, s.start_theta)); // trong sân, không đè tường
    }
    // Khoảng cách tâm tối thiểu >= khoảng cách lưới (8 m) và lớn hơn đường chéo thân xe (~1.34 m).
    const double diagonal = std::hypot(config.vehicle_length, config.vehicle_width);
    for (std::size_t a = 0; a < spawns.size(); ++a) {
        for (std::size_t b = a + 1; b < spawns.size(); ++b) {
            const double d = std::hypot(spawns[a].start_x - spawns[b].start_x,
                                        spawns[a].start_y - spawns[b].start_y);
            CHECK(d >= SimulationScenario::OPEN_ARENA_SPAWN_SPACING - 1e-9);
            CHECK(d > diagonal);
        }
    }
    // Lưới đặt quanh tâm sân: xe đầu (48, 33), xe cuối (72, 57).
    CHECK(std::fabs(spawns[0].start_x - 48.0) < 1e-9 && std::fabs(spawns[0].start_y - 33.0) < 1e-9);
    CHECK(std::fabs(spawns[15].start_x - 72.0) < 1e-9 && std::fabs(spawns[15].start_y - 57.0) < 1e-9);
    // Index ngoài phạm vi quay vòng về cùng ô (bên gọi phải tự kiểm tra phạm vi).
    CHECK(SimulationScenario::open_arena(16).start_x == spawns[0].start_x);
    CHECK(SimulationScenario::open_arena(17).start_y == spawns[1].start_y);
}

static void test_open_arena_minimum_size_still_fits_grid() {
    const double size = SimulationScenario::OPEN_ARENA_MIN_SIZE;
    const auto config = SimulationConfig::open_arena_defaults(size, size);
    Physics2DModel model(config);
    for (std::size_t i = 0; i < 16; ++i) {
        const auto s = SimulationScenario::open_arena(i, size, size);
        CHECK(!model.check_collision(s.start_x, s.start_y, s.start_theta));
    }
}

static void test_open_arena_bridge_drives_and_hits_wall() {
    SimulationBridge bridge(SimulationScenario::open_arena(15),
                            SimulationConfig::open_arena_defaults());
    CHECK(bridge.obstacles().empty());
    const double x0 = bridge.snapshot().x;
    const auto go = controlled(100, 0);
    for (int i = 0; i < 100; ++i) bridge.advance(go, 0.05);   // 5 s: chạy thẳng, chưa chạm tường
    CHECK(bridge.snapshot().x > x0 + 5.0);
    CHECK(!bridge.snapshot().collision_fault);
    for (int i = 0; i < 600; ++i) bridge.advance(go, 0.05);   // thêm 30 s: phải chạm tường x = 120
    CHECK(bridge.snapshot().collision_fault);
    CHECK(bridge.snapshot().x < 120.0);                        // dừng trước tường, không xuyên
}

int main() {
    test_default_arena_is_unchanged();
    test_open_arena_16_spawns_do_not_overlap();
    test_open_arena_minimum_size_still_fits_grid();
    test_open_arena_bridge_drives_and_hits_wall();
    test_real_simulated_backend_drives_bridge();
    test_safe_means_no_motion();
    test_accepted_setpoint_moves_vehicle();
    test_fixed_step_accumulator();
    test_bounded_catch_up();
    test_safe_brakes_immediately();
    test_collision_latches_then_safe_fence_resets();
    test_collision_does_not_touch_backend_state();
    if (failures) { std::fprintf(stderr, "test_simulation_bridge: %d failure(s)\n", failures); return 1; }
    std::puts("test_simulation_bridge: ALL 12 TESTS PASSED");
    return 0;
}
