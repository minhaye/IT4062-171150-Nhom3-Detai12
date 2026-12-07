#include "src/backends/physics_2d_model.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace vctl::backends;

static void test_straight_movement() {
    std::cout << "[Test 1] Straight movement forward & backward..." << std::endl;
    Physics2DModel model;
    model.reset(10.0, 10.0, 0.0);

    model.apply_control(100, 0);

    for (int i = 0; i < 20; ++i) {
        bool collision = model.step(0.05);
        assert(!collision);
    }

    auto snap = model.get_snapshot();
    assert(snap.x > 10.0);
    assert(std::abs(snap.y - 10.0) < 1e-5);
    assert(snap.velocity > 0.0);
    assert(!snap.collision_fault);
    std::cout << "  -> PASS: x=" << snap.x << ", y=" << snap.y << ", v=" << snap.velocity << std::endl;
}

static void test_turning_behavior() {
    std::cout << "[Test 2] Turning with Kinematic Bicycle Model..." << std::endl;
    Physics2DModel model;
    model.reset(10.0, 10.0, 0.0);

    model.apply_control(50, 100);

    for (int i = 0; i < 20; ++i) {
        model.step(0.05);
    }

    auto snap = model.get_snapshot();
    assert(snap.theta > 0.0);
    assert(snap.y > 10.0);
    std::cout << "  -> PASS: theta=" << snap.theta << " rad (" << (snap.theta * 180.0 / 3.14159) << " deg)" << std::endl;
}

static void test_boundary_collision_detection() {
    std::cout << "[Test 3] Boundary wall collision detection & fault locking..." << std::endl;
    SimulationConfig cfg;
    cfg.arena_width = 10.0;
    cfg.arena_height = 10.0;
    Physics2DModel model(cfg);

    model.reset(9.7, 5.0, 0.0);
    model.apply_control(100, 0);

    bool collision_detected = false;
    for (int i = 0; i < 20; ++i) {
        if (model.step(0.05)) {
            collision_detected = true;
            break;
        }
    }

    assert(collision_detected);
    assert(model.has_fault());

    auto snap = model.get_snapshot();
    assert(snap.collision_fault);
    assert(snap.velocity == 0.0);

    model.apply_control(100, 0);
    model.step(0.05);
    auto snap_after = model.get_snapshot();
    assert(snap_after.velocity == 0.0);
    assert(snap_after.x == snap.x);

    std::cout << "  -> PASS: Boundary collision detected and fault locked!" << std::endl;
}

static void test_obstacle_collision() {
    std::cout << "[Test 4] Obstacle collision inside arena..." << std::endl;
    Physics2DModel model;
    model.reset(5.0, 5.0, 0.0);

    Obstacle obs;
    obs.min_x = 7.0; obs.max_x = 8.0;
    obs.min_y = 4.0; obs.max_y = 6.0;
    model.add_obstacle(obs);

    model.apply_control(100, 0);

    bool collision = false;
    for (int i = 0; i < 30; ++i) {
        if (model.step(0.05)) {
            collision = true;
            break;
        }
    }

    assert(collision);
    assert(model.has_fault());
    std::cout << "  -> PASS: Standard obstacle collision detected!" << std::endl;
}

// D2-02 Regression Test: Kiểm tra chướng ngại vật nhỏ nằm lọt thỏm trong footprint của xe (Containment)
static void test_collision_containment_probe() {
    std::cout << "[Test 5 - D2-02 Fix] Obstacle containment probe inside vehicle footprint..." << std::endl;
    Physics2DModel model;
    // Xe kích thước 0.5m x 0.25m tại tâm (5.0, 5.0), góc heading = 0
    // Vùng xe chiếm: x in [4.75, 5.25], y in [4.875, 5.125]
    model.reset(5.0, 5.0, 0.0);

    // Đặt vật cản nhỏ 0.04m x 0.04m tại chính giữa tâm xe [4.98, 5.02] x [4.98, 5.02]
    // Hoàn toàn không chạm vào 4 góc xe!
    Obstacle small_obs;
    small_obs.min_x = 4.98; small_obs.max_x = 5.02;
    small_obs.min_y = 4.98; small_obs.max_y = 5.02;
    model.add_obstacle(small_obs);

    // Kiểm tra trực tiếp va chạm tại vị trí hiện tại
    bool is_colliding = model.check_collision(5.0, 5.0, 0.0);
    assert(is_colliding); // Thuật toán SAT phải bắt được containment!

    // Thử xoay xe 45 độ (PI/4 rad), vật cản vẫn nằm trong gầm xe
    bool is_colliding_rotated = model.check_collision(5.0, 5.0, 0.785398);
    assert(is_colliding_rotated);

    // Đặt vật cản ở ngoài xe [5.5, 6.0] x [5.0, 5.5] -> không va chạm
    Physics2DModel model_clear;
    model_clear.reset(5.0, 5.0, 0.0);
    Obstacle far_obs;
    far_obs.min_x = 5.5; far_obs.max_x = 6.0;
    far_obs.min_y = 5.0; far_obs.max_y = 5.5;
    model_clear.add_obstacle(far_obs);
    assert(!model_clear.check_collision(5.0, 5.0, 0.0));

    std::cout << "  -> PASS: Collision containment correctly detected via SAT (B01 probe fixed)!" << std::endl;
}

int main() {
    std::cout << "=== RUNNING PHYSICS 2D MODEL TESTS ===" << std::endl;
    test_straight_movement();
    test_turning_behavior();
    test_boundary_collision_detection();
    test_obstacle_collision();
    test_collision_containment_probe();
    std::cout << "=== ALL 5/5 PHYSICS 2D TESTS PASSED ===" << std::endl;
    return 0;
}
