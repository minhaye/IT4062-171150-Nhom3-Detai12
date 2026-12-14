#pragma once

// input_authority.hpp — Quyền đầu vào của Web Drive tại phía NHẬN (Controller), DEV2-FINAL-01 F02/F03/F04.
//
// THUẦN LOGIC, không socket, không luồng. Trình duyệt chỉ là nguồn đề nghị; Controller mới là nơi
// quyết định một lệnh HTTP còn hiệu lực hay không, kể cả khi trình duyệt treo hoặc biến mất:
//   * epoch  — số thế hệ quyền lái. Tăng ở MỌI sự kiện làm mất hiệu lực quyền cũ (STOP, UNSTOP gửi đi,
//              kết quả UNSTOP, xe offline/online, mất kết nối, Publishing -> Stopped). Lệnh `set` khác 0 và
//              `unstop` từ HTTP phải mang đúng epoch hiện tại, nên: phím đang giữ khi arm, kết quả arm đến
//              muộn, UNSTOP đến sau STOP đều bị từ chối (stale_epoch).
//   * lease  — hạn hữu hạn (đo bằng đồng hồ monotonic) của setpoint khác 0 do web đặt.
//   * source — manual / auto: không được thay nguồn khi nguồn cũ vẫn giữ quyền.
//
// Lớp này KHÔNG tự arm và KHÔNG tạo UNSTOP: arm luôn là một lệnh `unstop` do người dùng bấm.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>

#include "command.hpp"
#include "state_machine.hpp"

namespace vctl::controller {

class InputAuthority {
public:
    using Clock = std::chrono::steady_clock;

    static constexpr std::uint32_t DEFAULT_LEASE_MS = 300;   // đề xuất; B05 đề xuất 150, cần hai owner duyệt
    static constexpr std::uint32_t MIN_LEASE_MS = 100;
    static constexpr std::uint32_t MAX_LEASE_MS = 1000;

    explicit InputAuthority(std::uint32_t lease_ms = DEFAULT_LEASE_MS, std::uint32_t initial_epoch = 1) noexcept
        : lease_(std::chrono::milliseconds(lease_ms)), epoch_(initial_epoch) {}

    enum class Admit { Accepted, StaleEpoch, SourceBusy };

    std::uint32_t epoch() const noexcept { return epoch_; }
    std::uint32_t lease_ms() const noexcept { return static_cast<std::uint32_t>(lease_.count()); }
    // Chỉ có nghĩa khi active(): nguồn đang giữ setpoint web khác 0.
    InputSource source() const noexcept { return source_.value_or(InputSource::Manual); }
    bool active() const noexcept { return active_; }

    // Thu hồi mọi quyền: tăng epoch (không bao giờ về 0 để 0 luôn là "chưa biết") và xóa setpoint web.
    void revoke() noexcept {
        epoch_ = epoch_ == 0xFFFFFFFFu ? 1u : epoch_ + 1u;
        active_ = false;
        source_.reset();
        sampled_source_.reset();
        auto_deadline_.reset();
        keys_all_up_ = false;
        ticket_live_ = false;
    }

    // Quan sát state machine sau mỗi bước làm đổi trạng thái. Mọi chuyển trạng thái đều thu hồi quyền,
    // trừ ArmedWaitInput -> Publishing (chính là lần nhấn phím đầu tiên sau khi arm).
    void observe(const ControllerStateMachine& sm) noexcept {
        const auto op = sm.operator_state();
        const auto conn = sm.connection_state();
        const auto peer = sm.peer_readiness();
        if (seen_) {
            const bool lifecycle_changed = conn != conn_ || peer != peer_;
            const bool first_input = op_ == OperatorState::ArmedWaitInput && op == OperatorState::Publishing;
            if (lifecycle_changed || (op != op_ && !first_input)) revoke();
        }
        seen_ = true;
        op_ = op;
        conn_ = conn;
        peer_ = peer;
    }

    // A stale release cannot take over a new authority or refresh its idle timer.
    Admit admit_set(InputSource source, std::uint32_t request_epoch, bool neutral,
                    Clock::time_point now) noexcept {
        if (request_epoch != epoch_ || lease_expired(now)) return Admit::StaleEpoch;
        if (source_ && *source_ != source) return Admit::SourceBusy;
        active_ = !neutral;
        if (active_) source_ = source;
        deadline_ = now + lease_;
        return Admit::Accepted;
    }

    // `unstop` từ web chỉ hợp lệ với epoch hiện tại (chặn UNSTOP đến muộn sau STOP).
    bool admit_unstop(std::uint32_t request_epoch) const noexcept { return request_epoch == epoch_; }

    void arm_sampled(InputSource source, Clock::time_point now) noexcept {
        sampled_source_ = source;
        if (source == InputSource::Auto) auto_deadline_ = now + std::chrono::milliseconds(2000);
    }
    std::optional<InputSource> sampled_source() const noexcept { return sampled_source_; }

    std::uint32_t issue_ticket(std::uint32_t epoch, Clock::time_point now) noexcept {
        if (!sampled_source_ || epoch != epoch_ || lease_expired(now) ||
            ticket_ == std::numeric_limits<std::uint32_t>::max()) return 0;
        ticket_live_ = true;
        // Bound time spent anywhere between ticket issuance and sample admission.
        ticket_deadline_ = now + std::min(lease_, std::chrono::milliseconds(150));
        ticket_sample_deadline_ = now + lease_;
        return ++ticket_;
    }

    enum class Keys { Rejected, AllUp, Activity };

    Keys admit_keys(const CmdKeys& sample, Clock::time_point now) noexcept {
        if (sampled_source_ != sample.source || sample.epoch != epoch_ || !ticket_live_ || sample.ticket != ticket_ ||
            now >= ticket_deadline_ || lease_expired(now) || sample.mask > 7) return Keys::Rejected;
        ticket_live_ = false;
        if (sample.source == InputSource::Auto) {
            if (sample.mask > 3) return Keys::Rejected;
            active_ = true;
            source_ = InputSource::Auto;
            deadline_ = ticket_sample_deadline_;
            return Keys::Activity;
        }
        if (sample.mask && !keys_all_up_) return Keys::Rejected;
        const bool activity = sample.mask != 0 || active_;
        keys_all_up_ = true;
        active_ = sample.mask != 0;
        source_ = InputSource::Manual;
        deadline_ = ticket_sample_deadline_;
        return activity ? Keys::Activity : Keys::AllUp;
    }

    bool lease_expired(Clock::time_point now) const noexcept {
        return (active_ && expired(now)) || (auto_deadline_ && now >= *auto_deadline_);
    }
    std::optional<Clock::time_point> deadline() const noexcept {
        if (auto_deadline_ && (!active_ || *auto_deadline_ < deadline_)) return auto_deadline_;
        if (!active_) return std::nullopt;
        return deadline_;
    }
    std::uint32_t remaining_ms(Clock::time_point now) const noexcept {
        if (!active_ || expired(now)) return 0;
        return static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline_ - now).count());
    }

private:
    bool expired(Clock::time_point now) const noexcept { return now >= deadline_; }

    std::chrono::milliseconds lease_;
    std::uint32_t epoch_;
    bool active_ = false;
    std::optional<InputSource> source_;
    Clock::time_point deadline_{};
    std::optional<InputSource> sampled_source_;
    std::optional<Clock::time_point> auto_deadline_;
    bool keys_all_up_ = false;
    bool ticket_live_ = false;
    std::uint32_t ticket_ = 0;
    Clock::time_point ticket_deadline_{};
    Clock::time_point ticket_sample_deadline_{};

    bool seen_ = false;
    OperatorState op_ = OperatorState::Stopped;
    ConnectionState conn_ = ConnectionState::Disconnected;
    PeerReadiness peer_ = PeerReadiness::Offline;
};

} // namespace vctl::controller
