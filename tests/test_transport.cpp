#include "vctl/transport.hpp"

#include <cassert>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <iostream>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

using namespace vctl::net;

int main() {
    // UniqueFd di chuyển quyền sở hữu, không được đóng trùng.
    int pair1[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair1) == 0);
    const int original_fd = pair1[0];
    UniqueFd a(pair1[0]);
    UniqueFd b(std::move(a));
    assert(!a && b.get() == original_fd);
    UniqueFd c;
    c = std::move(b);
    assert(!b && c.get() == original_fd);
    const int handed_back = c.release();
    assert(!c && handed_back == original_fd);
    assert(::fcntl(handed_back, F_GETFD) >= 0);
    c.reset(handed_back);
    c.reset();
    assert(::fcntl(original_fd, F_GETFD) == -1 && errno == EBADF);
    UniqueFd other(pair1[1]);

    // Đối tác đã đóng, do đó recv() phải báo EOF (không phải WouldBlock).
    std::uint8_t received[32]{};
    assert(recv_some(other.get(), received, sizeof(received)).status == IoStatus::Closed);
    other.reset();

    int pair2[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair2) == 0);
    UniqueFd tx(pair2[0]), rx(pair2[1]);
    // WouldBlock chỉ xảy ra khi socket vẫn mở nhưng chưa có dữ liệu.
    assert(recv_some(rx.get(), received, sizeof(received)).status == IoStatus::WouldBlock);
    const int buffer_limit = 4096;
    assert(::setsockopt(tx.get(), SOL_SOCKET, SO_SNDBUF, &buffer_limit, sizeof(buffer_limit)) == 0);

    // Dữ liệu lớn cố ý lấp đầy socket buffer nhằm tái hiện partial send.
    std::vector<std::uint8_t> sample(1024 * 1024);
    for (std::size_t i = 0; i < sample.size(); ++i)
        sample[i] = static_cast<std::uint8_t>(i % 251);
    TxCursor cursor;
    assert(cursor.set_unsent_frame(sample));
    assert(!cursor.started());
    std::size_t total_recv = 0;
    std::size_t would_block = 0;
    std::size_t partial_count = 0;
    std::vector<std::uint8_t> collected;
    collected.reserve(sample.size());

    // Bước đầu chỉ gửi tới khi full buffer. Sau đó luân phiên drain RX/TX.
    for (int attempt = 0; attempt < 100000 && !cursor.empty(); ++attempt) {
        const auto before = cursor.remaining();
        const auto io = send_some(tx.get(), cursor.current_data(), before);
        if (io.status == IoStatus::Progress) {
            if (io.bytes < before) ++partial_count;
            assert(cursor.advance(io.bytes));
        } else {
            assert(io.status == IoStatus::WouldBlock || io.status == IoStatus::Interrupted);
            if (io.status == IoStatus::WouldBlock) ++would_block;
        }
        if (attempt == 0) {
            assert(cursor.started());
            assert(!cursor.set_unsent_frame({1,2,3})); // Không splice partial frame.
            assert(!cursor.advance(cursor.remaining() + 1));
        }
        if (attempt < 4) continue; // Đợi socket đầy, bảo đảm quan sát WouldBlock.
        for (int drain = 0; drain < 4; ++drain) {
            const auto r = recv_some(rx.get(), received, sizeof(received));
            if (r.status != IoStatus::Progress) break;
            collected.insert(collected.end(), received, received + r.bytes);
            total_recv += r.bytes;
        }
    }
    assert(cursor.empty() && would_block > 0 && partial_count > 0);
    assert(cursor.current_data() == nullptr && !cursor.started());
    for (int attempt = 0; total_recv < sample.size() && attempt < 200000; ++attempt) {
        const auto r = recv_some(rx.get(), received, sizeof(received));
        if (r.status == IoStatus::WouldBlock || r.status == IoStatus::Interrupted) continue;
        assert(r.status == IoStatus::Progress);
        collected.insert(collected.end(), received, received + r.bytes);
        total_recv += r.bytes;
    }
    assert(total_recv == sample.size() && collected == sample);
    tx.reset();
    assert(recv_some(rx.get(), received, sizeof(received)).status == IoStatus::Closed);

    // send lên socket đã bị đóng: trả Error thay vì SIGPIPE giết process.
    int pair3[2];
    assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair3) == 0);
    UniqueFd broken(pair3[0]);
    ::close(pair3[1]);
    const std::uint8_t byte = 0xAA;
    const auto error = send_some(broken.get(), &byte, 1);
    assert(error.status == IoStatus::Error);
    assert(error.system_error == EPIPE || error.system_error == ECONNRESET);
    assert(send_some(-1, &byte, 1).status == IoStatus::Error);
    std::cout << "PASS M1 transport: RAII, partial send, WouldBlock, byte integrity, EOF, SIGPIPE\n";
}
