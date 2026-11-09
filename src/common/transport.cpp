#include "vctl/transport.hpp"

#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace vctl::net {
namespace {
// Đổi errno thành trạng thái tạm chờ, bị ngắt hoặc lỗi I/O thực sự.
IoResult io_error() noexcept {
    if (errno == EAGAIN || errno == EWOULDBLOCK) return {IoStatus::WouldBlock, 0, 0};
    if (errno == EINTR) return {IoStatus::Interrupted, 0, 0};
    return {IoStatus::Error, 0, errno};
}
} // namespace

// Thử nhận một lần không chặn; trả số byte, EOF hoặc trạng thái lỗi.
IoResult recv_some(int fd, std::uint8_t* buffer, std::size_t capacity) noexcept {
    if (!buffer || capacity == 0) return {IoStatus::Error, 0, EINVAL};
    const auto count = ::recv(fd, buffer, capacity, MSG_DONTWAIT);
    if (count > 0) return {IoStatus::Progress, static_cast<std::size_t>(count), 0};
    if (count == 0) return {IoStatus::Closed, 0, 0};
    return io_error();
}

// Thử gửi một lần không chặn và không phát SIGPIPE; có thể chỉ gửi một phần.
IoResult send_some(int fd, const std::uint8_t* data, std::size_t length) noexcept {
    if (!data || length == 0) return {IoStatus::Error, 0, EINVAL};
    // MSG_NOSIGNAL: peer đóng socket không làm chết process vì SIGPIPE.
    const auto count = ::send(fd, data, length, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (count > 0) return {IoStatus::Progress, static_cast<std::size_t>(count), 0};
    if (count == 0) return {IoStatus::Error, 0, EIO}; // Nonzero length nhưng không có tiến triển.
    return io_error();
}

// Nhận quyền sở hữu fd được truyền vào.
UniqueFd::UniqueFd(int fd) noexcept : fd_(fd) {}
// Đóng fd còn sở hữu khi đối tượng bị hủy.
UniqueFd::~UniqueFd() { reset(); }
// Chuyển quyền sở hữu fd từ đối tượng nguồn và để nguồn rỗng.
UniqueFd::UniqueFd(UniqueFd&& other) noexcept : fd_(other.release()) {}
// Đóng fd cũ rồi nhận fd từ nguồn, trừ trường hợp tự gán.
UniqueFd& UniqueFd::operator=(UniqueFd&& other) noexcept {
    if (this != &other) reset(other.release());
    return *this;
}
// Trả fd hiện tại mà không chuyển quyền sở hữu.
int UniqueFd::get() const noexcept { return fd_; }
// Cho biết đối tượng có đang giữ fd hợp lệ hay không.
UniqueFd::operator bool() const noexcept { return fd_ >= 0; }
// Trả fd và bỏ quyền sở hữu mà không đóng fd đó.
int UniqueFd::release() noexcept { return std::exchange(fd_, -1); }
// Đóng fd đang giữ trước khi nhận fd mới; giữ nguyên nếu hai fd giống nhau.
void UniqueFd::reset(int fd) noexcept {
    if (fd_ == fd) return;
    if (fd_ >= 0) ::close(fd_);
    fd_ = fd;
}

// Cài khung không rỗng khi chưa gửi byte nào; từ chối thay khung đang gửi dở.
bool TxCursor::set_unsent_frame(std::vector<std::uint8_t> frame) {
    if (started() || frame.empty()) return false;
    frame_ = std::move(frame);
    offset_ = 0;
    return true;
}
// Trả vị trí byte tiếp theo cần gửi, hoặc nullptr nếu không còn khung.
const std::uint8_t* TxCursor::current_data() const noexcept {
    return empty() ? nullptr : frame_.data() + offset_;
}
// Trả số byte chưa gửi của khung hiện tại.
std::size_t TxCursor::remaining() const noexcept { return frame_.size() - offset_; }
// Cho biết khung đã có byte được gửi và không còn được thay thế.
bool TxCursor::started() const noexcept { return offset_ > 0; }
// Cho biết hiện không có khung chờ gửi.
bool TxCursor::empty() const noexcept { return frame_.empty(); }
// Tiến con trỏ theo số byte đã gửi thực tế; xóa khung khi hoàn tất.
// Trả false nếu số byte vượt quá phần còn lại.
bool TxCursor::advance(std::size_t count) noexcept {
    if (count > remaining()) return false;
    offset_ += count;
    if (offset_ == frame_.size()) clear();
    return true;
}
// Xóa khung và đặt lại vị trí gửi; không dùng để thay khung dở trên luồng sống.
void TxCursor::clear() noexcept {
    // Chỉ dùng khi hủy frame chưa gửi byte nào hoặc đang teardown connection.
    frame_.clear();
    offset_ = 0;
}

} // namespace vctl::net
