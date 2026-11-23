#pragma once

// state_machine.hpp — Cỗ máy trạng thái của Controller (Controller State Machine)
// Quản lý trạng thái kết nối mạng, trạng thái sẵn sàng của xe, các nấc điều khiển của người lái,
// bộ sinh số thứ tự gói tin và các bộ đếm thời gian an toàn (Timers).

#include <chrono>
#include <cstdint>
#include <optional>

#include "vctl/protocol.hpp"

namespace vctl::controller {

// ─── Các tập trạng thái ──────────────────────────────────────────────────────

// Trạng thái kết nối TCP với Server
enum class ConnectionState {
    Disconnected,   // Chưa kết nối hoặc đã mất kết nối
    Connecting,     // Đang trong quá trình bắt tay TCP non-blocking
    Authenticating, // Đã nối TCP, đang thực hiện bắt tay xác thực (Auth Challenge/Response)
    Authenticated   // Đã xác thực thành công với Server
};

// Trạng thái sẵn sàng của xe đối tác (được Server thông báo qua bản tin PeerStatus)
enum class PeerReadiness {
    Offline, // Xe chưa online hoặc đã ngắt kết nối
    Online   // Xe đang online và sẵn sàng nhận lệnh
};

// Trạng thái vận hành của người lái (Operator State)
enum class OperatorState {
    Stopped,            // Xe đang bị khóa an toàn (không gửi lệnh điều khiển)
    WaitingUnstopResult,// Đã gửi lệnh unstop, đang chờ phản hồi xác nhận từ xe
    ArmedWaitInput,     // Mở khóa thành công, đang chờ người dùng gõ lệnh lái đầu tiên
    Publishing          // Đang liên tục phát lệnh điều khiển với tần số 20Hz (mỗi 50ms)
};

// Cấu trúc theo dõi giao dịch mở khóa (Unstop Transaction)
struct UnstopTransaction {
    std::uint32_t command_seq = 0; // Số thứ tự của lệnh unstop
    bool send_completed = false;   // Đã gửi xong toàn bộ gói tin vào socket chưa
    std::chrono::steady_clock::time_point send_completed_time{}; // Thời điểm gửi xong
    std::chrono::steady_clock::time_point deadline{};            // Hạn chót nhận kết quả (sau 1000ms)
};

// ─── Lớp quản lý Cỗ máy trạng thái Controller ────────────────────────────────

class ControllerStateMachine {
public:
    explicit ControllerStateMachine(std::uint32_t operator_idle_ms = 2000,
                                   std::uint32_t auth_timeout_ms = 7000)
        : operator_idle_ms_(operator_idle_ms),
          auth_timeout_ms_(auth_timeout_ms) {}

    // ─── Chuyển đổi vòng đời kết nối mạng ────────────────────────────────────

    // Gọi khi kết nối TCP thành công
    void on_tcp_connected(std::chrono::steady_clock::time_point now) {
        conn_state_ = ConnectionState::Authenticating;
        auth_connected_time_ = now;
        auth_deadline_ = now + std::chrono::milliseconds(auth_timeout_ms_);
    }

    // Gọi khi xác thực mật khẩu với Server thành công
    void on_authenticated(std::chrono::steady_clock::time_point now) {
        conn_state_ = ConnectionState::Authenticated;
        peer_readiness_ = PeerReadiness::Offline;
        op_state_ = OperatorState::Stopped;
        command_seq_ = 0; // Lệnh đầu tiên phát ra sẽ mang số 1
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
        last_activity_time_ = now;
    }

    // Gọi khi mất kết nối mạng
    void on_disconnected() {
        conn_state_ = ConnectionState::Disconnected;
        peer_readiness_ = PeerReadiness::Offline;
        op_state_ = OperatorState::Stopped;
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
    }

    // Cập nhật trạng thái của xe (qua gói PeerStatus từ Server)
    void set_peer_readiness(PeerReadiness readiness) {
        peer_readiness_ = readiness;
        if (readiness == PeerReadiness::Offline) {
            // Khi xe ngắt kết nối: dừng phát xung, khóa an toàn và đặt lại ga/lái về 0
            op_state_ = OperatorState::Stopped;
            desired_throttle_ = 0;
            desired_steering_ = 0;
            pending_unstop_.reset();
        }
    }

    // ─── Bộ sinh số thứ tự (Sequence Counter) ────────────────────────────────
    // Đảm bảo tăng đơn điệu, dùng chung cho cả ControlState, Stop, Unstop
    std::uint32_t next_seq() {
        ++command_seq_;
        return command_seq_;
    }

    std::uint32_t current_seq() const noexcept { return command_seq_; }

    // ─── Xử lý các lệnh từ người dùng ────────────────────────────────────────

    // Điều kiện được phép mở khóa: Phải đã đăng nhập, xe phải ONLINE và đang ở trạng thái STOPPED
    bool can_unstop() const noexcept {
        return conn_state_ == ConnectionState::Authenticated &&
               peer_readiness_ == PeerReadiness::Online &&
               op_state_ == OperatorState::Stopped;
    }

    // Người dùng gõ lệnh unstop
    std::optional<vctl::protocol::Unstop> handle_user_unstop(std::chrono::steady_clock::time_point now) {
        if (!can_unstop()) return std::nullopt;

        const std::uint32_t seq = next_seq();
        UnstopTransaction tx;
        tx.command_seq = seq;
        tx.send_completed = false;
        pending_unstop_ = tx;
        op_state_ = OperatorState::WaitingUnstopResult;
        last_activity_time_ = now; // Cập nhật thời điểm thao tác hợp lệ cuối cùng

        vctl::protocol::Unstop msg;
        msg.command_seq = seq;
        return msg;
    }

    // Đánh dấu gói tin unstop đã gửi trọn vẹn vào socket: bắt đầu tính thời gian chờ 1000ms từ đây
    void mark_unstop_fully_sent(std::chrono::steady_clock::time_point now) {
        if (pending_unstop_.has_value() && !pending_unstop_->send_completed) {
            pending_unstop_->send_completed = true;
            pending_unstop_->send_completed_time = now;
            pending_unstop_->deadline = now + std::chrono::milliseconds(1000);
        }
    }

    // Kết quả phản hồi mở khóa từ xe
    enum class UnstopResultOutcome {
        Armed,   // Thành công: xe đã sẵn sàng nhận lệnh
        Rejected,// Bị từ chối: xe vẫn bị khóa an toàn
        Ignored  // Bỏ qua: do sai lệch số thứ tự hoặc gói tin cũ
    };

    UnstopResultOutcome handle_unstop_result(const vctl::protocol::UnstopResult& res) {
        if (!pending_unstop_.has_value()) {
            return UnstopResultOutcome::Ignored;
        }
        if (res.command_seq != pending_unstop_->command_seq) {
            // Số thứ tự không khớp với yêu cầu unstop hiện tại -> bỏ qua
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

    // Kết quả cài đặt ga và lái từ lệnh 'set <ga> <lái>'
    enum class SetResult {
        AcceptedNewPublishing,   // Chấp nhận: Bắt đầu phát xung chu kỳ 20Hz (từ Armed sang Publishing)
        AcceptedUpdatedSetpoint, // Chấp nhận: Cập nhật ga/lái mới khi đang trong Publishing
        RejectedNotArmed         // Bị từ chối: Xe chưa được mở khóa an toàn
    };

    SetResult handle_user_set(std::int16_t throttle, std::int16_t steering,
                              std::chrono::steady_clock::time_point now) {
        if (op_state_ == OperatorState::ArmedWaitInput) {
            desired_throttle_ = throttle;
            desired_steering_ = steering;
            op_state_ = OperatorState::Publishing;
            last_activity_time_ = now; // Cập nhật thời điểm người dùng thao tác
            return SetResult::AcceptedNewPublishing;
        } else if (op_state_ == OperatorState::Publishing) {
            desired_throttle_ = throttle;
            desired_steering_ = steering;
            last_activity_time_ = now; // Cập nhật thời điểm người dùng thao tác
            return SetResult::AcceptedUpdatedSetpoint;
        }
        // Từ chối nếu đang ở STOPPED hoặc WAITING_UNSTOP_RESULT: không đổi trạng thái, không reset idle
        return SetResult::RejectedNotArmed;
    }

    // Người dùng gõ lệnh 'stop' (phanh khẩn cấp)
    std::optional<vctl::protocol::Stop> handle_user_stop(std::chrono::steady_clock::time_point now) {
        op_state_ = OperatorState::Stopped;
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
        last_activity_time_ = now; // Cập nhật thời điểm thao tác

        if (conn_state_ == ConnectionState::Authenticated &&
            peer_readiness_ == PeerReadiness::Online) {
            vctl::protocol::Stop msg;
            msg.command_seq = next_seq();
            msg.reason = 1; // 1 = Lý do: Người dùng yêu cầu dừng (USER_REQUEST)
            return msg;
        }
        return std::nullopt;
    }

    // ─── Quản lý các mốc thời gian an toàn (Timeouts) ─────────────────────────

    struct TimeoutEvents {
        bool auth_timed_out = false;   // Quá thời gian xác thực (7 giây)
        bool unstop_timed_out = false; // Quá thời gian chờ mở khóa (1 giây)
        std::optional<vctl::protocol::Stop> idle_stop; // Gói Stop tự động phát sinh do quá nhàn rỗi (2 giây)
    };

    TimeoutEvents check_timeouts(std::chrono::steady_clock::time_point now) {
        TimeoutEvents ev;

        // 1. Quá hạn xác thực Auth timeout (7000ms tính từ khi kết nối TCP)
        if (conn_state_ == ConnectionState::Authenticating) {
            if (now >= auth_deadline_) {
                ev.auth_timed_out = true;
                conn_state_ = ConnectionState::Disconnected;
            }
        }

        // 2. Quá hạn mở khóa UNSTOP timeout (1000ms tính từ khi frame unstop gửi trọn vẹn vào socket)
        if (pending_unstop_.has_value() && pending_unstop_->send_completed) {
            if (now >= pending_unstop_->deadline) {
                pending_unstop_.reset();
                op_state_ = OperatorState::Stopped;
                desired_throttle_ = 0;
                desired_steering_ = 0;
                ev.unstop_timed_out = true;
            }
        }

        // 3. Cơ chế tự động dừng khi nhàn rỗi (Operator idle timeout: 2000ms không có lệnh hợp lệ mới)
        // Áp dụng cho các trạng thái: WAITING_UNSTOP_RESULT, ARMED_WAIT_INPUT và PUBLISHING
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
                    vctl::protocol::Stop msg;
                    msg.command_seq = next_seq();
                    msg.reason = 2; // 2 = Lý do: Người lái không thao tác (OPERATOR_IDLE)
                    ev.idle_stop = msg;
                }
            }
        }

        return ev;
    }

    // Kiểm tra xem có đang trong điều kiện được phép phát xung điều khiển 20Hz hay không
    bool should_publish_control() const noexcept {
        return op_state_ == OperatorState::Publishing &&
               conn_state_ == ConnectionState::Authenticated &&
               peer_readiness_ == PeerReadiness::Online;
    }

    // Tạo gói tin điều khiển ControlState để chuẩn bị gửi đi
    vctl::protocol::ControlState create_control_state() {
        vctl::protocol::ControlState msg;
        msg.control_seq = next_seq();
        msg.throttle = desired_throttle_;
        msg.steering = desired_steering_;
        return msg;
    }

    // Các hàm đọc thông tin trạng thái
    ConnectionState connection_state() const noexcept { return conn_state_; }
    PeerReadiness peer_readiness() const noexcept { return peer_readiness_; }
    OperatorState operator_state() const noexcept { return op_state_; }
    std::int16_t desired_throttle() const noexcept { return desired_throttle_; }
    std::int16_t desired_steering() const noexcept { return desired_steering_; }

private:
    std::uint32_t operator_idle_ms_ = 2000; // Giới hạn thời gian nhàn rỗi (2000ms)
    std::uint32_t auth_timeout_ms_  = 7000; // Giới hạn thời gian xác thực (7000ms)

    ConnectionState conn_state_ = ConnectionState::Disconnected;
    PeerReadiness peer_readiness_ = PeerReadiness::Offline;
    OperatorState op_state_ = OperatorState::Stopped;

    std::uint32_t command_seq_ = 0;
    std::int16_t desired_throttle_ = 0;
    std::int16_t desired_steering_ = 0;

    std::optional<UnstopTransaction> pending_unstop_;
    std::chrono::steady_clock::time_point auth_connected_time_{};
    std::chrono::steady_clock::time_point auth_deadline_{};
    std::chrono::steady_clock::time_point last_activity_time_{};
};

} // namespace vctl::controller
