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
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "command.hpp"
#include "hmac_sha256.hpp"
#include "state_machine.hpp"
#include "tx_scheduler.hpp"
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
    std::array<uint8_t, 32> psk{};
};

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
        << "  --help                     Xem hướng dẫn này\n"
        << "\n"
        << "Biến môi trường:\n"
        << "  VCTL_PSK_HEX               Mật khẩu 64 ký tự hex (32 raw bytes)\n"
        << "                             Ví dụ: export VCTL_PSK_HEX=aabbcc...\n";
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
            try {
                long p = std::stol(argv[++i]);
                if (p < 1 || p > 65535) throw std::out_of_range("");
                cfg.port = static_cast<uint16_t>(p);
            } catch (...) {
                std::cerr << "[LỖI] --port phải là số từ 1 đến 65535.\n";
                return false;
            }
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
            try {
                long ms = std::stol(argv[++i]);
                if (ms <= 0) throw std::out_of_range("");
                cfg.idle_ms = static_cast<uint32_t>(ms);
            } catch (...) {
                std::cerr << "[LỖI] --operator-idle-ms phải là số nguyên dương.\n";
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
    vctl::controller::ControllerTx tx(state_machine);

    std::string stdin_buffer;
    std::vector<std::uint8_t> rx_buffer(1024);

    vctl::controller::ControllerPublicationSchedule publication;
    bool running = true;
    bool stdin_active = true;
    auto queue_frame = [&](const vctl::protocol::Message& message) {
        if (!tx.enqueue(message)) {
            std::cerr << "[TX] Cannot retain required frame; closing session. STOP delivery is unconfirmed.\n";
            tx.fail();
            sock.reset();
            running = false;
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
        auto timeouts = state_machine.check_timeouts(now);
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

    print_help_menu();

    while (running && !g_stop_requested) {
        const auto now = std::chrono::steady_clock::now();

        // 1. Kiểm tra các mốc Timeout
        if (!service_timeouts(now)) break;

        // 2. Gửi định kỳ 50ms khi đang PUBLISHING
        publication.synchronize(state_machine.should_publish_control(), now);
        if (publication.take_due(now) && tx.empty()) {
            auto ctrl = state_machine.create_control_state();
            if (!service_sequence_exhaustion()) break;
            if (ctrl) queue_frame(*ctrl);
        }
        if (tx.failed()) break;

        // 3. Chuẩn bị sự kiện poll
        struct pollfd pfds[2];
        pfds[0].fd = stdin_active ? STDIN_FILENO : -1;
        pfds[0].events = stdin_active ? POLLIN : 0;
        pfds[0].revents = 0;

        pfds[1].fd = sock.get();
        pfds[1].events = POLLIN;
        if (connecting || !tx.empty()) {
            pfds[1].events |= POLLOUT;
        }
        pfds[1].revents = 0;

        const int wait_ms = publication.poll_timeout_ms(std::chrono::steady_clock::now(),
                                                       state_machine.next_timeout_deadline());
        int poll_res = ::poll(pfds, 2, wait_ms);
        if (poll_res < 0) {
            if (errno == EINTR) continue;
            std::cerr << "Lỗi poll(): " << std::strerror(errno) << "\n";
            break;
        }

        const auto loop_now = std::chrono::steady_clock::now();
        // poll readiness must never outrank an expired monotonic deadline.
        if (!service_timeouts(loop_now)) break;

        // 4. Đọc bàn phím người dùng (STDIN)
        if (stdin_active && (pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            char buf[256];
            ssize_t n = ::read(STDIN_FILENO, buf, sizeof(buf));
            if (n > 0) {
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
                    std::visit([&](auto&& c) {
                        using T = std::decay_t<decltype(c)>;
                        if constexpr (std::is_same_v<T, vctl::controller::CmdHelp>) {
                            print_help_menu();
                        } else if constexpr (std::is_same_v<T, vctl::controller::CmdQuit>) {
                            std::cout << "Đang thoát chương trình...\n";
                            running = false;
                        } else if constexpr (std::is_same_v<T, vctl::controller::CmdStop>) {
                            auto stop_msg = state_machine.handle_user_stop(loop_now);
                            std::cout << "[STOP] Local STOPPED, desired control neutral; Vehicle STOP delivery unconfirmed.\n";
                            if (stop_msg.has_value()) {
                                queue_frame(*stop_msg);
                            }
                        } else if constexpr (std::is_same_v<T, vctl::controller::CmdUnstop>) {
                            if (!state_machine.can_unstop()) {
                                if (state_machine.peer_readiness() != vctl::controller::PeerReadiness::Online) {
                                    std::cout << "[!] Không thể mở khóa: Xe đang OFFLINE.\n";
                                } else if (state_machine.operator_state() != vctl::controller::OperatorState::Stopped) {
                                    std::cout << "[!] Xe không ở trạng thái STOPPED.\n";
                                } else {
                                    std::cout << "[!] Chưa xác thực xong với Server.\n";
                                }
                            } else {
                                auto unstop_msg = state_machine.handle_user_unstop(loop_now);
                                if (unstop_msg.has_value()) {
                                    std::cout << "[UNSTOP] Đã gửi yêu cầu mở khóa (seq="
                                              << unstop_msg->command_seq << "). Đang chờ phản hồi...\n";
                                    queue_frame(*unstop_msg);
                                }
                            }
                        } else if constexpr (std::is_same_v<T, vctl::controller::CmdSet>) {
                            auto outcome = state_machine.handle_user_set(c.throttle, c.steering, loop_now);
                            if (outcome == vctl::controller::ControllerStateMachine::SetResult::AcceptedNewPublishing) {
                                std::cout << "[LÁI XE] Bắt đầu phát lệnh: Ga=" << c.throttle
                                          << "%, Lái=" << c.steering << "° (tần số 20Hz)\n";
                            } else if (outcome == vctl::controller::ControllerStateMachine::SetResult::AcceptedUpdatedSetpoint) {
                                std::cout << "[LÁI XE] Cập nhật: Ga=" << c.throttle
                                          << "%, Lái=" << c.steering << "°\n";
                            } else {
                                std::cout << "[!] Xe đang bị khóa! Phải gõ 'unstop' và chờ xe xác nhận trước khi lái.\n";
                            }
                        }
                    }, cmd);
                    if (!service_sequence_exhaustion()) break;
                }
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                // Nhận EOF (Ctrl+D hoặc đóng pipe) hoặc lỗi không hồi phục:
                // Ngừng theo dõi STDIN ngay lập tức để tránh busy-loop 100% CPU.
                stdin_active = false;
                std::cout << "\n[STDIN] Đầu vào đã đóng (EOF). Dừng nhận lệnh và kết thúc phiên an toàn.\n";
                auto stop_msg = state_machine.handle_user_stop(loop_now);
                if (stop_msg.has_value()) {
                    queue_frame(*stop_msg);
                }
                running = false;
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
        // Process readable lifecycle changes before this pass's writable work.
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

                            if constexpr (std::is_same_v<T, vctl::protocol::AuthChallenge>) {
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
                                if (m.result_code == 0) {
                                    state_machine.on_authenticated(loop_now);
                                    std::cout << "[XÁC THỰC THÀNH CÔNG] Đăng nhập với ID '"
                                              << cfg.client_id << "' thành công. Đang chờ xe...\n";
                                } else {
                                    std::cerr << "[XÁC THỰC THẤT BẠI] Mã lỗi từ Server: "
                                              << static_cast<unsigned>(m.result_code) << "\n";
                                    running = false;
                                }
                            } else if constexpr (std::is_same_v<T, vctl::protocol::PeerStatus>) {
                                if (m.peer_state == 1) {
                                    state_machine.set_peer_readiness(vctl::controller::PeerReadiness::Online);
                                    std::cout << "\n[TRẠNG THÁI] Xe đã ONLINE! Gõ 'unstop' để mở khóa an toàn.\n";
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
                                std::cout << "[VIỄN TRẮC] seq=" << m.telemetry_seq
                                          << " | ga thực tế=" << m.applied_throttle
                                          << "% | lái thực tế=" << m.applied_steering
                                          << "° | lệnh khớp=" << m.last_applied_control_seq << "\n";
                            } else if constexpr (std::is_same_v<T, vctl::protocol::UnstopResult>) {
                                auto outcome = state_machine.handle_unstop_result(m, std::chrono::steady_clock::now());
                                if (outcome == vctl::controller::ControllerStateMachine::UnstopResultOutcome::TimedOut) {
                                    close_unstop_timeout();
                                    return;
                                }
                                if (outcome == vctl::controller::ControllerStateMachine::UnstopResultOutcome::Armed) {
                                    std::cout << "\n[MỞ KHÓA THÀNH CÔNG] Xe đã ARMED!\n"
                                              << "                     Gõ 'set <ga> <lái>' để bắt đầu lái!\n";
                                } else if (outcome == vctl::controller::ControllerStateMachine::UnstopResultOutcome::Rejected) {
                                    std::cout << "\n[MỞ KHÓA BỊ TỪ CHỐI] Xe báo lỗi (mã: "
                                              << static_cast<unsigned>(m.result_code)
                                              << "). Xe vẫn giữ khóa an toàn.\n";
                                }
                            } else if constexpr (std::is_same_v<T, vctl::protocol::VehicleStatus>) {
                                std::cout << "[TRẠNG THÁI XE] Chế độ: " << static_cast<unsigned>(m.control_mode)
                                          << " | Lý do: " << static_cast<unsigned>(m.reason) << "\n";
                            } else if constexpr (std::is_same_v<T, vctl::protocol::ErrorMessage>) {
                                std::cout << "[LỖI SERVER] Mã lỗi: " << static_cast<unsigned>(m.error_code)
                                          << " | Bản tin liên quan: " << static_cast<unsigned>(m.related_message_type) << "\n";
                            }
                        }, msg);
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

        // 7. Gửi dữ liệu qua Socket (TX)
        if (!service_timeouts(std::chrono::steady_clock::now())) break;
        if (!connecting && !tx.empty() && (pfds[1].revents & POLLOUT)) {
            auto io = tx.send_one([&](const std::uint8_t* data, std::size_t size) {
                return vctl::net::send_some(sock.get(), data, size);
            }, [] { return std::chrono::steady_clock::now(); });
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
