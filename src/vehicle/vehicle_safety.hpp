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
        // A missing command can also mean latest was retained behind issued
        // work. Only release_latest() can subsequently authorize that work.
    };

    // Khởi tạo SAFE_LOCKED với mức sẵn sàng backend được cung cấp.
    explicit VehicleSafety(bool backend_ready = false) noexcept;

    // PEER_STATUS(ONLINE) mở một lifecycle Controller mới; không tự arm.
    // Nếu TCP Vehicle kết nối lại, đối tượng mới cũng bắt đầu SAFE_LOCKED.
    void peer_online() noexcept;
    // Đánh dấu peer OFFLINE và khóa SAFE ngay, giữ lý do an toàn còn ý nghĩa.
    void peer_offline() noexcept;
    // Khóa SAFE ngay khi mất TCP tới Server, không chờ timeout điều khiển.
    void transport_lost() noexcept;

    // Trả quyết định receipt và lệnh backend tùy chọn; control khi khóa không được phát lại.
    ControlDecision control(const protocol::ControlState& input, TimePoint now) noexcept;
    // Release at most one fresh retained control after issued work resolves.
    // The caller must already have admitted its network receipt.
    std::optional<BackendCommand> release_latest(TimePoint now) noexcept;
    std::optional<TimePoint> control_deadline() const noexcept;
    // Áp dụng STOP hợp lệ kể cả số thứ tự cũ, nhưng không giảm mốc đã thấy.
    bool stop(const protocol::Stop& input) noexcept;
    // Trả kết quả mở khóa; thành công chỉ arm, không trực tiếp tạo chuyển động.
    ArmResult unstop(const protocol::Unstop& input, TimePoint now) noexcept;

    // Mô phỏng/backend thật phải chỉ xác nhận lệnh hiện hành, đúng epoch.
    bool backend_accepted(std::uint32_t sequence, std::uint64_t epoch,
                          TimePoint now) noexcept;
    // Ghi nhận lỗi backend và khóa SAFE, vô hiệu hóa lệnh/ACK cũ.
    void backend_fault() noexcept;
    // Xóa cờ lỗi backend mà không tự arm hay khôi phục lệnh cũ.
    void backend_recovered() noexcept;
    // Cập nhật mức sẵn sàng; chuyển sang không sẵn sàng buộc khóa SAFE.
    void set_backend_ready(bool ready) noexcept;

    // Trả true nếu tick này phát hiện mất control freshness và chuyển SAFE.
    bool tick(TimePoint now) noexcept;

    // Trả chế độ và lý do an toàn hiện tại để Agent tạo VEHICLE_STATUS.
    protocol::VehicleStatus status() const noexcept;
    // Trả số thứ tự control cuối được backend chấp nhận, không phải receipt mạng.
    std::uint32_t last_applied_control_seq() const noexcept { return last_applied_seq_; }
    // Trả giá trị ga đã áp dụng, bằng 0 khi chuyển SAFE.
    std::int16_t applied_throttle() const noexcept { return applied_throttle_; }
    // Trả giá trị góc lái đã áp dụng, bằng 0 khi chuyển SAFE.
    std::int16_t applied_steering() const noexcept { return applied_steering_; }
    // Cho biết vòng đời peer Controller có đang hoạt động hay không.
    bool peer_active() const noexcept { return peer_active_; }
    // Cho biết UNSTOP đã mở khóa nội bộ; không đồng nghĩa xe đang CONTROLLED.
    bool armed() const noexcept { return armed_; }

private:
    friend struct VehicleSafetyTestAccess;
    // Khóa SAFE với lý do cho trước và tăng epoch để vô hiệu hóa công việc cũ.
    void enter_safe(std::uint8_t reason) noexcept;
    // Kiểm tra số thứ tự dương mới hơn mốc đã thấy trong vòng đời hiện tại.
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
    bool epoch_exhausted_ = false;
    std::optional<TimePoint> last_valid_control_;
    std::optional<BackendCommand> pending_backend_; // exact issued reservation
    struct RetainedControl {
        BackendCommand command;
        TimePoint received;
    };
    std::optional<RetainedControl> latest_backend_;
};

} // namespace vctl::vehicle
