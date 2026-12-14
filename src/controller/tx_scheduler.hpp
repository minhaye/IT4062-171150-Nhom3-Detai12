#pragma once

// Bộ lập lịch gửi gói tin nội bộ của Controller; bản thân TxCursor không chứa chính sách sự kiện/STOP.
#include <algorithm>
#include <cerrno>
#include <deque>
#include <utility>

#include "state_machine.hpp"
#include "vctl/transport.hpp"

namespace vctl::controller {

// Mỗi phiên phát lệnh (Publishing) chỉ có một lịch trình đơn điệu chuẩn, không dùng hàng đợi FIFO cho ControlState.
// Các nhịp bị lỡ sẽ được bỏ qua trong O(1), kể cả khi TX bắt buộc/gửi dở làm nghẽn việc lấy mẫu.
// Lượt chạy trễ chỉ lấy mẫu một lần mới nhất; không bao giờ phát lại các snapshot cũ đã lỡ.
class ControllerPublicationSchedule {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds period{50};

    void synchronize(bool publishing, Clock::time_point now) {
        if (!publishing) deadline_.reset();
        else if (!deadline_) deadline_ = now + period;
    }

    bool take_due(Clock::time_point now) {
        if (!deadline_ || now < *deadline_) return false;
        *deadline_ += period * ((now - *deadline_) / period + 1);
        return true;
    }

    int poll_timeout_ms(Clock::time_point now,
                        std::optional<Clock::time_point> other_deadline) const {
        auto deadline = other_deadline;
        if (deadline_ && (!deadline || *deadline_ < *deadline)) deadline = deadline_;
        if (!deadline) return 25; // Giữ giới hạn tối đa 25ms để kịp xử lý tín hiệu.
        if (*deadline <= now) return 0;
        // Làm tròn LÊN: thời gian còn lại dưới 1ms không được tạo timeout = 0 gây quay CPU.
        const auto wait = std::chrono::ceil<std::chrono::milliseconds>(*deadline - now).count();
        return static_cast<int>(std::min<decltype(wait)>(25, wait));
    }

private:
    std::optional<Clock::time_point> deadline_;
};

class ControllerTx {
public:
    static constexpr std::size_t event_limit = 16; // Không tính frame hiện tại đang gửi.

    explicit ControllerTx(ControllerStateMachine& state) : state_(state) {}

    bool empty() const noexcept { return cursor_.empty() && events_.empty(); }
    bool failed() const noexcept { return failed_; }
    std::size_t queued_events() const noexcept { return events_.size(); }
    bool stop_pending() const noexcept {
        return (!cursor_.empty() && current_kind_ == Kind::Stop) ||
               std::any_of(events_.begin(), events_.end(),
                           [](const Frame& frame) { return frame.kind == Kind::Stop; });
    }

    void discard_unsent_control() noexcept {
        if (current_kind_ == Kind::Control && !cursor_.started()) cursor_.clear();
    }

    // A fresh relevant SAFE event invalidates ordinary work and a canceled arm.
    // If an obsolete frame is already started, retire the entire stream.
    bool retire_ordinary() {
        if (!cursor_.empty() && (current_kind_ == Kind::Control || current_kind_ == Kind::Unstop)) {
            if (cursor_.started()) {
                fail();
                return false;
            }
            cursor_.clear();
        }
        events_.erase(std::remove_if(events_.begin(), events_.end(),
            [](const Frame& frame) { return frame.kind == Kind::Unstop; }), events_.end());
        select_next();
        return true;
    }

    // OFFLINE là điểm dừng cục bộ và ranh giới kết thúc TX, không phải phiên Controller mới.
    // Không bao giờ tua ngược bộ đếm sequence dùng chung.
    // Trả về false nghĩa là lỗi kết thúc phiên: bên gọi BẮT BUỘC phải đóng socket.
    bool on_peer_offline() {
        state_.set_peer_readiness(PeerReadiness::Offline);
        if (failed_) return false;
        const auto stale = [](Kind kind) {
            return kind == Kind::Control || kind == Kind::Unstop;
        };
        if (!cursor_.empty() && stale(current_kind_)) {
            if (cursor_.started()) {
                // Nếu gửi nốt lệnh lái/UNSTOP cũ có thể lọt sang xe mới thay thế.
                // Không cắt ngang rồi chạy tiếp; đóng toàn bộ luồng.
                fail();
                return false;
            }
            cursor_.clear(); // Chính xác 0 byte đã đi vào luồng mạng.
        }
        events_.erase(std::remove_if(events_.begin(), events_.end(),
            [&](const Frame& pending) { return stale(pending.kind); }), events_.end());
        // Các lệnh STOP/sự kiện bắt buộc đã nhận trước đó vẫn giữ thứ tự FIFO,
        // bao gồm cả STOP đang gửi dở. Trạng thái OFFLINE không tự sinh STOP mới.
        select_next();
        return true;
    }

    // Các lệnh lái thông thường không có hàng đợi FIFO hay snapshot chờ: lấy mẫu lại ở
    // nhịp tiếp theo khi TX đã rỗng. Không bao giờ giữ lại lệnh chạy sau STOP.
    bool enqueue(const vctl::protocol::Message& message) {
        if (state_.sequence_exhausted()) fail();
        if (failed_) return false;
        const bool control = std::holds_alternative<vctl::protocol::ControlState>(message);
        if (control && (!state_.should_publish_control() || !empty())) return false;
        if (std::holds_alternative<vctl::protocol::Unstop>(message) &&
            (state_.connection_state() != ConnectionState::Authenticated ||
             state_.peer_readiness() != PeerReadiness::Online)) return false;

        auto encoded = vctl::protocol::encode_frame(message);
        if (!std::holds_alternative<std::vector<std::uint8_t>>(encoded)) {
            fail();
            return false;
        }
        Frame frame{std::get<std::vector<std::uint8_t>>(std::move(encoded)), Kind::Event, 0};
        if (control) frame.kind = Kind::Control;
        if (const auto* unstop = std::get_if<vctl::protocol::Unstop>(&message)) {
            frame.kind = Kind::Unstop;
            frame.unstop_seq = unstop->command_seq;
        }
        if (std::holds_alternative<vctl::protocol::Stop>(message)) {
            frame.kind = Kind::Stop;
            // Lệnh STOP hủy UNSTOP chưa gửi byte nào, nhưng không bao giờ hủy STOP/sự kiện trước đó.
            // UNSTOP đã gửi dở phải gửi nốt; kết quả của nó sau khi bị hủy sẽ không thể mở khóa xe.
            if (!cursor_.started() && (current_kind_ == Kind::Control ||
                                      current_kind_ == Kind::Unstop)) {
                cursor_.clear();
            }
            events_.erase(std::remove_if(events_.begin(), events_.end(),
                [](const Frame& pending) { return pending.kind == Kind::Unstop; }), events_.end());
        }
        if (cursor_.empty() && events_.empty()) {
            install(std::move(frame));
        } else {
            if (events_.size() == event_limit) {
                fail(); // Các sự kiện bắt buộc KHÔNG được phép bỏ rơi/gộp trong im lặng.
                return false;
            }
            events_.push_back(std::move(frame));
            select_next();
        }
        return true;
    }

    // Thực hiện đúng một lần gửi non-blocking mỗi vòng lặp. Test có thể truyền hàm giả lập
    // số byte/lỗi; bản chạy thật dùng hàm send_some dùng chung.
    template <typename Send>
    vctl::net::IoResult send_one(Send&& send, std::chrono::steady_clock::time_point now) {
        return send_one(std::forward<Send>(send), [now] { return now; });
    }

    // Bản chạy thật lấy mốc thời gian SAU KHI lần gửi cuối cùng thành công trả về.
    // Hàm overload nhận thời gian cố định ở trên giúp test syscall xác định dễ dàng.
    template <typename Send, typename Now>
    vctl::net::IoResult send_one(Send&& send, Now&& now) {
        if (state_.sequence_exhausted()) fail();
        if (failed_) return {vctl::net::IoStatus::Error, 0, EIO};
        select_next();
        if (cursor_.empty()) return {vctl::net::IoStatus::WouldBlock, 0, 0};
        auto io = send(cursor_.current_data(), cursor_.remaining());
        if (io.status == vctl::net::IoStatus::Progress) {
            if (io.bytes == 0 || !cursor_.advance(io.bytes)) {
                fail();
                return {vctl::net::IoStatus::Error, 0, EIO};
            }
            if (cursor_.empty()) {
                if (current_kind_ == Kind::Unstop) {
                    state_.mark_unstop_fully_sent(current_unstop_seq_, now());
                }
                select_next();
            }
        } else if (io.status == vctl::net::IoStatus::Error ||
                   io.status == vctl::net::IoStatus::Closed) {
            fail();
        }
        return io;
    }

    // Chỉ dùng khi đóng luồng: bên gọi phải đóng socket, không bao giờ dùng tiếp luồng này.
    void fail() {
        failed_ = true;
        state_.on_disconnected();
        cursor_.clear();
        events_.clear();
    }

private:
    enum class Kind { Event, Control, Unstop, Stop };
    struct Frame {
        std::vector<std::uint8_t> bytes;
        Kind kind;
        std::uint32_t unstop_seq;
    };

    void install(Frame frame) {
        current_kind_ = frame.kind;
        current_unstop_seq_ = frame.unstop_seq;
        if (!cursor_.set_unsent_frame(std::move(frame.bytes))) fail();
    }

    void select_next() {
        if (!cursor_.empty() || events_.empty()) return;
        auto frame = std::move(events_.front());
        events_.pop_front();
        install(std::move(frame));
    }

    ControllerStateMachine& state_;
    vctl::net::TxCursor cursor_;
    std::deque<Frame> events_;
    Kind current_kind_ = Kind::Event;
    std::uint32_t current_unstop_seq_ = 0;
    bool failed_ = false;
};

} // namespace vctl::controller
