#pragma once

#include "vctl/protocol.hpp"

#include <chrono>
#include <cstdint>
#include <optional>

namespace vctl::vehicle {

// Phần quyết định an toàn độc lập với TCP và backend vật lý.
// Tất cả phương thức được gọi tuần tự trên cùng một event loop của Vehicle Agent.
class VehicleSafety {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    static constexpr auto CONTROL_TIMEOUT = std::chrono::milliseconds(250);

    enum class ArmResult : std::uint8_t {
        Ok = 0, BackendFault = 1, NotReady = 2, InvalidState = 3, StaleSequence = 4
    };

    struct BackendCommand {
        std::uint32_t sequence = 0;
        std::int16_t throttle = 0;
        std::int16_t steering = 0;
        // Epoch nội bộ: backend ACK của episode đã SAFE không được làm xe chạy lại.
        std::uint64_t epoch = 0;
    };

    struct ControlDecision {
        bool receipt = false; // True => Agent được gửi CONTROL_RECEIVED ngay.
        std::optional<BackendCommand> command; // Không có => không được tác động backend.
    };

    explicit VehicleSafety(bool backend_ready = false) noexcept;

    // PEER_STATUS(ONLINE) mở một lifecycle Controller mới; không tự arm.
    // Nếu TCP Vehicle kết nối lại, đối tượng mới cũng bắt đầu SAFE_LOCKED.
    void peer_online() noexcept;
    void peer_offline() noexcept;
    void transport_lost() noexcept;

    ControlDecision control(const protocol::ControlState& input, TimePoint now) noexcept;
    bool stop(const protocol::Stop& input) noexcept;
    ArmResult unstop(const protocol::Unstop& input, TimePoint now) noexcept;

    // Mô phỏng/backend thật phải chỉ xác nhận lệnh hiện hành, đúng epoch.
    bool backend_accepted(std::uint32_t sequence, std::uint64_t epoch,
                          TimePoint now) noexcept;
    void backend_fault() noexcept;
    void backend_recovered() noexcept;
    void set_backend_ready(bool ready) noexcept;

    // Trả true nếu tick này phát hiện mất control freshness và chuyển SAFE.
    bool tick(TimePoint now) noexcept;

    protocol::VehicleStatus status() const noexcept;
    std::uint32_t last_applied_control_seq() const noexcept { return last_applied_seq_; }
    std::int16_t applied_throttle() const noexcept { return applied_throttle_; }
    std::int16_t applied_steering() const noexcept { return applied_steering_; }
    bool peer_active() const noexcept { return peer_active_; }
    bool armed() const noexcept { return armed_; }

private:
    void enter_safe(std::uint8_t reason) noexcept;
    bool valid_new_sequence(std::uint32_t sequence) const noexcept;

    bool peer_active_ = false;
    bool armed_ = false;
    bool controlled_ = false;
    bool backend_ready_ = false;
    bool backend_fault_ = false;
    bool freshness_active_ = false;
    std::uint8_t safe_reason_ = 2; // WAITING_FOR_CONTROL
    std::uint32_t highest_command_seq_ = 0;
    std::uint32_t armed_after_seq_ = 0;
    std::uint32_t last_applied_seq_ = 0;
    std::int16_t applied_throttle_ = 0;
    std::int16_t applied_steering_ = 0;
    std::uint64_t epoch_ = 1;
    std::optional<TimePoint> last_valid_control_;
    std::optional<BackendCommand> pending_backend_;
};

} // namespace vctl::vehicle
