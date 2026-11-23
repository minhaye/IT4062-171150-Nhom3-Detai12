// M3-A3: TCP router thử nghiệm. Giữ nguyên vctl-auth-server để regression M2.
// Không điều khiển phần cứng; Vehicle Agent vẫn tự chịu trách nhiệm SAFE.
#include "server/runtime/server_runtime.hpp"

#include <algorithm>
#include <iostream>

namespace {
namespace server = vctl::server;
using vctl::server_runtime::on_signal;
using vctl::server_runtime::run;

// Đọc toàn bộ chuỗi thành cổng 0–65535; chỉ cập nhật đầu ra nếu hợp lệ.
bool parse_port(const std::string& text, std::uint16_t& port) {
    if (text.empty() || !std::all_of(text.begin(), text.end(),
        [](char c) { return c >= '0' && c <= '9'; })) return false;
    try {
        std::size_t parsed = 0;
        const auto value = std::stoul(text, &parsed);
        if (parsed != text.size() || value > 65535) return false;
        port = static_cast<std::uint16_t>(value);
        return true;
    } catch (...) { return false; }
}

} // namespace

// Đọc tùy chọn/cấu hình, đăng ký tín hiệu dừng và khởi chạy router TCP thử nghiệm.
int main(int argc, char** argv) {
    std::string ip = "127.0.0.1";
    std::uint16_t port = 9000;
    std::string credentials_path;
    for (int i = 1; i < argc; ++i) {
        const std::string option(argv[i]);
        if (i + 1 >= argc) {
            std::cerr << "Usage: vctl-server --listen IPv4 --port PORT --pairs-file PATH\n"
                      << "Defaults: --listen 127.0.0.1 --port 9000; --pairs-file required\n";
            return 2;
        }
        const std::string value(argv[++i]);
        if (option == "--pairs-file") credentials_path = value;
        else if (option == "--listen") ip = value;
        else if (option == "--port") {
            if (!parse_port(value, port)) { std::cerr << "invalid port\n"; return 2; }
        } else { std::cerr << "unknown option\n"; return 2; }
    }
    if (credentials_path.empty()) { std::cerr << "--pairs-file PATH is required\n"; return 2; }
    server::CredentialMap credentials;
    std::string error;
    if (!server::load_credentials(credentials_path, credentials, error)) {
        std::cerr << "credentials error: " << error << '\n'; return 2;
    }
    struct sigaction action{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    (void)::sigaction(SIGTERM, &action, nullptr);
    (void)::sigaction(SIGINT, &action, nullptr);
    return run(ip, port, credentials);
}
