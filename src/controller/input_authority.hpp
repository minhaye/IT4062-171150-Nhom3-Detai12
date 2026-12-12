#pragma once

// input_authority.hpp — Quyền đầu vào của Web Drive tại phía NHẬN (Controller), DEV2-FINAL-01 F02/F03/F04.
//
// THUẦN LOGIC, không socket, không luồng. Trình duyệt chỉ là nguồn đề nghị; Controller mới là nơi
// quyết định một lệnh HTTP còn hiệu lực hay không, kể cả khi trình duyệt treo hoặc biến mất:
//   * epoch  — số thế hệ quyền lái. Tăng ở MỌI sự kiện làm mất hiệu lực quyền cũ (STOP, UNSTOP gửi đi,
//              kết quả UNSTOP, xe offline/online, mất kết nối, Publishing -> Stopped). Lệnh `set` khác 0 và
//              `unstop` từ HTTP phải mang đúng epoch hiện tại, nên: phím đang giữ khi arm, kết quả arm đến
//              muộn, UNSTOP đến sau STOP đều bị từ chối (stale_epoch).
//   * lease  — hạn hữu hạn (đo bằng đồng hồ monotonic) của setpoint khác 0 do web đặt. Hết hạn thì
//              Controller tự đưa về trung tính; không cần trình duyệt còn sống để dừng.
//   * source — manual / auto: nguồn khác chỉ giành được quyền khi setpoint đang trung tính hoặc lease hết hạn.
//
// Lớp này KHÔNG tự arm và KHÔNG tạo UNSTOP: arm luôn là một lệnh `unstop` do người dùng bấm.

#include <chrono>
#include <cstdint>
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

    explicit InputAuthority(std::uint32_t lease_ms = DEFAULT_LEASE_MS) noexcept
        : lease_(std::chrono::milliseconds(lease_ms)) {}

    enum class Admit { Accepted, StaleEpoch, SourceBusy };

    std::uint32_t epoch() const noexcept { return epoch_; }
    std::uint32_t lease_ms() const noexcept { return static_cast<std::uint32_t>(lease_.count()); }
    // Chỉ có nghĩa khi active(): nguồn đang giữ setpoint web khác 0.
    InputSource source() const noexcept { return source_; }
    bool active() const noexcept { return active_; }

    // Thu hồi mọi quyền: tăng epoch (không bao giờ về 0 để 0 luôn là "chưa biết") và xóa setpoint web.
    void revoke() noexcept {
        epoch_ = epoch_ == 0xFFFFFFFFu ? 1u : epoch_ + 1u;
        active_ = false;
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

    // Quyết định cho một `set` từ web. Trung tính (0,0) luôn được nhận: đó là hướng an toàn và là cách
    // nhả quyền. Khác 0 phải đúng epoch và không giành quyền của nguồn khác còn hiệu lực.
    Admit admit_set(InputSource source, std::uint32_t request_epoch, bool neutral,
                    Clock::time_point now) noexcept {
        if (neutral) {
            (void)source;
            active_ = false;   // trung tính thật sự được áp vào state machine, nên không còn setpoint web nào
            return Admit::Accepted;
        }
        if (request_epoch != epoch_) return Admit::StaleEpoch;
        if (active_ && source_ != source && !expired(now)) return Admit::SourceBusy;
        active_ = true;
        source_ = source;
        deadline_ = now + lease_;
        return Admit::Accepted;
    }

    // `unstop` từ web chỉ hợp lệ với epoch hiện tại (chặn UNSTOP đến muộn sau STOP).
    bool admit_unstop(std::uint32_t request_epoch) const noexcept { return request_epoch == epoch_; }

    bool lease_expired(Clock::time_point now) const noexcept { return active_ && expired(now); }
    std::optional<Clock::time_point> deadline() const noexcept {
        if (!active_) return std::nullopt;
        return deadline_;
    }
    std::uint32_t remaining_ms(Clock::time_point now) const noexcept {
        if (!active_ || expired(now)) return 0;
        return static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline_ - now).count());
    }

    // Sau khi Controller đã đưa setpoint về trung tính (hết lease) hoặc stdin ghi đè.
    void clear_active() noexcept { active_ = false; }

private:
    bool expired(Clock::time_point now) const noexcept { return now >= deadline_; }

    std::chrono::milliseconds lease_;
    std::uint32_t epoch_ = 1;
    bool active_ = false;
    InputSource source_ = InputSource::Manual;
    Clock::time_point deadline_{};

    bool seen_ = false;
    OperatorState op_ = OperatorState::Stopped;
    ConnectionState conn_ = ConnectionState::Disconnected;
    PeerReadiness peer_ = PeerReadiness::Offline;
};

} // namespace vctl::controller
