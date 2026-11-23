#include "src/backends/simulated_backend.hpp"
#include "src/backends/web_visualizer.hpp"
#include "src/vehicle/vehicle_safety.hpp"
#include "vctl/frame_parser.hpp"
#include "vctl/protocol.hpp"
#include "vctl/transport.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace vctl;

namespace {

void print_usage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "Options:\n"
              << "  --id <ID>          Vehicle Client ID (e.g. vehicle_01)\n"
              << "  --host <HOST>      Server IP (default: 127.0.0.1)\n"
              << "  --port <PORT>      Server Port (default: 9000)\n"
              << "  --web-port <PORT>  Visualizer Web Port (default: 8080)\n"
              << "  --help             Show help message\n";
}

} // namespace

int main(int argc, char* argv[]) {
    std::string client_id = "vehicle_01";
    std::string host = "127.0.0.1";
    std::uint16_t port = 9000;
    std::uint16_t web_port = 8080;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--id" && i + 1 < argc) {
            client_id = argv[++i];
        } else if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--web-port" && i + 1 < argc) {
            web_port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        } else if (arg == "--help") {
            print_usage(argv[0]);
            return 0;
        }
    }

    std::cout << "=== VCTL SIMULATED VEHICLE + VISUALIZER ===" << std::endl;
    std::cout << "Vehicle ID: " << client_id << std::endl;
    std::cout << "Target Server: " << host << ":" << port << std::endl;
    std::cout << "Web Visualizer: http://localhost:" << web_port << std::endl;

    // 1. Khởi tạo mô phỏng xe 2D và Web Visualizer
    backends::SimulatedBackend backend;
    backend.reset(10.0, 7.5, 0.0); // Xuất phát giữa sân 20x15

    backends::WebVisualizer visualizer(web_port);
    if (!visualizer.start()) {
        std::cerr << "[Warning] Could not start Web Visualizer on port " << web_port << std::endl;
    } else {
        std::cout << "[Visualizer] Started! Open http://localhost:" << web_port << " in your browser." << std::endl;
    }

    // 2. Khởi tạo lõi an toàn VehicleSafety (Member 1)
    vehicle::VehicleSafety safety(true /* backend_ready */);

    std::cout << "[SimVehicle] Running physics simulation & visualizer..." << std::endl;

    // Vòng lặp mô phỏng 20Hz (50ms)
    auto next_tick = std::chrono::steady_clock::now();
    while (true) {
        next_tick += std::chrono::milliseconds(50);
        auto now = std::chrono::steady_clock::now();

        // Bước mô phỏng động học 2D
        bool collision = backend.step(0.05);
        if (collision) {
            std::cout << "[COLLISION] Car hit wall/obstacle! Triggering backend_fault()." << std::endl;
            safety.backend_fault();
        }

        safety.tick(now);

        // Bắn snapshot lên Web Visualizer
        auto snap = backend.get_snapshot();
        visualizer.update_state(snap, static_cast<std::uint8_t>(safety.status().state));

        std::this_thread::sleep_until(next_tick);
    }

    return 0;
}
