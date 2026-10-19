#include "vctl/transport.hpp"

#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace vctl::net {
namespace {
IoResult io_error() noexcept {
    if (errno == EAGAIN || errno == EWOULDBLOCK) return {IoStatus::WouldBlock, 0, 0};
    if (errno == EINTR) return {IoStatus::Interrupted, 0, 0};
    return {IoStatus::Error, 0, errno};
}
} // namespace

IoResult recv_some(int fd, std::uint8_t* buffer, std::size_t capacity) noexcept {
    if (!buffer || capacity == 0) return {IoStatus::Error, 0, EINVAL};
    const auto count = ::recv(fd, buffer, capacity, MSG_DONTWAIT);
    if (count > 0) return {IoStatus::Progress, static_cast<std::size_t>(count), 0};
    if (count == 0) return {IoStatus::Closed, 0, 0};
    return io_error();
}

IoResult send_some(int fd, const std::uint8_t* data, std::size_t length) noexcept {
    if (!data || length == 0) return {IoStatus::Error, 0, EINVAL};
    // MSG_NOSIGNAL: peer đóng socket không làm chết process vì SIGPIPE.
    const auto count = ::send(fd, data, length, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (count > 0) return {IoStatus::Progress, static_cast<std::size_t>(count), 0};
    if (count == 0) return {IoStatus::Error, 0, EIO}; // Nonzero length nhưng không có tiến triển.
    return io_error();
}

UniqueFd::UniqueFd(int fd) noexcept : fd_(fd) {}
UniqueFd::~UniqueFd() { reset(); }
UniqueFd::UniqueFd(UniqueFd&& other) noexcept : fd_(other.release()) {}
UniqueFd& UniqueFd::operator=(UniqueFd&& other) noexcept {
    if (this != &other) reset(other.release());
    return *this;
}
int UniqueFd::get() const noexcept { return fd_; }
UniqueFd::operator bool() const noexcept { return fd_ >= 0; }
int UniqueFd::release() noexcept { return std::exchange(fd_, -1); }
void UniqueFd::reset(int fd) noexcept {
    if (fd_ == fd) return;
    if (fd_ >= 0) ::close(fd_);
    fd_ = fd;
}

bool TxCursor::set_unsent_frame(std::vector<std::uint8_t> frame) {
    if (started() || frame.empty()) return false;
    frame_ = std::move(frame);
    offset_ = 0;
    return true;
}
const std::uint8_t* TxCursor::current_data() const noexcept {
    return empty() ? nullptr : frame_.data() + offset_;
}
std::size_t TxCursor::remaining() const noexcept { return frame_.size() - offset_; }
bool TxCursor::started() const noexcept { return offset_ > 0; }
bool TxCursor::empty() const noexcept { return frame_.empty(); }
bool TxCursor::advance(std::size_t count) noexcept {
    if (count > remaining()) return false;
    offset_ += count;
    if (offset_ == frame_.size()) clear();
    return true;
}
void TxCursor::clear() noexcept {
    // Chỉ dùng khi hủy frame chưa gửi byte nào hoặc đang teardown connection.
    frame_.clear();
    offset_ = 0;
}

} // namespace vctl::net
