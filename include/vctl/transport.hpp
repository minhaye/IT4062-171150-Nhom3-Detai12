#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Primitive Linux/POSIX operations for already-nonblocking TCP sockets.
// Application owners maintain poll() interest, deadlines, sessions, queues.
namespace vctl::net {

enum class IoStatus {
    Progress,
    WouldBlock, // EAGAIN/EWOULDBLOCK
    Interrupted,// EINTR; caller retries in next bounded I/O step
    Closed,     // recv()==0 for RX
    Error
};

struct IoResult {
    IoStatus status = IoStatus::Error;
    std::size_t bytes = 0;
    int system_error = 0; // errno for Error; 0 otherwise
};

// One recv()/send() progress attempt. Both functions are nonblocking, never
// implement send-all/recv-all loops, and do not own the fd.
// Linux send_some() must suppress SIGPIPE (for example MSG_NOSIGNAL).
IoResult recv_some(int fd, std::uint8_t* buffer, std::size_t capacity) noexcept;
IoResult send_some(int fd, const std::uint8_t* data, std::size_t length) noexcept;

class UniqueFd {
public:
    UniqueFd() noexcept = default;
    explicit UniqueFd(int fd) noexcept;
    ~UniqueFd();

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&& other) noexcept;
    UniqueFd& operator=(UniqueFd&& other) noexcept;

    int get() const noexcept;
    explicit operator bool() const noexcept;
    int release() noexcept;            // caller takes fd ownership
    void reset(int fd = -1) noexcept;  // closes old fd, if any

private:
    int fd_ = -1;
};

// Carries at most ONE serialized frame and its local send offset.
// No queue or STOP/receipt policy is implemented here.
class TxCursor {
public:
    // Allowed only when empty or when no bytes of the current frame were sent.
    // Returns false for a frame that has already started sending.
    bool set_unsent_frame(std::vector<std::uint8_t> frame);
    const std::uint8_t* current_data() const noexcept;
    std::size_t remaining() const noexcept;
    bool started() const noexcept;
    bool empty() const noexcept;
    // Returns false when count exceeds remaining; on completion becomes empty.
    bool advance(std::size_t count) noexcept;
    void clear() noexcept; // only for teardown/cancel of an unsent frame

private:
    std::vector<std::uint8_t> frame_;
    std::size_t offset_ = 0;
};

} // namespace vctl::net
