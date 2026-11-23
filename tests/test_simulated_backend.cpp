#include "src/backends/simulated_backend.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace vctl::backends;

static void test_straight_movement() {
    std::cout << "[Test 1] Straight movement forward & backward..." << std::endl;
    SimulatedBackend backend;
    backend.reset(10.0, 10.0, 0.0); // Bắt đầu ở giữa sân (20x15), hướng trục +X

    // Nhấn ga 100%, không lái
    backend.apply_control(100, 0);

    // Chạy 20 bước (1 giây)
    for (int i = 0; i < 20; ++i) {
        bool collision = backend.step(0.05);
        assert(!collision);
    }

    auto snap = backend.get_snapshot();
    assert(snap.x > 10.0); // Xe phải tiến về phía trước (x tăng)
    assert(std::abs(snap.y - 10.0) < 1e-5); // y không đổi vì đi thẳng
    assert(snap.velocity > 0.0);
    assert(!snap.collision_fault);
    std::cout << "  -> PASS: x=" << snap.x << ", y=" << snap.y << ", v=" << snap.velocity << std::endl;
}

static void test_turning_behavior() {
    std::cout << "[Test 2] Turning with Kinematic Bicycle Model..." << std::endl;
    SimulatedBackend backend;
    backend.reset(10.0, 10.0, 0.0); // Hướng theta = 0

    // Nhấn ga 50%, bẻ lái trái 100%
    backend.apply_control(50, 100);

    for (int i = 0; i < 20; ++i) {
        backend.step(0.05);
    }

    auto snap = backend.get_snapshot();
    assert(snap.theta > 0.0); // Bẻ lái trái thì theta phải tăng dần (ngược chiều kim đồng hồ)
    assert(snap.y > 10.0);     // Xe phải quẹo lên phía trên
    std::cout << "  -> PASS: theta=" << snap.theta << " rad (" << (snap.theta * 180.0 / 3.14159) << " deg)" << std::endl;
}

static void test_boundary_collision_detection() {
    std::cout << "[Test 3] Boundary wall collision detection & fault locking..." << std::endl;
    SimulationConfig cfg;
    cfg.arena_width = 10.0;
    cfg.arena_height = 10.0;
    SimulatedBackend backend(cfg);

    // Đặt xe sát mép tường phải: x = 9.7, hướng theta = 0 (đang chĩa thẳng vào tường x = 10)
    backend.reset(9.7, 5.0, 0.0);

    // Lao thẳng vào tường
    backend.apply_control(100, 0);

    bool collision_detected = false;
    for (int i = 0; i < 20; ++i) {
        if (backend.step(0.05)) {
            collision_detected = true;
            break;
        }
    }

    assert(collision_detected);
    assert(backend.has_fault());

    auto snap = backend.get_snapshot();
    assert(snap.collision_fault);
    assert(snap.velocity == 0.0); // Va chạm phải dừng khựng xe

    // Tiếp tục ga thêm thì xe vẫn không được di chuyển do đang fault
    backend.apply_control(100, 0);
    backend.step(0.05);
    auto snap_after = backend.get_snapshot();
    assert(snap_after.velocity == 0.0);
    assert(snap_after.x == snap.x);

    std::cout << "  -> PASS: Collision detected and safety fault locked successfully!" << std::endl;
}

static void test_obstacle_collision() {
    std::cout << "[Test 4] Obstacle collision inside arena..." << std::endl;
    SimulatedBackend backend;
    backend.reset(5.0, 5.0, 0.0); // Xe ở (5,5) hướng sang phải

    // Thêm chướng ngại vật ở đoạn x in [7.0, 8.0], y in [4.0, 6.0]
    Obstacle obs;
    obs.min_x = 7.0; obs.max_x = 8.0;
    obs.min_y = 4.0; obs.max_y = 6.0;
    backend.add_obstacle(obs);

    backend.apply_control(100, 0);

    bool collision = false;
    for (int i = 0; i < 30; ++i) {
        if (backend.step(0.05)) {
            collision = true;
            break;
        }
    }

    assert(collision);
    assert(backend.has_fault());
    std::cout << "  -> PASS: Obstacle collision successfully detected!" << std::endl;
}

int main() {
    std::cout << "=== RUNNING SIMULATED BACKEND TESTS ===" << std::endl;
    test_straight_movement();
    test_turning_behavior();
    test_boundary_collision_detection();
    test_obstacle_collision();
    std::cout << "=== ALL SIMULATED BACKEND TESTS PASSED (4/4) ===" << std::endl;
    return 0;
}
