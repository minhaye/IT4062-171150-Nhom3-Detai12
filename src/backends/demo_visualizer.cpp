// demo_visualizer.cpp — Chương trình demo độc lập Web Visualizer + Xe ảo 2D
// Không cần Server, không cần Vehicle Agent, không cần OpenSSL.
// Hỗ trợ gõ lệnh trực tiếp (unstop, set <ga> <lái>, stop, reset, auto, quit)
// hoặc chạy chế độ tự lái (--auto) để trình diễn trên http://localhost:8080.

#include "backends/physics_2d_model.hpp"
#include "backends/simulation_bridge.hpp"
#include "backends/web_visualizer.hpp"
#include "controller/command.hpp"

#include <chrono>
#include <csignal>
#include <cstdint>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <poll.h>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

// Lệnh lái từ trình duyệt (POST /api/drive) được thread HTTP đặt vào đây, vòng lặp chính lấy ra.
// Chỉ giữ lệnh mới nhất; Stop không bị lệnh Set sau đó ghi đè trước khi được xử lý.
struct WebInbox {
    std::mutex mutex;
    bool has_set = false;
    int throttle = 0;
    int steering = 0;
    bool stop = false;
    bool unstop = false;
};

// Thời gian không có lệnh web (khi đang lái bằng web) trước khi tự STOP — giống operator_idle_ms.
constexpr auto WEB_IDLE_TIMEOUT = std::chrono::milliseconds(2000);

volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

bool set_nonblocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

void print_menu() {
    std::cout << "\n=== DEMO WEB VISUALIZER (ĐỘC LẬP) ===\n"
              << "  Mở trình duyệt: http://localhost:8080\n"
              << "  Các lệnh điều khiển:\n"
              << "    unstop           Mở khóa xe (ARMED)\n"
              << "    set <ga> <lái>   Lái xe [-100..100] (vd: set 60 25)\n"
              << "    stop             Phanh khẩn cấp (SAFE_LOCKED)\n"
              << "    reset            Đưa xe về điểm xuất phát\n"
              << "    auto             Bật/tắt chế độ xe tự lái vòng tròn\n"
              << "    quit             Thoát demo\n"
              << "  Hoặc lái bằng phím ngay trên trang web: U mở khóa, W/A/S/D (hoặc mũi tên),\n"
              << "  Shift tăng ga, Space phanh. Tùy chọn: --open-arena [--spawn 0..15]\n\n";
}

} // namespace

int main(int argc, char* argv[]) {
    std::uint16_t web_port = 8080;
    bool auto_drive = false;
    bool open_arena = false;
    int spawn_index = 0;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--auto") {
            auto_drive = true;
        } else if (arg == "--open-arena") {
            open_arena = true;
        } else if (arg == "--spawn" && i + 1 < argc) {
            spawn_index = std::stoi(argv[++i]);
            if (spawn_index < 0 || spawn_index > 15) {
                std::cerr << "[LỖI] --spawn phải trong 0..15\n";
                return 2;
            }
        } else if (arg == "--port" && i + 1 < argc) {
            web_port = static_cast<std::uint16_t>(std::stoi(argv[++i]));
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    set_nonblocking(STDIN_FILENO);

    // Sân mặc định (20x15, 2 vật cản, xe ở 3.0/7.5) hoặc sân rộng 120x90 không vật cản.
    const auto scenario = open_arena
        ? vctl::backends::SimulationScenario::open_arena(static_cast<std::size_t>(spawn_index))
        : vctl::backends::SimulationScenario::default_arena();
    const auto sim_config = open_arena ? vctl::backends::SimulationConfig::open_arena_defaults()
                                       : vctl::backends::SimulationConfig{};
    vctl::backends::Physics2DModel model(sim_config);
    model.reset(scenario.start_x, scenario.start_y, scenario.start_theta);
    for (const auto& obs : scenario.obstacles) {
        model.add_obstacle(obs);
    }

    // Khởi động Web Visualizer (demo độc lập: bật nhận lệnh lái phím từ cùng trang web)
    WebInbox inbox;
    vctl::backends::WebVisualizer visualizer(web_port);
    visualizer.set_obstacles(scenario.obstacles);
    visualizer.set_arena(sim_config);
    visualizer.set_drive_handler([&inbox](const vctl::backends::DriveCommand& cmd) {
        std::lock_guard<std::mutex> lock(inbox.mutex);
        using Action = vctl::backends::DriveCommand::Action;
        if (cmd.action == Action::Stop) {
            inbox.stop = true;
            inbox.has_set = false;   // STOP luôn thắng lệnh Set đang chờ
        } else if (cmd.action == Action::Unstop) {
            inbox.unstop = true;
        } else if (!inbox.stop) {
            inbox.has_set = true;
            inbox.throttle = cmd.throttle;
            inbox.steering = cmd.steering;
        }
    });
    if (!visualizer.start()) {
        std::cerr << "[LỖI] Không mở được cổng web " << web_port << "\n";
        return 1;
    }

    print_menu();
    if (auto_drive) {
        std::cout << "[AUTO] Đang chạy chế độ tự lái vòng tròn...\n";
    }

    // safety_status: 0 = SAFE, 1 = ARMED, 2 = CONTROLLED
    std::uint8_t safety_status = auto_drive ? 2 : 0;
    std::string stdin_buf;
    bool running = true;
    auto next_tick = std::chrono::steady_clock::now();
    bool web_driving = false; // đang lái bằng trình duyệt: áp dụng timeout không-lệnh
    auto last_web_command = next_tick;

    while (running && !g_stop) {
        // 1. Đọc lệnh người dùng không chặn (poll 25ms)
        struct pollfd pfd{STDIN_FILENO, POLLIN, 0};
        if (::poll(&pfd, 1, 25) > 0 && (pfd.revents & POLLIN)) {
            char buf[256];
            ssize_t n = ::read(STDIN_FILENO, buf, sizeof(buf));
            if (n > 0) {
                stdin_buf.append(buf, static_cast<std::size_t>(n));
                std::size_t nl;
                while ((nl = stdin_buf.find('\n')) != std::string::npos) {
                    std::string line = vctl::controller::trim(stdin_buf.substr(0, nl));
                    stdin_buf.erase(0, nl + 1);
                    if (line.empty()) continue;
                    web_driving = false; // lệnh gõ tay: không áp timeout của chế độ lái web

                    if (line == "reset") {
                        model.reset(scenario.start_x, scenario.start_y, scenario.start_theta);
                        auto_drive = false;
                        safety_status = 0;
                        std::cout << "[RESET] Đã đưa xe về điểm xuất phát (3.0, 7.5).\n";
                        continue;
                    }
                    if (line == "auto") {
                        auto_drive = !auto_drive;
                        if (auto_drive) {
                            if (model.has_fault()) {
                                model.reset(scenario.start_x, scenario.start_y, scenario.start_theta);
                            }
                            safety_status = 2;
                            std::cout << "[AUTO] BẬT chế độ xe tự lái.\n";
                        } else {
                            model.emergency_stop();
                            safety_status = 0;
                            std::cout << "[AUTO] TẮT chế độ tự lái (xe dừng).\n";
                        }
                        continue;
                    }

                    auto parsed = vctl::controller::parse_command(line);
                    if (!parsed) continue;
                    if (std::holds_alternative<vctl::controller::ParseError>(*parsed)) {
                        std::cout << "[LỖI] " << std::get<vctl::controller::ParseError>(*parsed).message << "\n";
                        continue;
                    }

                    const auto& cmd = std::get<vctl::controller::Command>(*parsed);
                    std::visit([&](auto&& c) {
                        using T = std::decay_t<decltype(c)>;
                        if constexpr (std::is_same_v<T, vctl::controller::CmdHelp>) {
                            print_menu();
                        } else if constexpr (std::is_same_v<T, vctl::controller::CmdQuit>) {
                            running = false;
                        } else if constexpr (std::is_same_v<T, vctl::controller::CmdStop>) {
                            auto_drive = false;
                            model.emergency_stop();
                            safety_status = 0;
                            std::cout << "[STOP] Phanh khẩn cấp -> SAFE_LOCKED.\n";
                        } else if constexpr (std::is_same_v<T, vctl::controller::CmdUnstop>) {
                            if (model.has_fault()) {
                                model.reset(scenario.start_x, scenario.start_y, scenario.start_theta);
                            }
                            safety_status = 1;
                            std::cout << "[UNSTOP] Đã mở khóa -> ARMED! Hãy gõ 'set <ga> <lái>'.\n";
                        } else if constexpr (std::is_same_v<T, vctl::controller::CmdSet>) {
                            if (safety_status == 0) {
                                std::cout << "[!] Xe đang SAFE_LOCKED! Hãy gõ 'unstop' trước.\n";
                            } else {
                                auto_drive = false;
                                safety_status = 2;
                                model.apply_control(static_cast<std::int16_t>(c.throttle),
                                                    static_cast<std::int16_t>(c.steering));
                                std::cout << "[LÁI] Ga=" << c.throttle << "%, Lái=" << c.steering << "%\n";
                            }
                        }
                    }, cmd);
                }
            }
        }

        // 2. Cập nhật vật lý 2D mỗi 50ms (20Hz)
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_tick) {
            next_tick = now + std::chrono::milliseconds(50);

            // Lệnh lái từ trình duyệt: STOP trước, rồi UNSTOP, rồi Set mới nhất.
            bool web_stop = false, web_unstop = false, web_set = false;
            int web_throttle = 0, web_steering = 0;
            {
                std::lock_guard<std::mutex> lock(inbox.mutex);
                web_stop = inbox.stop; web_unstop = inbox.unstop; web_set = inbox.has_set;
                web_throttle = inbox.throttle; web_steering = inbox.steering;
                inbox.stop = inbox.unstop = inbox.has_set = false;
            }
            if (web_stop) {
                auto_drive = false;
                web_driving = false;
                model.emergency_stop();
                safety_status = 0;
                std::cout << "[WEB STOP] Phanh khẩn cấp -> SAFE_LOCKED.\n";
            }
            if (web_unstop) {
                if (model.has_fault()) {
                    model.reset(scenario.start_x, scenario.start_y, scenario.start_theta);
                }
                auto_drive = false;
                safety_status = 1;
                web_driving = true;
                last_web_command = now;
                std::cout << "[WEB UNSTOP] Đã mở khóa -> ARMED.\n";
            }
            if (web_set && safety_status != 0) { // SAFE_LOCKED: bỏ qua, phải UNSTOP trước
                auto_drive = false;
                safety_status = 2;
                web_driving = true;
                last_web_command = now;
                model.apply_control(static_cast<std::int16_t>(web_throttle),
                                    static_cast<std::int16_t>(web_steering));
            }
            if (web_driving && now - last_web_command > WEB_IDLE_TIMEOUT) {
                web_driving = false;
                model.emergency_stop();
                safety_status = 0;
                std::cout << "[WEB IDLE] Quá 2 giây không có lệnh -> tự STOP (SAFE_LOCKED). Bấm U để mở khóa lại.\n";
            }

            if (auto_drive && !model.has_fault()) {
                model.apply_control(55, 35); // Tự chạy vòng tròn nhẹ
                safety_status = 2;
            }

            if (model.step(0.05)) {
                safety_status = 0;
                auto_drive = false;
                web_driving = false;
                std::cout << "\n[VA CHẠM] Xe đâm tường/vật cản -> Tự động khóa an toàn! Gõ 'reset' để thử lại.\n";
            }

            visualizer.update_state(model.get_snapshot(), safety_status);
        }
    }

    visualizer.stop();
    std::cout << "Đã đóng demo Web Visualizer.\n";
    return 0;
}
