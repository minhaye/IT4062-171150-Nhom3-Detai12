// Controller CLI — IT4062 Topic 12
// Thành viên 2: Chương trình điều khiển phương tiện (Controller CLI)

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/random.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../common/diagnostic_output.hpp"
#include "command.hpp"
#include "hmac_sha256.hpp"
#include "input_authority.hpp"
#include "state_machine.hpp"
#include "tx_scheduler.hpp"
#include "tui_calibration_client.hpp"
#include "tui_terminal.hpp"
#include "web_drive.hpp"
#include "web_drive_server.hpp"
#include "vctl/frame_parser.hpp"
#include "vctl/protocol.hpp"
#include "vctl/transport.hpp"

namespace {

volatile std::sig_atomic_t g_stop_requested = 0;

void on_signal(int) {
    g_stop_requested = 1;
}

// Cấu hình TCP Keepalive theo chuẩn hệ thống
void enable_keepalive(int fd) {
    const int enable = 1;
    const int idle = 5;
    const int interval = 2;
    const int count = 3;
    (void)::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &enable, sizeof(enable));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
    (void)::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
}

bool set_nonblocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
}

void print_help_menu() {
    std::cout << "\n───────────────────────────────────────────────\n"
              << "          HƯỚNG DẪN LỆNH ĐIỀU KHIỂN             \n"
              << "───────────────────────────────────────────────\n"
              << "  help                        Xem hướng dẫn này\n"
              << "  unstop                      Mở khóa an toàn (yêu cầu xe ONLINE)\n"
              << "  set <ga> <lái>              Cài đặt ga & lái [-100..100] (vd: set 50 20)\n"
              << "  stop                        Phanh khẩn cấp (ga & lái về 0)\n"
              << "  quit                        Thoát chương trình an toàn\n"
              << "───────────────────────────────────────────────\n\n";
}

struct Config {
    std::string host          = "127.0.0.1";
    uint16_t    port          = 9000;
    std::string client_id;
    uint32_t    idle_ms       = 2000;
    uint32_t    input_lease_ms = vctl::controller::InputAuthority::DEFAULT_LEASE_MS;
    std::array<uint8_t, 32> psk{};
    // Web Drive (tùy chọn). drive_port = 0: tắt hoàn toàn, hành vi y như trước.
    uint16_t    drive_port    = 0;
    std::string drive_allow_origin;   // origin dashboard được phép gọi cross-origin
    std::string drive_token;          // từ biến môi trường VCTL_DRIVE_TOKEN, không nhận qua argv
    // Terminal UI (--tui): phím mũi tên/R/Space/+-/Q thay cho dòng lệnh; tắt thì hành vi giữ nguyên như trước.
    bool        tui           = false;
    uint16_t    cal_port      = 0;
    std::string cal_token;
};

const char* conn_name(vctl::controller::ConnectionState s) {
    using vctl::controller::ConnectionState;
    switch (s) {
        case ConnectionState::Disconnected: return "disconnected";
        case ConnectionState::Connecting: return "connecting";
        case ConnectionState::Authenticating: return "authenticating";
        case ConnectionState::Authenticated: return "authenticated";
    }
    return "unknown";
}

const char* op_name(vctl::controller::OperatorState s) {
    using vctl::controller::OperatorState;
    switch (s) {
        case OperatorState::Stopped: return "stopped";
        case OperatorState::WaitingUnstopResult: return "waiting_unstop_result";
        case OperatorState::ArmedWaitInput: return "armed_wait_input";
        case OperatorState::Publishing: return "publishing";
    }
    return "unknown";
}

using SteadyClock = std::chrono::steady_clock;

// Telemetry thật gần nhất từ xe (chỉ để hiển thị qua GET /api/status, không dùng ra quyết định an toàn).
// Xóa khi xe offline / đổi thế hệ phiên để không bao giờ hiển thị số liệu của phiên trước.
struct LatestTelemetry {
    bool valid = false;
    long long telemetry_seq = 0;
    long long applied_throttle = 0;
    long long applied_steering = 0;
    long long last_applied_control_seq = 0;
    SteadyClock::time_point received{};
};

// VehicleStatus thật gần nhất (control_mode 0=SAFE 1=CONTROLLED; reason 0..6 theo PROTOCOL §8.9).
struct LatestVehicleStatus {
    bool valid = false;
    unsigned control_mode = 0;
    unsigned reason = 0;
    SteadyClock::time_point received{};
};

long long age_ms(SteadyClock::time_point since, SteadyClock::time_point now) {
    const auto d = std::chrono::duration_cast<std::chrono::milliseconds>(now - since).count();
    return d < 0 ? 0 : static_cast<long long>(d);
}

static void print_usage(const char* prog) {
    std::cout
        << "Sử dụng: " << prog << " --id <CLIENT_ID> [tùy chọn]\n"
        << "\n"
        << "Bắt buộc:\n"
        << "  --id <CLIENT_ID>           Tên định danh (1-32 ký tự: a-z, A-Z, 0-9, _, -)\n"
        << "\n"
        << "Tùy chọn:\n"
        << "  --host <IP>                Địa chỉ IP Server    (mặc định: 127.0.0.1)\n"
        << "  --port <PORT>              Cổng Server          (mặc định: 9000)\n"
        << "  --operator-idle-ms <MS>    Tự phanh sau bao ms  (mặc định: 2000)\n"
        << "  --input-lease-ms <MS>      Lease dau vao Web Drive 100..1000 (mac dinh: 300)\n"
        << "  --drive-port <PORT>        Bật Web Drive (HTTP loopback) ở cổng này (mặc định: tắt)\n"
        << "  --drive-allow-origin <URL> Origin dashboard được gọi cross-origin, vd http://127.0.0.1:8201\n"
        << "  --tui                      Giao diện terminal: WASD / ↑↓←→ lái (giữ phím = sự kiện lặp, lease --input-lease-ms),\n"
        << "                             R=UNSTOP, SPACE/X=STOP, +/- công suất (khi đứng yên), C=Calibration Mode, Q=STOP rồi thoát.\n"
        << "                             Cần terminal thật (TTY); không dùng cùng --drive-port.\n"
        << "  --cal-port <PORT>          Cổng loopback quản lý calibration (chỉ dùng cùng --tui)\n"
        << "  --help                     Xem hướng dẫn này\n"
        << "\n"
        << "Biến môi trường:\n"
        << "  VCTL_PSK_HEX               Mật khẩu 64 ký tự hex (32 raw bytes)\n"
        << "                             Ví dụ: export VCTL_PSK_HEX=aabbcc...\n"
        << "  VCTL_DRIVE_TOKEN           Token 16-128 ký tự, bắt buộc khi dùng --drive-port\n";
}

static bool is_valid_id(const std::string& id) {
    if (id.empty() || id.size() > 32) return false;
    for (char c : id) {
        bool ok = (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') ||
                  c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static bool read_psk(std::array<uint8_t, 32>& psk) {
    const char* env = std::getenv("VCTL_PSK_HEX");
    if (!env) {
        std::cerr << "[LỖI] Chưa đặt biến môi trường VCTL_PSK_HEX.\n"
                  << "       Chạy lệnh: export VCTL_PSK_HEX=<64 ký tự hex>\n";
        return false;
    }
    std::string hex(env);
    if (hex.size() != 64) {
        std::cerr << "[LỖI] VCTL_PSK_HEX phải đúng 64 ký tự hex, hiện có: "
                  << hex.size() << " ký tự.\n";
        return false;
    }
    auto hex_digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (int i = 0; i < 32; ++i) {
        int h = hex_digit(hex[i * 2]);
        int l = hex_digit(hex[i * 2 + 1]);
        if (h < 0 || l < 0) {
            std::cerr << "[LỖI] VCTL_PSK_HEX chứa ký tự không hợp lệ tại vị trí "
                      << (i * 2) << ".\n";
            return false;
        }
        psk[i] = static_cast<uint8_t>((h << 4) | l);
    }
    return true;
}

static bool parse_args(int argc, char* argv[], Config& cfg) {
    bool id_given = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return false;
        }
        auto need_next = [&]() -> bool {
            if (i + 1 >= argc) {
                std::cerr << "[LỖI] Cờ '" << arg << "' cần tham số phía sau.\n";
                return false;
            }
            return true;
        };
        if (arg == "--host") {
            if (!need_next()) return false;
            cfg.host = argv[++i];
        } else if (arg == "--port") {
            if (!need_next()) return false;
            long long p = 0;
            if (!vctl::controller::parse_int_range(argv[++i], 1, 65535, p)) {
                std::cerr << "[LỖI] --port phải là số từ 1 đến 65535.\n";
                return false;
            }
            cfg.port = static_cast<uint16_t>(p);
        } else if (arg == "--id") {
            if (!need_next()) return false;
            cfg.client_id = argv[++i];
            id_given = true;
            if (!is_valid_id(cfg.client_id)) {
                std::cerr << "[LỖI] --id không hợp lệ (1-32 ký tự: a-z, A-Z, 0-9, _, -).\n";
                return false;
            }
        } else if (arg == "--operator-idle-ms") {
            if (!need_next()) return false;
            long long ms = 0;
            if (!vctl::controller::parse_int_range(argv[++i], 1, UINT32_MAX, ms)) {
                std::cerr << "[LỖI] --operator-idle-ms phải là số nguyên trong [1, 4294967295].\n";
                return false;
            }
            cfg.idle_ms = static_cast<uint32_t>(ms);
        } else if (arg == "--input-lease-ms") {
            if (!need_next()) return false;
            long long ms = 0;
            if (!vctl::controller::parse_int_range(argv[++i], vctl::controller::InputAuthority::MIN_LEASE_MS,
                                                   vctl::controller::InputAuthority::MAX_LEASE_MS, ms)) {
                std::cerr << "[LỖI] --input-lease-ms phải là số nguyên trong [100, 1000].\n";
                return false;
            }
            cfg.input_lease_ms = static_cast<uint32_t>(ms);
        } else if (arg == "--drive-port") {
            if (!need_next()) return false;
            long long p = 0;
            if (!vctl::controller::parse_int_range(argv[++i], 1, 65535, p)) {
                std::cerr << "[LỖI] --drive-port phải là số từ 1 đến 65535.\n";
                return false;
            }
            cfg.drive_port = static_cast<uint16_t>(p);
        } else if (arg == "--tui") {
            cfg.tui = true;
        } else if (arg == "--cal-port") {
            if (!need_next()) return false;
            long long p = 0;
            if (!vctl::controller::parse_int_range(argv[++i], 1, 65535, p)) {
                std::cerr << "[LỖI] --cal-port phải là số từ 1 đến 65535.\n";
                return false;
            }
            cfg.cal_port = static_cast<uint16_t>(p);
        } else if (arg == "--drive-allow-origin") {
            if (!need_next()) return false;
            cfg.drive_allow_origin = argv[++i];
            if (!vctl::controller::web::valid_origin(cfg.drive_allow_origin)) {
                std::cerr << "[LỖI] --drive-allow-origin phải dạng http://host[:port], không có đường dẫn.\n";
                return false;
            }
        } else {
            std::cerr << "[LỖI] Cờ không nhận dạng được: '" << arg << "'\n";
            print_usage(argv[0]);
            return false;
        }
    }
    if (!id_given) {
        std::cerr << "[LỖI] Bắt buộc phải có --id <CLIENT_ID>.\n";
        print_usage(argv[0]);
        return false;
    }
    if (cfg.tui && cfg.drive_port != 0) {
        std::cerr << "[LỖI] --tui không dùng cùng --drive-port (hai nguồn đầu vào lái sẽ tranh quyền).\n";
        return false;
    }
    if (cfg.tui && (::isatty(STDIN_FILENO) != 1 || ::isatty(STDOUT_FILENO) != 1)) {
        std::cerr << "[LỖI] --tui cần terminal thật (stdin và stdout phải là TTY).\n";
        return false;
    }
    if (cfg.cal_port != 0 && !cfg.tui) {
        std::cerr << "[LỖI] --cal-port chỉ dùng cùng --tui.\n";
        return false;
    }
    if (const char* cal_tok = std::getenv("VCTL_CAL_TOKEN")) {
        cfg.cal_token = cal_tok;
    }
    if (cfg.drive_port == 0 && !cfg.drive_allow_origin.empty()) {
        std::cerr << "[LỖI] --drive-allow-origin chỉ dùng cùng --drive-port.\n";
        return false;
    }
    if (cfg.drive_port != 0) {
        const char* token = std::getenv("VCTL_DRIVE_TOKEN");
        if (!token || !vctl::controller::web::valid_token(token)) {
            std::cerr << "[LỖI] --drive-port yêu cầu biến môi trường VCTL_DRIVE_TOKEN "
                         "(16-128 ký tự in được, không khoảng trắng).\n";
            return false;
        }
        cfg.drive_token = token;
    }
    return read_psk(cfg.psk);
}

} // namespace

int main(int argc, char* argv[]) {
    Config cfg;
    if (!parse_args(argc, argv, cfg)) {
        return 1;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    // Terminal UI (--tui): giữ terminal và chuyển cout/cerr vào danh sách sự kiện trên màn hình; mọi nhánh
    // thoát của main (kể cả `return 1`) đều qua destructor nên terminal luôn được khôi phục.
    std::optional<vctl::controller::tui::Session> tui;
    if (cfg.tui) {
        tui.emplace();
        if (!tui->ok()) {
            std::cerr << "Không bật được chế độ terminal thô cho --tui.\n";
            return 1;
        }
    }

    std::cout << "=== KHỞI ĐỘNG VCTL CONTROLLER CLI ===\n"
              << "  Định danh : " << cfg.client_id << "\n"
              << "  Server    : " << cfg.host << ":" << cfg.port << "\n"
              << "  Idle tự phanh: " << cfg.idle_ms << " ms\n"
              << "Đang kết nối tới Server...\n";

    int raw_sock = ::socket(AF_INET, SOCK_STREAM, 0);
    if (raw_sock < 0) {
        std::cerr << "Không tạo được socket: " << std::strerror(errno) << "\n";
        return 1;
    }
    vctl::net::UniqueFd sock(raw_sock);

    if (!set_nonblocking(sock.get())) {
        std::cerr << "Không đặt được socket ở chế độ non-blocking\n";
        return 1;
    }
    enable_keepalive(sock.get());

    struct sockaddr_in serv_addr{};
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(cfg.port);
    if (::inet_pton(AF_INET, cfg.host.c_str(), &serv_addr.sin_addr) <= 0) {
        std::cerr << "Địa chỉ Server không hợp lệ: " << cfg.host << "\n";
        return 1;
    }

    int conn_res = ::connect(sock.get(), reinterpret_cast<struct sockaddr*>(&serv_addr), sizeof(serv_addr));
    bool connecting = false;
    if (conn_res < 0) {
        if (errno == EINPROGRESS) {
            connecting = true;
        } else {
            std::cerr << "Kết nối thất bại: " << std::strerror(errno) << "\n";
            return 1;
        }
    }

    if (!set_nonblocking(STDIN_FILENO)) {
        std::cerr << "Cảnh báo: Không thể set stdin non-blocking.\n";
    }

    vctl::protocol::FrameParser parser;
    vctl::controller::ControllerStateMachine state_machine(cfg.idle_ms);
    if (!connecting) state_machine.on_tcp_connected(SteadyClock::now());
    vctl::controller::ControllerTx tx(state_machine);
    // Quyền đầu vào Web Drive tại phía nhận: epoch + lease + nguồn (DEV2-FINAL-01 F02/F03/F04).
    std::uint32_t initial_epoch = 1;
    if (cfg.drive_port != 0 &&
        ::getrandom(&initial_epoch, sizeof(initial_epoch), 0) != sizeof(initial_epoch)) {
        std::cerr << "Cannot initialize Web Drive input epoch.\n";
        return 1;
    }
    vctl::controller::InputAuthority authority(cfg.input_lease_ms, initial_epoch == 0 ? 1 : initial_epoch);
    LatestTelemetry latest_telemetry;
    LatestVehicleStatus latest_status;
    // Đổi thế hệ phiên (xe offline/online, mất kết nối): không bao giờ giữ số liệu của phiên trước.
    auto clear_vehicle_feedback = [&] {
        latest_telemetry = LatestTelemetry{};
        latest_status = LatestVehicleStatus{};
    };

    std::string stdin_buffer;
    std::vector<std::uint8_t> rx_buffer(1024);

    vctl::controller::ControllerPublicationSchedule publication;
    bool running = true;
    bool stdin_active = true;
    bool auth_response_queued = false;
    std::optional<vctl::controller::InputSource> sampled_arm_pending;
    constexpr auto tx_budget = std::chrono::milliseconds(1000);
    std::optional<SteadyClock::time_point> tx_deadline, stop_deadline, web_arm_deadline;
    auto queue_frame = [&](const vctl::protocol::Message& message) {
        const bool was_empty = tx.empty();
        if (!tx.enqueue(message)) {
            std::cerr << "[TX] Cannot retain required frame; closing session. STOP delivery is unconfirmed.\n";
            tx.fail();
            sock.reset();
            running = false;
        } else {
            const auto now = SteadyClock::now();
            if (was_empty) tx_deadline = now + tx_budget;
            if (std::holds_alternative<vctl::protocol::Stop>(message) && !stop_deadline)
                stop_deadline = now + tx_budget;
        }
    };

    auto service_sequence_exhaustion = [&] {
        if (!state_machine.sequence_exhausted()) return true;
        tx.fail();
        sock.reset();
        running = false;
        std::cerr << "[SEQUENCE EXHAUSTED] No legal command sequence remains; local STOPPED, desired (0,0). "
                  << "TCP session closed; fresh authentication and explicit human UNSTOP required. "
                  << "Vehicle STOP delivery/application is not confirmed.\n";
        return false;
    };
    auto close_unstop_timeout = [&] {
        tx.fail();
        sock.reset();
        running = false;
        std::cout << "[UNSTOP TIMEOUT] 1000ms after full local TX; local STOPPED, desired (0,0). "
                  << "TCP session closed; fresh authentication and explicit human UNSTOP required. "
                  << "Vehicle actuation/STOP application is not confirmed.\n";
    };
    auto service_timeouts = [&](std::chrono::steady_clock::time_point now) {
        if (tx.empty()) tx_deadline.reset();
        if (!tx.stop_pending()) stop_deadline.reset();
        if ((tx_deadline && now >= *tx_deadline) || (stop_deadline && now >= *stop_deadline)) {
            tx.fail();
            sock.reset();
            running = false;
            std::cerr << "[TX] Deadline expired; TCP retired. Remote STOP unconfirmed.\n";
            return false;
        }
        if (state_machine.operator_state() != vctl::controller::OperatorState::WaitingUnstopResult)
            web_arm_deadline.reset();
        if (authority.lease_expired(now) || (web_arm_deadline && now >= *web_arm_deadline)) {
            web_arm_deadline.reset();
            authority.revoke();
            if (auto stop = state_machine.handle_user_stop(now)) {
                stop->reason = 3; // OPERATOR_IDLE: the web input source went silent.
                queue_frame(*stop);
            }
            std::cout << "[LEASE] Web input expired; local STOPPED.\n";
        }
        auto timeouts = state_machine.check_timeouts(now);
        authority.observe(state_machine);
        if (!service_sequence_exhaustion()) return false;
        if (timeouts.auth_timed_out) {
            std::cerr << "\n[HẾT GIỜ] Quá thời gian xác thực (7s). Đóng kết nối.\n";
            running = false;
        }
        if (timeouts.unstop_timed_out) {
            close_unstop_timeout();
        }
        if (timeouts.idle_stop.has_value()) {
            std::cout << "\n[!] Quá " << cfg.idle_ms
                      << "ms người dùng không thao tác! Tự động kích hoạt PHANH KHẨN CẤP.\n";
            queue_frame(*timeouts.idle_stop);
        }
        return running;
    };

    // Cửa xử lý lệnh DUY NHẤT: dùng chung cho stdin và Web Drive, nên HTTP không thể vòng qua
    // state machine (STOP / idle / UNSTOP) mà bàn phím đang tuân theo. Thông điệp in ra giữ
    // nguyên như bản stdin cũ; kết quả có cấu trúc chỉ được dùng bởi Web Drive.
    auto apply_command = [&](const vctl::controller::Command& cmd,
                             std::chrono::steady_clock::time_point now) -> vctl::controller::web::ApplyResult {
        vctl::controller::web::ApplyResult result;
        std::visit([&](auto&& c) {
            using T = std::decay_t<decltype(c)>;
            if constexpr (std::is_same_v<T, vctl::controller::CmdHelp>) {
                print_help_menu();
            } else if constexpr (std::is_same_v<T, vctl::controller::CmdQuit>) {
                std::cout << "Đang thoát chương trình...\n";
                running = false;
            } else if constexpr (std::is_same_v<T, vctl::controller::CmdStop>) {
                // STOP thu hồi quyền NGAY tại thời điểm bắt lệnh: epoch tăng nên mọi `set`/`unstop` từ web
                // đã gửi trước đó nhưng tới muộn đều bị từ chối (stale_epoch). Không chờ request đang bay.
                authority.revoke();
                sampled_arm_pending.reset();
                auto stop_msg = state_machine.handle_user_stop(now);
                std::cout << "[STOP] Local STOPPED, desired control neutral; Vehicle STOP delivery unconfirmed.\n";
                if (stop_msg.has_value()) {
                    queue_frame(*stop_msg);
                }
                result.code = "stopped";
            } else if constexpr (std::is_same_v<T, vctl::controller::CmdUnstop>) {
                if (c.epoch.has_value() && !authority.admit_unstop(*c.epoch)) {
                    // UNSTOP của một quyền đã bị thu hồi (vd. tới sau STOP): tuyệt đối không arm.
                    std::cout << "[!] UNSTOP bị từ chối: epoch quyền lái đã cũ.\n";
                    result = {false, 409, "stale_epoch"};
                } else if (c.epoch.has_value() && tx.stop_pending()) {
                    result = {false, 409, "stop_pending"};
                } else if (!state_machine.can_unstop()) {
                    if (state_machine.peer_readiness() != vctl::controller::PeerReadiness::Online) {
                        std::cout << "[!] Không thể mở khóa: Xe đang OFFLINE.\n";
                        result = {false, 409, "offline"};
                    } else if (state_machine.operator_state() != vctl::controller::OperatorState::Stopped) {
                        std::cout << "[!] Xe không ở trạng thái STOPPED.\n";
                        result = {false, 409, "not_stopped"};
                    } else {
                        std::cout << "[!] Chưa xác thực xong với Server.\n";
                        result = {false, 409, "not_authenticated"};
                    }
                } else {
                    auto unstop_msg = state_machine.handle_user_unstop(now);
                    if (unstop_msg.has_value()) {
                        std::cout << "[UNSTOP] Đã gửi yêu cầu mở khóa (seq="
                                  << unstop_msg->command_seq << "). Đang chờ phản hồi...\n";
                        queue_frame(*unstop_msg);
                        sampled_arm_pending = c.sampled_source;
                        if (c.epoch.has_value()) web_arm_deadline = now + std::chrono::milliseconds(cfg.input_lease_ms);
                        result = {true, 202, "unstop_queued"};
                    } else {
                        result = {false, 409, "sequence_exhausted"};
                    }
                }
            } else if constexpr (std::is_same_v<T, vctl::controller::CmdKeys>) {
                using vctl::controller::InputAuthority;
                if (!c.ticket) {
                    result.ticket = authority.issue_ticket(c.epoch, now);
                    if (!result.ticket) result = {false, 409, "keys_unavailable"};
                } else {
                    const auto admission = authority.admit_keys(c, now);
                    if (admission == InputAuthority::Keys::Rejected) {
                        result = {false, 409, "stale_keys"};
                    } else if (admission == InputAuthority::Keys::Activity) {
                        const bool automatic = c.source == vctl::controller::InputSource::Auto;
                        const int throttle = automatic ? (c.mask == 3 ? 0 : 40) : (c.mask & 1 ? 40 : 0);
                        const int steering = automatic ? (c.mask == 1 ? 35 : (c.mask == 2 ? -35 : 0))
                                                       : (c.mask & 2 ? 35 : 0) - (c.mask & 4 ? 35 : 0);
                        if (throttle != state_machine.desired_throttle() ||
                            steering != state_machine.desired_steering()) tx.discard_unsent_control();
                        if (automatic) state_machine.handle_user_set(throttle, steering, now, false);
                        else state_machine.apply_gui_key_activity(throttle, steering, now);
                    }
                }
            } else if constexpr (std::is_same_v<T, vctl::controller::CmdSet>) {
                const bool neutral = c.throttle == 0 && c.steering == 0;
                const bool unchanged = c.throttle == state_machine.desired_throttle() &&
                                       c.steering == state_machine.desired_steering();
                if (c.epoch.has_value()) {
                    using namespace vctl::controller;
                    const auto op = state_machine.operator_state();
                    if (*c.epoch != authority.epoch()) {
                        result = {false, 409, "stale_epoch"};
                        return;
                    }
                    if (authority.sampled_source()) {
                        result = {false, 409, "authority_busy"};
                        return;
                    }
                    if ((op != OperatorState::ArmedWaitInput && op != OperatorState::Publishing) ||
                        (op == OperatorState::ArmedWaitInput && neutral)) {
                        result = {false, 409, "not_armed"};
                        return;
                    }
                    if (c.renewal && (!authority.active() || neutral || !unchanged)) {
                        result = {false, 409, "no_live_target"};
                        return;
                    }
                    const auto admit = authority.admit_set(c.source, *c.epoch, neutral, now);
                    if (admit == InputAuthority::Admit::StaleEpoch) {
                        result = {false, 409, "stale_epoch"};
                        return;
                    }
                    if (admit == InputAuthority::Admit::SourceBusy) {
                        result = {false, 409, "authority_busy"};
                        return;
                    }
                    if (c.renewal) {
                        result.code = "renewed";
                        return;
                    }
                } else {
                    authority.revoke();
                }
                // Dashboard WASD (web `set`) được tính là thao tác của người lái, giống CLI: giữ phím thì
                // không bị OPERATOR_IDLE STOP. Lease (InputAuthority) và watchdog 250 ms của Agent vẫn áp dụng.
                auto outcome = state_machine.handle_user_set(c.throttle, c.steering, now);
                if (!unchanged) tx.discard_unsent_control();
                if (outcome == vctl::controller::ControllerStateMachine::SetResult::AcceptedNewPublishing) {
                    std::cout << "[LÁI XE] Bắt đầu phát lệnh: Ga=" << c.throttle
                              << "%, Lái=" << c.steering << "° (tần số 20Hz)\n";
                    result.code = "publishing";
                } else if (outcome == vctl::controller::ControllerStateMachine::SetResult::AcceptedUpdatedSetpoint) {
                    std::cout << "[LÁI XE] Cập nhật: Ga=" << c.throttle
                              << "%, Lái=" << c.steering << "°\n";
                    result.code = "updated";
                } else {
                    std::cout << "[!] Xe đang bị khóa! Phải gõ 'unstop' và chờ xe xác nhận trước khi lái.\n";
                    result = {false, 409, "not_armed"};
                }
            }
        }, cmd);
        authority.observe(state_machine);
        result.epoch = authority.epoch();
        return result;
    };

    // ----- Web Drive (tùy chọn, --drive-port) -----
    vctl::controller::web::DriveServer drive;
    std::optional<vctl::controller::web::Api> drive_api;
    if (cfg.drive_port != 0) {
        if (!drive.start(cfg.drive_port)) {
            std::cerr << "[LỖI] Không mở được Web Drive trên 127.0.0.1:" << cfg.drive_port << ".\n";
            return 1;
        }
        vctl::controller::web::Config web_cfg;
        web_cfg.port = drive.port();
        web_cfg.token = cfg.drive_token;
        web_cfg.allow_origin = cfg.drive_allow_origin;
        drive_api.emplace(
            web_cfg,
            [&](const vctl::controller::Command& cmd) -> vctl::controller::web::ApplyResult {
                // Giống đường stdin: xử lý các mốc timeout đã đến hạn TRƯỚC khi áp dụng lệnh.
                const auto now = std::chrono::steady_clock::now();
                if (!service_timeouts(now)) return {false, 503, "session_closed"};
                auto result = apply_command(cmd, now);
                if (!running || !service_sequence_exhaustion()) return {false, 503, "session_closed"};
                return result;
            },
            [&]() -> std::string {
                // Các nhóm tách bạch (F07/F09): `intent` = ý định cục bộ của Controller (CHƯA phải xe đã nhận),
                // `vehicle_status` = VehicleStatus thật từ xe, `telemetry` = đo đạc thật từ xe. Mỗi nhóm có
                // `valid` và `age_ms` (đồng hồ monotonic); không có nhóm nào là bằng chứng "đã chấp hành" của nhóm khác.
                const auto now = SteadyClock::now();
                service_timeouts(now);
                std::string json = "{\"conn\":\"";
                json += conn_name(state_machine.connection_state());
                json += "\",\"peer\":\"";
                json += state_machine.peer_readiness() == vctl::controller::PeerReadiness::Online ? "online" : "offline";
                json += "\",\"op\":\"";
                json += op_name(state_machine.operator_state());
                json += "\",\"epoch\":" + std::to_string(authority.epoch());
                json += std::string(",\"keys_armed\":") +
                        (authority.sampled_source() == vctl::controller::InputSource::Manual ? "true" : "false");
                json += std::string(",\"stop_pending\":") + (tx.stop_pending() ? "true" : "false");
                json += ",\"source\":\"";
                json += !authority.active() ? "none"
                        : (authority.source() == vctl::controller::InputSource::Auto ? "auto" : "manual");
                json += "\",\"lease_ms\":" + std::to_string(authority.lease_ms());
                json += ",\"lease_remaining_ms\":" + std::to_string(authority.remaining_ms(now));
                json += ",\"idle_ms\":" + std::to_string(cfg.idle_ms);
                json += ",\"intent\":{\"throttle\":" + std::to_string(state_machine.desired_throttle()) +
                        ",\"steering\":" + std::to_string(state_machine.desired_steering()) +
                        ",\"publishing\":" + (state_machine.should_publish_control() ? "true" : "false") + "}";
                // Tương thích ngược với dashboard/test cũ.
                json += ",\"throttle\":" + std::to_string(state_machine.desired_throttle());
                json += ",\"steering\":" + std::to_string(state_machine.desired_steering());
                json += ",\"vehicle_status\":";
                if (latest_status.valid) {
                    json += "{\"valid\":true,\"control_mode\":" + std::to_string(latest_status.control_mode) +
                            ",\"reason\":" + std::to_string(latest_status.reason) +
                            ",\"age_ms\":" + std::to_string(age_ms(latest_status.received, now)) + "}";
                } else {
                    json += "{\"valid\":false}";
                }
                json += ",\"telemetry\":";
                if (latest_telemetry.valid) {
                    json += "{\"valid\":true,\"seq\":" + std::to_string(latest_telemetry.telemetry_seq) +
                            ",\"applied_throttle\":" + std::to_string(latest_telemetry.applied_throttle) +
                            ",\"applied_steering\":" + std::to_string(latest_telemetry.applied_steering) +
                            ",\"last_applied_control_seq\":" + std::to_string(latest_telemetry.last_applied_control_seq) +
                            ",\"age_ms\":" + std::to_string(age_ms(latest_telemetry.received, now)) + "}";
                } else {
                    json += "{\"valid\":false}";
                }
                json += "}";
                return json;
            });
        std::cout << "[WEB DRIVE] http://127.0.0.1:" << drive.port()
                  << "/  (API cần header X-VCTL-Token; không có token thì bị từ chối)\n";
    }

    // ----- Terminal UI (tùy chọn, --tui) -----
    // Mọi lệnh vẫn đi qua đúng cổng đã có: STOP/UNSTOP qua apply_command, setpoint qua state machine như `set`.
    // Terminal thường không báo nhả phím: "giữ phím" = lease có hạn chỉ được gia hạn bởi sự kiện phím mới.
    namespace tui_ns = vctl::controller::tui;
    tui_ns::KeyDecoder tui_decoder;
    tui_ns::DriveIntent tui_intent(std::chrono::milliseconds(cfg.input_lease_ms));
    tui_ns::CalibrationUiState tui_cal_state;
    tui_ns::CalibrationClient tui_cal_client;
    if (cfg.tui && cfg.cal_port != 0) {
        tui_cal_client.configure(cfg.cal_port, cfg.cal_token);
    }
    bool tui_quitting = false;
    SteadyClock::time_point tui_quit_deadline{}, tui_next_render{};
    std::optional<SteadyClock::time_point> tui_idle_sync_since;

    const bool tui_color = std::getenv("NO_COLOR") == nullptr;
    auto tui_render = [&](SteadyClock::time_point now) {
        tui_ns::ViewModel v;
        v.client_id = cfg.client_id;
        v.server = cfg.host + ":" + std::to_string(cfg.port);
        v.connection = conn_name(state_machine.connection_state());
        v.peer_online = state_machine.peer_readiness() == vctl::controller::PeerReadiness::Online;
        v.operator_state = op_name(state_machine.operator_state());
        v.status_valid = latest_status.valid;
        if (latest_status.valid) {
            v.status_mode = latest_status.control_mode;
            v.status_reason = latest_status.reason;
            v.status_age_ms = age_ms(latest_status.received, now);
        }
        v.telemetry_valid = latest_telemetry.valid;
        if (latest_telemetry.valid) {
            v.tel_seq = latest_telemetry.telemetry_seq;
            v.tel_throttle = latest_telemetry.applied_throttle;
            v.tel_steering = latest_telemetry.applied_steering;
            v.tel_control_seq = latest_telemetry.last_applied_control_seq;
            v.tel_age_ms = age_ms(latest_telemetry.received, now);
        }
        v.requested = {state_machine.desired_throttle(), state_machine.desired_steering()};
        v.power = tui_intent.power();
        v.direction = tui_intent.direction();
        v.lease_ms = cfg.input_lease_ms;
        v.ui_mode = tui_cal_state.mode;
        v.selected_motor = tui_cal_state.selected_motor;
        v.gains = tui_cal_state.confirmed_gains;
        v.desired_gains = tui_cal_state.desired_gains;
        v.cal_enabled = tui_cal_client.enabled();
        v.cal_connected = tui_cal_state.manager_connected;
        v.cal_device_confirmed = tui_cal_state.device_confirmed;
        v.cal_revision = tui_cal_state.revision;
        v.ble_state = tui_cal_state.ble_state;
        v.cal_apply_state = tui_cal_state.apply_state;
        v.cal_apply_error = tui_cal_state.apply_error;
        v.cal_save_state = tui_cal_state.save_state;
        v.cal_save_error = tui_cal_state.save_error;
        v.github_sync = tui_cal_state.github_sync;
        v.vm_sync = tui_cal_state.vm_sync;
        v.sync_error = tui_cal_state.sync_error;
        v.events.assign(tui->log().events().begin(), tui->log().events().end());
        const auto viewport = tui->terminal().dimensions();
        (void)tui->terminal().write_frame(tui_ns::render(v, viewport.columns, viewport.rows, tui_color));
    };

    const char* drive_trace_env = std::getenv("VCTL_DRIVE_TRACE");
    const bool drive_trace = tui && drive_trace_env && std::string_view(drive_trace_env) == "1";
    const vctl::DiagnosticOutput drive_output(drive_trace);
    auto tui_handle_key = [&](tui_ns::Key key, SteadyClock::time_point now) {
        using tui_ns::Key;
        if (tui_quitting) return;
        const bool in_cal = tui_cal_state.mode == tui_ns::UiMode::Calibration;
        // Rendering is capped at 10 Hz, including repeated keyboard input.
        // Key handling and control publication remain immediate.
        switch (key) {
            case Key::Stop:
                latest_telemetry.valid = false;
                tui_intent.clear();
                (void)apply_command(vctl::controller::CmdStop{}, now);
                break;
            case Key::ToggleCalibration: {
                const bool had_intent = tui_intent.live() ||
                    state_machine.desired_throttle() != 0 ||
                    state_machine.desired_steering() != 0;
                tui_intent.clear();
                if (had_intent) {
                    tx.discard_unsent_control();
                    (void)state_machine.handle_user_set(0, 0, now, false);
                }
                const auto next_mode = tui_cal_state.toggle_mode();
                std::cout << (next_mode == tui_ns::UiMode::Calibration
                              ? "[MODE] Switched to CALIBRATION\n"
                              : "[MODE] Switched to DRIVE\n");
                if (next_mode == tui_ns::UiMode::Drive && tui_cal_client.enabled() &&
                    tui_cal_state.github_sync == "PENDING") {
                    tui_cal_client.send_sync(false);
                }
                break;
            }
            case Key::DriveUp: case Key::DriveDown: case Key::DriveLeft: case Key::DriveRight:
            case Key::Up: case Key::Down: case Key::Left: case Key::Right: {
                if (in_cal && tui_ns::is_arrow(key)) {
                    // Calibration arrows adjust/select motors ONLY; never drive or refresh motion/idle leases.
                    if (key == Key::Left) tui_cal_state.select_prev();
                    else if (key == Key::Right) tui_cal_state.select_next();
                    else {
                        const int delta = (key == Key::Up) ? 1 : -1;
                        if (tui_cal_state.adjust_selected(delta) && tui_cal_client.enabled()) {
                            tui_cal_client.send_set(tui_cal_state);
                        }
                    }
                    break;
                }
                tui_intent.arrow(key, now);
                const auto axes = tui_intent.axes();
                if (axes.throttle != state_machine.desired_throttle() ||
                    axes.steering != state_machine.desired_steering()) tx.discard_unsent_control();
                // Fresh human key event: refreshes operator-idle; rejected (no effect) unless armed.
                state_machine.apply_gui_key_activity(static_cast<std::int16_t>(axes.throttle),
                                                     static_cast<std::int16_t>(axes.steering), now);
                if (drive_trace)
                    drive_output.line("[tui] arrow power=%d lease_ms=%u axes=%d,%d publishing=%d\n",
                                      tui_intent.power(), cfg.input_lease_ms, axes.throttle, axes.steering,
                                      int(state_machine.should_publish_control()));
                break;
            }
            case Key::Unstop:
                tui_intent.clear();   // after UNSTOP OK a NEW valid direction is required
                (void)apply_command(vctl::controller::CmdUnstop{}, now);
                break;
            case Key::PowerUp: case Key::PowerDown:
                if (latest_telemetry.valid && latest_telemetry.applied_throttle == 0 &&
                    latest_telemetry.applied_steering == 0 &&
                    age_ms(latest_telemetry.received, now) <= tui_ns::STALE_AFTER_MS &&
                    tui_intent.change_power(key)) std::cout << "[POWER] " << tui_intent.power() << "%\n";
                break;
            case Key::Quit:
                tui_intent.clear();
                (void)apply_command(vctl::controller::CmdStop{}, now);
                if (tui_cal_client.enabled() && tui_cal_state.github_sync == "PENDING") {
                    tui_cal_client.send_sync(false);
                }
                std::cout << "[Q] STOP queued; leaving as soon as it is sent.\n";
                tui_quitting = true;
                tui_quit_deadline = now + std::chrono::milliseconds(500);
                break;
        }
    };

    auto tui_service = [&](SteadyClock::time_point now) {
        tui_decoder.tick(now);
        if (state_machine.operator_state() == vctl::controller::OperatorState::Stopped) tui_intent.clear();
        if (tui_intent.tick(now)) {   // no fresh key event within the lease: neutral, NOT human activity
            if (drive_trace) drive_output.line("[tui] direction lease expired; requesting neutral\n");
            tx.discard_unsent_control();
            (void)state_machine.handle_user_set(0, 0, now, false);
        }
        if (tui_cal_client.enabled() && tui_cal_state.github_sync == "PENDING" &&
            state_machine.operator_state() == vctl::controller::OperatorState::Stopped &&
            !tui_intent.live()) {
            if (!tui_idle_sync_since) tui_idle_sync_since = now;
            else if (now - *tui_idle_sync_since >= std::chrono::seconds(3)) {
                tui_cal_client.send_sync(false);
                tui_idle_sync_since.reset();
            }
        } else {
            tui_idle_sync_since.reset();
        }
        if (tui_quitting && (tx.empty() || now >= tui_quit_deadline)) running = false;
        if (now >= tui_next_render) {
            tui_render(now);
            tui_next_render = now + std::chrono::milliseconds(100);
        }
    };

    if (!tui) print_help_menu();

    while (running && !g_stop_requested) {
        const auto now = std::chrono::steady_clock::now();

        // 1. Kiểm tra các mốc Timeout
        if (!service_timeouts(now)) break;
        if (tui) {
            tui_service(now);
            if (!running) break;
        }

        // 2. Gửi định kỳ 50ms khi đang PUBLISHING
        publication.synchronize(state_machine.should_publish_control(), now);
        if (publication.take_due(now) && tx.empty()) {
            auto ctrl = state_machine.create_control_state();
            if (!service_sequence_exhaustion()) break;
            if (ctrl) {
                if (drive_trace)
                    drive_output.line("[tui] CONTROL_STATE seq=%u axes=%d,%d\n",
                                      ctrl->control_seq, ctrl->throttle, ctrl->steering);
                queue_frame(*ctrl);
            }
        }
        if (tx.failed()) break;

        // 3. Chuẩn bị sự kiện poll
        // pfds[0] = stdin, pfds[1] = socket tới Server; Web Drive (nếu bật) nối thêm phía sau.
        std::vector<struct pollfd> pfds(2);
        pfds[0].fd = stdin_active ? STDIN_FILENO : -1;
        pfds[0].events = stdin_active ? POLLIN : 0;
        pfds[0].revents = 0;

        pfds[1].fd = sock.get();
        pfds[1].events = POLLIN;
        if (connecting || !tx.empty()) {
            pfds[1].events |= POLLOUT;
        }
        pfds[1].revents = 0;
        if (drive.enabled()) drive.append_pollfds(pfds);
        if (tui && tui_cal_client.enabled()) tui_cal_client.append_pollfd(pfds);

        // Hạn gần nhất giữa các mốc của state machine và hạn lease đầu vào Web Drive.
        auto next_deadline = state_machine.next_timeout_deadline();
        for (const auto& deadline : {authority.deadline(), tx_deadline, stop_deadline, web_arm_deadline}) {
            if (deadline && (!next_deadline || *deadline < *next_deadline)) next_deadline = deadline;
        }
        int wait_ms = publication.poll_timeout_ms(std::chrono::steady_clock::now(), next_deadline);
        // TUI: wake often enough for lease expiry, escape-sequence timeout and a steady redraw.
        if (tui && (wait_ms < 0 || wait_ms > 25)) wait_ms = 25;
        int poll_res = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), wait_ms);
        if (poll_res < 0) {
            if (errno == EINTR) continue;
            std::cerr << "Lỗi poll(): " << std::strerror(errno) << "\n";
            break;
        }

        const auto loop_now = std::chrono::steady_clock::now();
        // Độ sẵn sàng của poll không bao giờ được vượt qua hạn chót monotonic đã hết hạn.
        if (!service_timeouts(loop_now)) break;

        // 4. Đọc bàn phím người dùng (STDIN)
        if (stdin_active && (pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            char buf[256];
            ssize_t n = ::read(STDIN_FILENO, buf, sizeof(buf));
            if (n > 0 && tui) {
                std::vector<tui_ns::Key> keys;
                tui_decoder.feed(reinterpret_cast<const std::uint8_t*>(buf), static_cast<std::size_t>(n),
                                 std::chrono::steady_clock::now(), keys);
                for (const auto key : keys) {
                    if (!service_timeouts(std::chrono::steady_clock::now())) break;
                    tui_handle_key(key, std::chrono::steady_clock::now());
                    if (!service_sequence_exhaustion()) break;
                }
            } else if (n > 0) {
                stdin_buffer.append(buf, static_cast<std::size_t>(n));
                std::size_t nl_pos;
                while (running && (nl_pos = stdin_buffer.find('\n')) != std::string::npos) {
                    if (!service_timeouts(std::chrono::steady_clock::now())) break;
                    std::string line = stdin_buffer.substr(0, nl_pos);
                    stdin_buffer.erase(0, nl_pos + 1);

                    auto parsed = vctl::controller::parse_command(line);
                    if (!parsed.has_value()) {
                        continue;
                    }

                    if (std::holds_alternative<vctl::controller::ParseError>(*parsed)) {
                        std::cout << "[LỖI CÚ PHÁP] "
                                  << std::get<vctl::controller::ParseError>(*parsed).message << "\n";
                        continue;
                    }

                    const auto& cmd = std::get<vctl::controller::Command>(*parsed);
                    (void)apply_command(cmd, loop_now);
                    if (!service_sequence_exhaustion()) break;
                }
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                // Nhận EOF (Ctrl+D hoặc đóng pipe) hoặc lỗi không hồi phục:
                // Ngừng theo dõi STDIN ngay lập tức để tránh busy-loop 100% CPU.
                stdin_active = false;
                if (drive.enabled()) {
                    // Web Drive đang điều khiển: stdin đóng (vd. chạy nền) không phải lý do kết thúc phiên.
                    // Xe vẫn ở trạng thái an toàn hiện tại; STOP/idle do state machine quản lý như thường.
                    std::cout << "\n[STDIN] Đầu vào đã đóng (EOF). Tiếp tục chạy với Web Drive.\n";
                } else {
                    std::cout << "\n[STDIN] Đầu vào đã đóng (EOF). Dừng nhận lệnh và kết thúc phiên an toàn.\n";
                    auto stop_msg = state_machine.handle_user_stop(loop_now);
                    if (stop_msg.has_value()) {
                        queue_frame(*stop_msg);
                    }
                    running = false;
                }
            }
        }
        if (!running) break;

        // 5. Kết nối TCP hoàn tất
        if (connecting && (pfds[1].revents & (POLLOUT | POLLERR | POLLHUP))) {
            int err = 0;
            socklen_t len = sizeof(err);
            if (::getsockopt(sock.get(), SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err != 0) {
                std::cerr << "Lỗi kết nối Server: " << std::strerror(err) << "\n";
                break;
            }
            connecting = false;
            std::cout << "Đã kết nối thành công tới Server! Đang chờ câu hỏi xác thực (AuthChallenge)...\n";
            state_machine.on_tcp_connected(loop_now);
        }

        // 6. Nhận dữ liệu từ Socket (RX)
        // Xử lý các thay đổi vòng đời khi đọc được trước khi thực hiện tác vụ ghi ở lượt này.
        if (!connecting && (pfds[1].revents & POLLIN)) {
            auto io = vctl::net::recv_some(sock.get(), rx_buffer.data(), rx_buffer.size());
            if (io.status == vctl::net::IoStatus::Closed) {
                std::cout << "\nServer đã đóng kết nối (EOF).\n";
                break;
            } else if (io.status == vctl::net::IoStatus::Error) {
                std::cerr << "Lỗi đọc socket: " << std::strerror(io.system_error) << "\n";
                break;
            } else if (io.status == vctl::net::IoStatus::Progress) {
                auto parse_res = parser.feed(rx_buffer.data(), io.bytes,
                    [&](vctl::protocol::RawFrame&& frame) {
                        if (!running) return;
                        if (!service_timeouts(std::chrono::steady_clock::now())) return;
                        auto decoded = vctl::protocol::decode_payload(frame.message_type, frame.payload);
                        if (!std::holds_alternative<vctl::protocol::Message>(decoded)) {
                            std::cout << "[FRAME] Lỗi giải mã message type: "
                                      << static_cast<unsigned>(frame.message_type) << "\n";
                            return;
                        }

                        const auto& msg = std::get<vctl::protocol::Message>(decoded);
                        std::visit([&](auto&& m) {
                            using T = std::decay_t<decltype(m)>;
                            // Hướng và pha hợp lệ (F07/F09): Server/Xe -> Controller chỉ gồm AuthChallenge/AuthResult
                            // (khi đang xác thực) và PeerStatus/Telemetry/VehicleStatus/UnstopResult/Error (đã xác thực).
                            const auto phase = state_machine.connection_state();
                            const bool authenticating = phase == vctl::controller::ConnectionState::Authenticating;
                            const bool authenticated = phase == vctl::controller::ConnectionState::Authenticated;
                            constexpr bool pre_auth_msg = std::is_same_v<T, vctl::protocol::AuthChallenge> ||
                                                          std::is_same_v<T, vctl::protocol::AuthResult>;
                            constexpr bool app_msg = std::is_same_v<T, vctl::protocol::PeerStatus> ||
                                                     std::is_same_v<T, vctl::protocol::Telemetry> ||
                                                     std::is_same_v<T, vctl::protocol::VehicleStatus> ||
                                                     std::is_same_v<T, vctl::protocol::UnstopResult> ||
                                                     std::is_same_v<T, vctl::protocol::ErrorMessage>;
                            if constexpr (!pre_auth_msg && !app_msg) {
                                // Bản tin chỉ đi theo chiều Controller -> Server (CONTROL_STATE, STOP, UNSTOP, ...)
                                // không bao giờ hợp lệ khi nhận: vi phạm giao thức, đóng phiên (fail-safe).
                                std::cerr << "[GIAO THỨC] Bản tin sai chiều từ Server; đóng phiên an toàn.\n";
                                tx.fail();
                                sock.reset();
                                running = false;
                                return;
                            } else if (pre_auth_msg && !authenticating) {
                                std::cout << "[FRAME] Bỏ qua bản tin xác thực ngoài pha xác thực.\n";
                                return;
                            } else if (app_msg && !authenticated &&
                                       !(std::is_same_v<T, vctl::protocol::ErrorMessage> && authenticating)) {
                                // ERROR được phép cả trong pha xác thực (PROTOCOL §25.2: lỗi pre-auth rồi đóng).
                                std::cout << "[FRAME] Bỏ qua bản tin ứng dụng trước khi xác thực xong.\n";
                                return;
                            }

                            if constexpr (std::is_same_v<T, vctl::protocol::AuthChallenge>) {
                                if (auth_response_queued) { running = false; return; }
                                auth_response_queued = true;
                                std::cout << "[XÁC THỰC] Nhận nonce từ Server, đang tính HMAC...\n";
                                // Chuẩn bị client_id 32 bytes đệm 0 ở cuối
                                std::array<uint8_t, 32> id_field{};
                                std::memcpy(id_field.data(), cfg.client_id.data(),
                                            std::min(cfg.client_id.size(), id_field.size()));

                                // Dữ liệu ký: nonce[32] || client_id_field[32] = 64 bytes
                                std::array<uint8_t, 64> auth_data{};
                                std::memcpy(auth_data.data(), m.nonce.data(), 32);
                                std::memcpy(auth_data.data() + 32, id_field.data(), 32);

                                auto mac = vctl::crypto::hmac_sha256(
                                    cfg.psk.data(), cfg.psk.size(),
                                    auth_data.data(), auth_data.size());

                                vctl::protocol::AuthResponse resp;
                                resp.client_id_field = id_field;
                                resp.authenticator = mac;

                                queue_frame(resp);
                                std::cout << "[XÁC THỰC] AuthResponse queued.\n";
                            } else if constexpr (std::is_same_v<T, vctl::protocol::AuthResult>) {
                                if (!auth_response_queued || !tx.empty()) { running = false; return; }
                                if (m.result_code == 0) {
                                    state_machine.on_authenticated(loop_now);
                                    clear_vehicle_feedback();
                                    std::cout << "[XÁC THỰC THÀNH CÔNG] Đăng nhập với ID '"
                                              << cfg.client_id << "' thành công. Đang chờ xe...\n";
                                } else {
                                    std::cerr << "[XÁC THỰC THẤT BẠI] Mã lỗi từ Server: "
                                              << static_cast<unsigned>(m.result_code) << "\n";
                                    running = false;
                                }
                            } else if constexpr (std::is_same_v<T, vctl::protocol::PeerStatus>) {
                                if (m.peer_state > 1 || m.reason > 4 || (m.peer_state == 1 && m.reason != 1)) {
                                    std::cerr << "[GIAO THỨC] PEER_STATUS.peer_state ngoài {0,1}; đóng phiên an toàn.\n";
                                    tx.fail();
                                    sock.reset();
                                    running = false;
                                    return;
                                }
                                if (m.peer_state == 0 ||
                                    state_machine.peer_readiness() != vctl::controller::PeerReadiness::Online)
                                    clear_vehicle_feedback();
                                if (m.peer_state == 1) {
                                    state_machine.set_peer_readiness(vctl::controller::PeerReadiness::Online);
                                    std::cout << "\n[TRẠNG THÁI] Xe đã ONLINE! " << (tui ? "Nhấn R để mở khóa an toàn." : "Gõ 'unstop' để mở khóa an toàn.") << "\n";
                                } else {
                                    const bool live = tx.on_peer_offline();
                                    std::cout << "\n[TRẠNG THÁI] Xe đã OFFLINE! Tạm ngắt lệnh điều khiển.\n";
                                    if (!live) {
                                        sock.reset();
                                        running = false;
                                        std::cerr << "[OFFLINE TX] Partial control/UNSTOP retired; TCP session closed. "
                                                  << "Local STOPPED, desired (0,0); Vehicle STOP application is not confirmed.\n";
                                    }
                                }
                            } else if constexpr (std::is_same_v<T, vctl::protocol::Telemetry>) {
                                if (state_machine.peer_readiness() != vctl::controller::PeerReadiness::Online ||
                                    m.telemetry_seq <= latest_telemetry.telemetry_seq ||
                                    m.applied_throttle < -100 || m.applied_throttle > 100 ||
                                    m.applied_steering < -100 || m.applied_steering > 100) return;
                                latest_telemetry.valid = !tui ||
                                    state_machine.operator_state() != vctl::controller::OperatorState::Stopped ||
                                    (m.applied_throttle == 0 && m.applied_steering == 0);
                                latest_telemetry.received = SteadyClock::now();
                                latest_telemetry.telemetry_seq = static_cast<long long>(m.telemetry_seq);
                                latest_telemetry.applied_throttle = static_cast<long long>(m.applied_throttle);
                                latest_telemetry.applied_steering = static_cast<long long>(m.applied_steering);
                                latest_telemetry.last_applied_control_seq = static_cast<long long>(m.last_applied_control_seq);
                                // Web Drive: 20 dòng/giây/xe sẽ làm ngập log; trạng thái xem qua GET /api/status.
                                if (!drive.enabled() && !tui) {   // TUI vẽ telemetry tại chỗ, không nối từng mẫu
                                    std::cout << "[VIỄN TRẮC] seq=" << m.telemetry_seq
                                              << " | ga thực tế=" << m.applied_throttle
                                              << "% | lái thực tế=" << m.applied_steering
                                              << "° | lệnh khớp=" << m.last_applied_control_seq << "\n";
                                }
                            } else if constexpr (std::is_same_v<T, vctl::protocol::UnstopResult>) {
                                if (m.command_seq == 0 || m.result_code > 4) { running = false; return; }
                                auto outcome = state_machine.handle_unstop_result(m, std::chrono::steady_clock::now());
                                if (outcome == vctl::controller::ControllerStateMachine::UnstopResultOutcome::TimedOut) {
                                    close_unstop_timeout();
                                    return;
                                }
                                if (outcome == vctl::controller::ControllerStateMachine::UnstopResultOutcome::Armed) {
                                    authority.observe(state_machine);
                                    if (sampled_arm_pending) authority.arm_sampled(*sampled_arm_pending, SteadyClock::now());
                                    sampled_arm_pending.reset();
                                    std::cout << "\n[MỞ KHÓA THÀNH CÔNG] Xe đã ARMED!\n"
                                              << "                     " << (tui ? "Nhấn W/A/S/D hoặc phím mũi tên để bắt đầu lái!" : "Gõ 'set <ga> <lái>' để bắt đầu lái!") << "\n";
                                } else if (outcome == vctl::controller::ControllerStateMachine::UnstopResultOutcome::Rejected) {
                                    std::cout << "\n[MỞ KHÓA BỊ TỪ CHỐI] Xe báo lỗi (mã: "
                                              << static_cast<unsigned>(m.result_code)
                                              << "). Xe vẫn giữ khóa an toàn.\n";
                                }
                            } else if constexpr (std::is_same_v<T, vctl::protocol::VehicleStatus>) {
                                if (state_machine.peer_readiness() != vctl::controller::PeerReadiness::Online ||
                                    m.control_mode > 1 || m.reason > 6 || ((m.control_mode == 1) != (m.reason == 3))) {
                                    std::cout << "[FRAME] VEHICLE_STATUS ngoài miền enum; bỏ qua.\n";
                                    return;
                                }
                                if (m.control_mode == 0 && m.reason >= 4) latest_telemetry.valid = false;
                                latest_status.valid = true;
                                latest_status.control_mode = m.control_mode;
                                latest_status.reason = m.reason;
                                latest_status.received = SteadyClock::now();
                                // SAFE do dừng tường minh / quá hạn điều khiển / lỗi backend: ngừng phát điều khiển
                                // thường ngay (không tự arm lại, không tự tạo ACK STOP). WAITING_FOR_CONTROL(2) sau arm là bình thường.
                                if (m.control_mode == 0 && (m.reason == 4 || m.reason == 5 || m.reason == 6) &&
                                    state_machine.retire_after_vehicle_safe(m.reason == 6)) {
                                    if (!tx.retire_ordinary()) { sock.reset(); running = false; }
                                    std::cout << "[TRẠNG THÁI XE] Xe báo SAFE (lý do " << static_cast<unsigned>(m.reason)
                                              << "): ngừng phát điều khiển, cần arm lại.\n";
                                }
                                if (!drive.enabled()) {
                                    std::cout << "[TRẠNG THÁI XE] Chế độ: " << static_cast<unsigned>(m.control_mode)
                                              << " | Lý do: " << static_cast<unsigned>(m.reason) << "\n";
                                }
                            } else if constexpr (std::is_same_v<T, vctl::protocol::ErrorMessage>) {
                                if (m.error_code == 0 || m.error_code > 7) { running = false; return; }
                                std::cout << "[LỖI SERVER] Mã lỗi: " << static_cast<unsigned>(m.error_code)
                                          << " | Bản tin liên quan: " << static_cast<unsigned>(m.related_message_type) << "\n";
                            }
                        }, msg);
                        authority.observe(state_machine);
                    });

                if (parse_res.status != vctl::protocol::ParseStatus::Ok) {
                    std::cerr << "Lỗi cấu trúc framing: " << static_cast<int>(parse_res.status) << "\n";
                    break;
                }
            }
        }

        if (pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            std::cerr << "\nSocket gặp lỗi hoặc Server ngắt kết nối.\n";
            break;
        }
        if (!running) break;

        // Service local STOP before writing, after processing current peer lifecycle.
        if (drive.enabled() && drive_api) {
            drive.service(pfds, SteadyClock::now(), *drive_api);
            if (!running) break;
        }
        if (tui && tui_cal_client.enabled()) {
            tui_cal_client.service(pfds, SteadyClock::now(), tui_cal_state);
        }

        // 7. Gửi dữ liệu qua Socket (TX)
        if (!service_timeouts(std::chrono::steady_clock::now())) break;
        if (!connecting && !tx.empty() && (pfds[1].revents & POLLOUT)) {
            auto io = tx.send_one([&](const std::uint8_t* data, std::size_t size) {
                return vctl::net::send_some(sock.get(), data, size);
            }, [] { return std::chrono::steady_clock::now(); });
            if (io.status == vctl::net::IoStatus::Progress) tx_deadline = SteadyClock::now() + tx_budget;
            if (tx.failed()) {
                std::cerr << "Lỗi gửi socket: " << std::strerror(io.system_error) << "\n";
                std::cerr << "STOP delivery is unconfirmed; closing session.\n";
                break;
            }
        }
    }

    tx.fail();
    sock.reset();
    std::cout << "Controller closed; local STOPPED. Vehicle STOP application is not confirmed.\n";
    return 0;
}
