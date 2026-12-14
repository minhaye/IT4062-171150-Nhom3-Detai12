#pragma once

// state_machine.hpp — Cỗ máy trạng thái của Controller (Controller State Machine)
// Quản lý trạng thái kết nối mạng, trạng thái sẵn sàng của xe, các nấc điều khiển của người lái,
// bộ sinh số thứ tự gói tin và các bộ đếm thời gian an toàn (Timers).

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>

#include "vctl/protocol.hpp"

namespace vctl::controller {

// ─── Các tập trạng thái ──────────────────────────────────────────────────────

// Trạng thái kết nối TCP với Server
enum class ConnectionState {
    Disconnected,   // Chưa kết nối hoặc đã mất kết nối
    Connecting,     // Đang thiết lập TCP
    Authenticating, // Đã nối TCP, đang xác thực mật khẩu (Auth Challenge/Response)
    Authenticated   // Đã xác thực thành công với Server
};

// Trạng thái sẵn sàng của xe đối tác (Server thông báo qua PeerStatus)
enum class PeerReadiness {
    Offline, // Xe chưa online hoặc đã mất kết nối
    Online   // Xe đang online và sẵn sàng nhận lệnh
};

// Trạng thái vận hành của người lái (Operator State)
enum class OperatorState {
    Stopped,             // Xe đang bị khóa an toàn (không gửi lệnh lái)
    WaitingUnstopResult, // Đã gửi lệnh unstop, đang chờ phản hồi từ xe
    ArmedWaitInput,      // Mở khóa thành công, chờ người dùng gõ lệnh lái đầu tiên
    Publishing           // Đang liên tục phát lệnh điều khiển 20Hz (mỗi 50ms)
};

// Cấu trúc theo dõi giao dịch mở khóa (Unstop Transaction)
struct UnstopTransaction {
    std::uint32_t command_seq = 0; // Số thứ tự của lệnh unstop
    bool send_completed = false;   // Đã gửi xong toàn bộ gói tin vào socket chưa
    std::chrono::steady_clock::time_point send_completed_time{}; // Thời điểm gửi xong
    std::chrono::steady_clock::time_point deadline{};            // Hạn chót nhận kết quả (1000ms)
};

// ─── Lớp quản lý Cỗ máy trạng thái Controller ────────────────────────────────

class ControllerStateMachine {
public:
    explicit ControllerStateMachine(std::uint32_t operator_idle_ms = 2000,
                                   std::uint32_t auth_timeout_ms = 7000)
        : operator_idle_ms_(operator_idle_ms),
          auth_timeout_ms_(auth_timeout_ms) {}

    // Chuyển đổi vòng đời kết nối
    void on_tcp_connected(std::chrono::steady_clock::time_point now) {
        conn_state_ = ConnectionState::Authenticating;
        auth_connected_time_ = now;
        auth_deadline_ = now + std::chrono::milliseconds(auth_timeout_ms_);
    }

    void on_authenticated(std::chrono::steady_clock::time_point now) {
        // Chỉ lần xác thực TCP mới hoàn toàn mới được phép reset không gian sequence của phiên.
        if (conn_state_ != ConnectionState::Authenticating) return;
        conn_state_ = ConnectionState::Authenticated;
        peer_readiness_ = PeerReadiness::Offline;
        op_state_ = OperatorState::Stopped;
        command_seq_ = 0; // Lệnh đầu tiên phát ra sẽ mang số 1
        sequence_exhausted_ = false;
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
        last_activity_time_ = now;
    }

    void on_disconnected() {
        conn_state_ = ConnectionState::Disconnected;
        peer_readiness_ = PeerReadiness::Offline;
        op_state_ = OperatorState::Stopped;
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
    }

    void set_peer_readiness(PeerReadiness readiness) {
        peer_readiness_ = readiness;
        if (readiness == PeerReadiness::Offline) {
            // Khi xe chuyển sang offline: tạm dừng phát lệnh, dừng cục bộ và đặt lại ga/lái về 0
            op_state_ = OperatorState::Stopped;
            desired_throttle_ = 0;
            desired_steering_ = 0;
            pending_unstop_.reset();
        }
    }

    std::uint32_t current_seq() const noexcept { return command_seq_; }
    bool sequence_exhausted() const noexcept { return sequence_exhausted_; }

    // Các lệnh từ người dùng
    bool can_unstop() const noexcept {
        return conn_state_ == ConnectionState::Authenticated &&
               peer_readiness_ == PeerReadiness::Online &&
               op_state_ == OperatorState::Stopped;
    }

    std::optional<vctl::protocol::Unstop> handle_user_unstop(std::chrono::steady_clock::time_point now) {
        if (!can_unstop()) return std::nullopt;

        const auto seq = next_seq();
        if (!seq) return std::nullopt;
        UnstopTransaction tx;
        tx.command_seq = *seq;
        tx.send_completed = false;
        pending_unstop_ = tx;
        op_state_ = OperatorState::WaitingUnstopResult;
        last_activity_time_ = now; // Đã ghi nhận lệnh hợp lệ

        vctl::protocol::Unstop msg;
        msg.command_seq = *seq;
        return msg;
    }

    // Chỉ bắt đầu tính hạn chót 1000ms SAU KHI toàn bộ frame đã gửi xong vào socket cục bộ
    void mark_unstop_fully_sent(std::uint32_t command_seq,
                                std::chrono::steady_clock::time_point now) {
        if (pending_unstop_.has_value() && pending_unstop_->command_seq == command_seq) {
            mark_unstop_fully_sent(now);
        }
    }

    void mark_unstop_fully_sent(std::chrono::steady_clock::time_point now) {
        if (pending_unstop_.has_value() && !pending_unstop_->send_completed) {
            pending_unstop_->send_completed = true;
            pending_unstop_->send_completed_time = now;
            pending_unstop_->deadline = now + std::chrono::milliseconds(1000);
        }
    }

    enum class UnstopResultOutcome {
        Armed,
        Rejected,
        Ignored,
        TimedOut
    };

    UnstopResultOutcome handle_unstop_result(const vctl::protocol::UnstopResult& res,
                                             std::chrono::steady_clock::time_point now) {
        // Socket sẵn sàng đọc không đồng nghĩa kịp thời gian: kiểm tra thời điểm thực tế,
        // ngay cả khi vòng lặp chưa kịp chạy qua nhánh kiểm tra timer.
        if (expire_unstop(now)) return UnstopResultOutcome::TimedOut;
        if (conn_state_ != ConnectionState::Authenticated ||
            peer_readiness_ != PeerReadiness::Online ||
            op_state_ != OperatorState::WaitingUnstopResult ||
            !pending_unstop_.has_value() || !pending_unstop_->send_completed) {
            return UnstopResultOutcome::Ignored;
        }
        if (res.command_seq != pending_unstop_->command_seq) {
            // Sai hoặc lệch số thứ tự (gói cũ): bỏ qua
            return UnstopResultOutcome::Ignored;
        }

        const bool ok = (res.result_code == 0);
        pending_unstop_.reset();

        if (ok && op_state_ == OperatorState::WaitingUnstopResult) {
            op_state_ = OperatorState::ArmedWaitInput;
            desired_throttle_ = 0;
            desired_steering_ = 0;
            return UnstopResultOutcome::Armed;
        } else {
            op_state_ = OperatorState::Stopped;
            desired_throttle_ = 0;
            desired_steering_ = 0;
            return UnstopResultOutcome::Rejected;
        }
    }

    enum class SetResult {
        AcceptedNewPublishing,
        AcceptedUpdatedSetpoint,
        RejectedNotArmed
    };

    // Only the local receiver may call this after admitting a fresh keys1 sample
    // with a held key or the first all-up edge. CLI Enter admission is separate.
    void apply_gui_key_activity(std::int16_t throttle, std::int16_t steering,
                                std::chrono::steady_clock::time_point now) {
        if (handle_user_set(throttle, steering, now, false) != SetResult::RejectedNotArmed)
            last_activity_time_ = now;
    }

    SetResult handle_user_set(std::int16_t throttle, std::int16_t steering,
                              std::chrono::steady_clock::time_point now, bool operator_activity = true) {
        if (op_state_ == OperatorState::ArmedWaitInput) {
            desired_throttle_ = throttle;
            desired_steering_ = steering;
            op_state_ = OperatorState::Publishing;
            if (operator_activity) last_activity_time_ = now;
            return SetResult::AcceptedNewPublishing;
        } else if (op_state_ == OperatorState::Publishing) {
            desired_throttle_ = throttle;
            desired_steering_ = steering;
            if (operator_activity) last_activity_time_ = now;
            return SetResult::AcceptedUpdatedSetpoint;
        }
        // Từ chối nếu đang STOPPED hoặc WAITING_UNSTOP_RESULT: KHÔNG đổi trạng thái, KHÔNG làm mới đồng hồ idle
        return SetResult::RejectedNotArmed;
    }

    // Xe báo SAFE vì dừng tường minh / quá hạn điều khiển / lỗi backend: ngừng phát điều khiển thường.
    // Chỉ chuyển cục bộ về STOPPED (không tạo frame, không tự tạo ACK STOP): người dùng phải arm lại.
    bool retire_after_vehicle_safe(bool fault = false) noexcept {
        if (op_state_ == OperatorState::Stopped ||
            (op_state_ == OperatorState::WaitingUnstopResult && !fault)) return false;
        op_state_ = OperatorState::Stopped;
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
        return true;
    }

    std::optional<vctl::protocol::Stop> handle_user_stop(std::chrono::steady_clock::time_point now) {
        op_state_ = OperatorState::Stopped;
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
        last_activity_time_ = now; // Đã ghi nhận lệnh hợp lệ

        if (conn_state_ == ConnectionState::Authenticated &&
             peer_readiness_ == PeerReadiness::Online) {
            const auto seq = next_seq();
            if (!seq) return std::nullopt;
            vctl::protocol::Stop msg;
            msg.command_seq = *seq;
            msg.reason = 1; // USER_REQUEST (người dùng yêu cầu dừng)
            return msg;
        }
        return std::nullopt;
    }

    // Quản lý các mốc thời gian (Timeouts)
    struct TimeoutEvents {
        bool auth_timed_out = false;
        bool unstop_timed_out = false;
        std::optional<vctl::protocol::Stop> idle_stop;
    };

    TimeoutEvents check_timeouts(std::chrono::steady_clock::time_point now) {
        TimeoutEvents ev;

        // 1. Quá hạn xác thực (7000ms từ lúc kết nối TCP)
        if (conn_state_ == ConnectionState::Authenticating) {
            if (now >= auth_deadline_) {
                ev.auth_timed_out = true;
                conn_state_ = ConnectionState::Disconnected;
            }
        }

        // 2. Quá hạn UNSTOP (1000ms từ lúc gửi xong toàn bộ frame)
        ev.unstop_timed_out = expire_unstop(now);

        // 3. Quá hạn nhàn rỗi của người lái (2000ms từ lệnh hợp lệ cuối cùng)
        // Áp dụng cho WAITING_UNSTOP_RESULT, ARMED_WAIT_INPUT và PUBLISHING
        if (op_state_ == OperatorState::Publishing ||
            op_state_ == OperatorState::ArmedWaitInput ||
            op_state_ == OperatorState::WaitingUnstopResult) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - last_activity_time_).count();

            if (elapsed >= operator_idle_ms_) {
                op_state_ = OperatorState::Stopped;
                desired_throttle_ = 0;
                desired_steering_ = 0;
                pending_unstop_.reset();

                if (conn_state_ == ConnectionState::Authenticated &&
                     peer_readiness_ == PeerReadiness::Online) {
                    const auto seq = next_seq();
                    if (!seq) return ev;
                    vctl::protocol::Stop msg;
                    msg.command_seq = *seq;
                    msg.reason = 3; // OPERATOR_IDLE (quá thời gian không thao tác)
                    ev.idle_stop = msg;
                }
            }
        }

        return ev;
    }

    // Cung cấp mốc hạn chót gần nhất (chỉ đọc) cho vòng lặp chờ. Việc kiểm tra hết hạn/ưu tiên
    // chỉ nằm trong check_timeouts và handle_unstop_result, không phụ thuộc poll readiness.
    std::optional<std::chrono::steady_clock::time_point> next_timeout_deadline() const {
        std::optional<std::chrono::steady_clock::time_point> deadline;
        const auto include = [&](auto value) {
            if (!deadline || value < *deadline) deadline = value;
        };
        if (conn_state_ == ConnectionState::Authenticating) include(auth_deadline_);
        if (pending_unstop_ && pending_unstop_->send_completed) include(pending_unstop_->deadline);
        if (op_state_ == OperatorState::Publishing ||
            op_state_ == OperatorState::ArmedWaitInput ||
            op_state_ == OperatorState::WaitingUnstopResult) {
            include(last_activity_time_ + std::chrono::milliseconds(operator_idle_ms_));
        }
        return deadline;
    }

    bool should_publish_control() const noexcept {
        return op_state_ == OperatorState::Publishing &&
               conn_state_ == ConnectionState::Authenticated &&
               peer_readiness_ == PeerReadiness::Online;
    }

    std::optional<vctl::protocol::ControlState> create_control_state() {
        if (!should_publish_control()) return std::nullopt;
        const auto seq = next_seq();
        if (!seq) return std::nullopt;
        vctl::protocol::ControlState msg;
        msg.control_seq = *seq;
        msg.throttle = desired_throttle_;
        msg.steering = desired_steering_;
        return msg;
    }

    // Các hàm đọc thuộc tính
    ConnectionState connection_state() const noexcept { return conn_state_; }
    PeerReadiness peer_readiness() const noexcept { return peer_readiness_; }
    OperatorState operator_state() const noexcept { return op_state_; }
    std::int16_t desired_throttle() const noexcept { return desired_throttle_; }
    std::int16_t desired_steering() const noexcept { return desired_steering_; }

private:
    // Quyền truy cập hẹp phục vụ fixture test biên; không dùng để chỉnh sửa trong bản chạy thật.
    friend struct ControllerSequenceTestAccess;

    // Một không gian số thứ tự chung cho cả 3 lệnh. UINT32_MAX chỉ dùng được đúng một lần;
    // khi cạn kiệt sẽ trả về nullopt và kết thúc phiên, không bao giờ quay về 0.
    std::optional<std::uint32_t> next_seq() {
        if (conn_state_ != ConnectionState::Authenticated || sequence_exhausted_)
            return std::nullopt;
        if (command_seq_ == std::numeric_limits<std::uint32_t>::max()) {
            sequence_exhausted_ = true;
            on_disconnected(); // Dừng cục bộ, đưa về trung tính, xóa hoạt động chờ.
            return std::nullopt; // Bên gọi phải đóng TX và socket, không cố gửi thêm.
        }
        return ++command_seq_;
    }

    bool expire_unstop(std::chrono::steady_clock::time_point now) {
        if (!pending_unstop_.has_value() || !pending_unstop_->send_completed ||
            now < pending_unstop_->deadline) return false;
        // Hết hạn là kết thúc phiên luôn, không thử lại trong cùng phiên.
        // Bên gọi phải đóng TX và ngắt socket ngay lập tức.
        on_disconnected();
        return true;
    }

    std::uint32_t operator_idle_ms_ = 2000;
    std::uint32_t auth_timeout_ms_  = 7000;

    ConnectionState conn_state_ = ConnectionState::Disconnected;
    PeerReadiness peer_readiness_ = PeerReadiness::Offline;
    OperatorState op_state_ = OperatorState::Stopped;

    std::uint32_t command_seq_ = 0;
    bool sequence_exhausted_ = false;
    std::int16_t desired_throttle_ = 0;
    std::int16_t desired_steering_ = 0;

    std::optional<UnstopTransaction> pending_unstop_;
    std::chrono::steady_clock::time_point auth_connected_time_{};
    std::chrono::steady_clock::time_point auth_deadline_{};
    std::chrono::steady_clock::time_point last_activity_time_{};
};

} // namespace vctl::controller
