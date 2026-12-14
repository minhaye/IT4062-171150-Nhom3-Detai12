// Kiểm thử xác định cho SpatialBackend (DEV2-FINAL-01 F01): một backend không gian duy nhất, đồng hồ giả,
// không socket/luồng/viewer. Đây là kiểm thử đơn vị của backend; nó KHÔNG thay cho bằng chứng Controller +
// Server + Agent thật (xem tests/test_spatial_real.py) và KHÔNG phải kiểm thử phần cứng.
#include "backends/spatial_backend.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace vctl::backend;
using std::chrono::milliseconds;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

namespace {
struct Rig {
    SpatialBackend backend;
    TimePoint t0 = Clock::now();
    long long ms = 0;
    std::uint64_t next_fence = 1;
    std::vector<Event> events;

    explicit Rig(vctl::backends::SimulationScenario s = vctl::backends::SimulationScenario::default_arena(),
                 vctl::backends::SimulationConfig c = vctl::backends::SimulationConfig{})
        : backend(std::move(s), c) {}

    TimePoint at() const { return t0 + milliseconds(ms); }
    void drain() { while (auto e = backend.take_event()) events.push_back(*e); }
    // Một lượt giống Agent: service rồi lấy sự kiện.
    void tick(int step_ms = 50) { ms += step_ms; backend.service(at()); drain(); }
    void run(int ticks, int step_ms = 50) { for (int i = 0; i < ticks; ++i) tick(step_ms); }

    void boot() {                                    // startup fence như Agent
        backend.initialize(at());
        backend.request_safe(SafeRequest{next_fence++, SafeCause::Startup}, at());
        run(3);
        CHECK(backend.snapshot().ready && !backend.snapshot().safe_pending);
    }
    void command(std::uint32_t seq, std::int16_t throttle, std::int16_t steering, std::uint64_t epoch = 1) {
        Command c{};
        c.sequence = seq; c.epoch = epoch; c.throttle = throttle; c.steering = steering;
        CHECK(backend.submit_control(c, at()) == SubmitResult::Queued);
    }
    void safe(SafeCause cause) { backend.request_safe(SafeRequest{next_fence++, cause}, at()); }
    template <class T> int count() const {
        int n = 0; for (const auto& e : events) if (std::holds_alternative<T>(e)) ++n; return n;
    }
};

bool same_pose(const PoseObservation& a, const PoseObservation& b) {
    return a.state.x == b.state.x && a.state.y == b.state.y && a.state.theta == b.state.theta &&
           a.state.velocity == 0.0 && b.state.velocity == 0.0;
}
} // namespace

static void test_startup_is_stationary_and_not_ready_before_fence() {
    Rig r;
    CHECK(!r.backend.pose().valid);
    r.backend.initialize(r.at());
    r.run(5);
    CHECK(!r.backend.snapshot().ready);                         // chưa có fence thì chưa sẵn sàng
    CHECK(r.backend.submit_control(Command{1, 50, 0, 1}, r.at()) == SubmitResult::NotReady);
    r.backend.request_safe(SafeRequest{r.next_fence++, SafeCause::Startup}, r.at());
    r.run(3);
    CHECK(r.backend.snapshot().ready && r.backend.pose().valid);
    CHECK(r.backend.pose().state.velocity == 0.0);
    CHECK(r.backend.pose().state.x == 3.0 && r.backend.pose().state.y == 7.5);
}

static void test_accepted_setpoint_is_the_applied_motion() {
    Rig r; r.boot();
    const double x0 = r.backend.pose().state.x;
    r.command(1, 50, 0);
    r.tick(0);
    CHECK(r.backend.pose().state.applied_throttle == 50);
    CHECK(r.backend.pose().state.x == x0);
    r.run(20);
    const auto snap = r.backend.snapshot();
    const auto pose = r.backend.pose();
    CHECK(r.count<Accepted>() == 1);
    CHECK(snap.throttle == 50 && snap.active_control && snap.active_control->sequence == 1);
    CHECK(pose.state.applied_throttle == snap.throttle);        // vật lý áp đúng setpoint ĐÃ chấp nhận
    CHECK(pose.state.x > x0 + 0.5 && pose.state.velocity > 0.5);
    CHECK(std::fabs(pose.state.y - 7.5) < 1e-9);
}

static void test_safe_stops_immediately_and_pose_is_stationary_after_confirmation() {
    Rig r; r.boot();
    r.command(1, 60, 20);
    r.run(15);
    CHECK(r.backend.pose().state.velocity > 0.3);               // đang chuyển động
    const int safe_before = r.count<SafeApplied>();
    r.safe(SafeCause::Stop);
    // NGAY SAU request_safe (trước mọi service/SafeApplied): xe đã đứng, không coasting.
    CHECK(r.backend.pose().state.velocity == 0.0);
    CHECK(r.backend.snapshot().throttle == 0 && r.backend.snapshot().safe_pending);
    r.run(1);
    CHECK(r.count<SafeApplied>() == safe_before + 1);
    const auto confirmed = r.backend.pose();
    // Sau xác nhận SAFE: nhiều lượt, kể cả bước thời gian rất lớn và rất nhỏ, pose KHÔNG đổi.
    for (int step : {1, 7, 50, 51, 400, 5000, 20, 20, 20}) {
        for (int i = 0; i < 10; ++i) {
            r.tick(step);
            CHECK(same_pose(r.backend.pose(), confirmed));
            CHECK(r.backend.snapshot().throttle == 0 && r.backend.snapshot().steering == 0);
        }
    }
    CHECK(r.count<Accepted>() == 1);                            // không có Accepted mới nào "rò" ra sau SAFE
}

static void test_stale_work_cleared_on_safe_no_stale_replay() {
    Rig r; r.boot();
    r.command(1, 40, 0);
    r.command(2, 80, 0);                                        // một in-flight, một pending
    r.safe(SafeCause::Stop);                                    // trước khi service nào chạy
    r.run(20);
    CHECK(r.count<Accepted>() == 0);                            // cả hai bị xóa, không replay
    CHECK(r.backend.pose().state.x == 3.0 && r.backend.pose().state.velocity == 0.0);
    // Lệnh mới sau SAFE được chấp nhận bình thường và là lệnh DUY NHẤT.
    r.command(3, 30, 0, 2);
    r.run(10);
    const auto moving = r.backend.pose();
    r.backend.request_safe(SafeRequest{r.next_fence - 1, SafeCause::Stop}, r.at());
    CHECK(r.backend.pose().state.velocity == moving.state.velocity && moving.state.velocity > 0.0);
    CHECK(!r.backend.snapshot().safe_pending);
    CHECK(r.count<Accepted>() == 1 && r.backend.snapshot().active_control->sequence == 3);
}

static void test_collision_goes_through_backend_fault_and_latches() {
    Rig r; r.boot();
    r.command(1, 100, 0);                                       // thẳng vào vật cản x in [12,13]
    int guard = 0;
    while (r.count<Fault>() == 0 && guard++ < 400) r.tick();
    CHECK(r.count<Fault>() == 1);
    const auto snap = r.backend.snapshot();
    const auto pose = r.backend.pose();
    CHECK(snap.faulted && !snap.ready && snap.safe_pending);
    CHECK(snap.throttle == 0 && snap.steering == 0 && !snap.active_control);   // không còn target "được chấp nhận" mâu thuẫn
    CHECK(pose.state.collision_fault && pose.state.velocity == 0.0);
    CHECK(pose.state.x < 12.0 && pose.state.x > 5.0);                          // dừng trước vật cản
    // Chốt: không submit được, pose không đổi, không có Accepted thứ hai — kể cả khi Agent chưa kịp yêu cầu SAFE.
    CHECK(r.backend.submit_control(Command{2, 50, 0, 1}, r.at()) == SubmitResult::Faulted);
    r.run(30);
    CHECK(same_pose(r.backend.pose(), pose) && r.count<Accepted>() == 1);
    CHECK(r.backend.pose().state.collision_fault);
    CHECK(r.backend.submit_control(Command{3, 50, 0, 1}, r.at()) == SubmitResult::Faulted);
    // Phục hồi về trạng thái trung tính tại vị trí cuối hợp lệ, không đổi pose.
    const int fences = r.count<SafeApplied>();
    r.safe(SafeCause::BackendFault);
    CHECK(r.backend.pose().state.velocity == 0.0);              // đứng yên ngay cả trước khi fence được xác nhận
    CHECK(same_pose(r.backend.pose(), pose) && !r.backend.pose().state.collision_fault);
    r.run(10);
    CHECK(r.count<SafeApplied>() == fences + 1);
    CHECK(r.backend.snapshot().ready && !r.backend.snapshot().faulted);
    CHECK(r.backend.snapshot().throttle == 0 && !r.backend.snapshot().active_control);   // không tự thả công việc cũ
    CHECK(r.backend.pose().state.velocity == 0.0 && r.count<Accepted>() == 1);
    // Sau fence mới có thể lái lại bình thường.
    r.command(4, -40, 0, 2);
    r.run(10);
    CHECK(r.count<Accepted>() == 2 && r.backend.pose().state.x < pose.state.x);
}

static void test_collision_precedes_new_acceptance() {
    vctl::backends::SimulationScenario scenario;
    const vctl::backends::SimulationConfig config;
    scenario.start_x = config.arena_width - config.vehicle_length / 2.0 - 0.002;
    scenario.start_y = 7.5;
    Rig r(scenario, config);
    r.boot();
    r.command(1, 100, 0);
    r.tick(0);
    r.command(2, -100, 0);
    r.tick(50);  // The prior positive setpoint hits the wall before seq 2 can apply.
    CHECK(r.count<Fault>() == 1 && r.count<Accepted>() == 1);
    CHECK(!r.backend.snapshot().active_control && r.backend.pose().state.velocity == 0.0);
}

static void test_wall_collision_and_open_arena_spawn() {
    auto scenario = vctl::backends::SimulationScenario::open_arena(5, 120.0, 90.0);
    auto config = vctl::backends::SimulationConfig::open_arena_defaults(120.0, 90.0);
    Rig r(scenario, config); r.boot();
    CHECK(r.backend.pose().state.x == scenario.start_x && r.backend.pose().state.y == scenario.start_y);
    r.command(1, 100, 0);
    int guard = 0;
    while (r.count<Fault>() == 0 && guard++ < 2000) r.tick();
    CHECK(r.count<Fault>() == 1);                               // tường biên cũng là va chạm tĩnh
    CHECK(r.backend.pose().state.x < 120.0 && r.backend.pose().state.collision_fault);
    CHECK(r.backend.snapshot().throttle == 0);
}

static void test_elapsed_time_is_bounded() {
    Rig r; r.boot();
    r.command(1, 100, 0);
    r.tick(50);                                                 // chấp nhận
    const double x1 = r.backend.pose().state.x;
    r.tick(60000);                                              // đồng hồ nhảy 60 s: chỉ tối đa 5 bước mỗi lần
    CHECK(r.backend.pose().state.step_count <= 5 + 2 + 3);      // bước đã chạy + giới hạn mỗi lần gọi
    CHECK(r.backend.pose().state.x - x1 < 3.0 * 0.25 + 1e-6);   // ≤ 5 bước * 50 ms * vmax 3 m/s
}

static void test_no_observer_needed_and_pose_updates_monotonic() {
    Rig r; r.boot();
    r.command(1, 50, 0);
    std::uint64_t seq = r.backend.pose().sequence;
    for (int i = 0; i < 10; ++i) {
        r.tick();
        CHECK(r.backend.pose().sequence > seq);                 // quan sát chỉ đọc, tăng đơn điệu, có thể bỏ qua bất kỳ lúc nào
        seq = r.backend.pose().sequence;
        CHECK(r.backend.pose().valid && r.backend.pose().updated == r.at());
    }
    CHECK(r.backend.pose().state.x > 3.0);                      // chuyển động không phụ thuộc ai đọc pose
}

static void test_shutdown_is_stationary() {
    Rig r; r.boot();
    r.command(1, 80, 0);
    r.run(10);
    CHECK(r.backend.pose().state.velocity > 0.0);
    r.backend.shutdown(r.at());
    CHECK(r.backend.pose().state.velocity == 0.0);
    const auto p = r.backend.pose();
    r.run(10);
    CHECK(same_pose(r.backend.pose(), p));
}

int main() {
    test_startup_is_stationary_and_not_ready_before_fence();
    test_accepted_setpoint_is_the_applied_motion();
    test_safe_stops_immediately_and_pose_is_stationary_after_confirmation();
    test_stale_work_cleared_on_safe_no_stale_replay();
    test_collision_goes_through_backend_fault_and_latches();
    test_collision_precedes_new_acceptance();
    test_wall_collision_and_open_arena_spawn();
    test_elapsed_time_is_bounded();
    test_no_observer_needed_and_pose_updates_monotonic();
    test_shutdown_is_stationary();
    if (failures) { std::fprintf(stderr, "test_spatial_backend: %d failure(s)\n", failures); return 1; }
    std::puts("test_spatial_backend: ALL 10 TESTS PASSED (deterministic fake clock; no network/viewer/hardware)");
    return 0;
}
