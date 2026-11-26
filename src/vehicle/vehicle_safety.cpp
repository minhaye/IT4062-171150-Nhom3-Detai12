#include "vehicle/vehicle_safety.hpp"
#include <limits>

namespace vctl::vehicle {
namespace {
constexpr std::uint8_t WAITING_FOR_CONTROL = 2;
constexpr std::uint8_t FRESH_CONTROL = 3;
constexpr std::uint8_t EXPLICIT_STOP = 4;
constexpr std::uint8_t CONTROL_TIMEOUT_REASON = 5;
constexpr std::uint8_t BACKEND_FAULT_REASON = 6;

// Kiểm tra giá trị điều khiển thuộc miền chuẩn hóa [-100, 100].
bool normalized(std::int16_t value) noexcept {
    return value >= -100 && value <= 100;
}
} // namespace

// Khởi tạo SAFE_LOCKED và ghi nhận mức sẵn sàng ban đầu của backend.
VehicleSafety::VehicleSafety(bool backend_ready) noexcept : backend_ready_(backend_ready) {}

// Khóa SAFE với lý do cho trước, tăng epoch để vô hiệu hóa ACK backend cũ.
// Xóa lệnh chờ, dừng theo dõi độ mới và đưa ga/góc lái áp dụng về 0.
void VehicleSafety::enter_safe(std::uint8_t reason) noexcept {
    // Mọi SAFE transition vô hiệu hóa backend work của episode trước.
    if (epoch_ == std::numeric_limits<std::uint64_t>::max()) {
        epoch_exhausted_ = true;
        backend_fault_ = true;
        reason = BACKEND_FAULT_REASON;
    } else {
        ++epoch_;
    }
    armed_ = false;
    controlled_ = false;
    freshness_active_ = false;
    last_valid_control_.reset();
    pending_backend_.reset();
    latest_backend_.reset();
    applied_throttle_ = 0;
    applied_steering_ = 0;
    safe_reason_ = reason;
}

// Bắt đầu vòng đời Controller mới, đặt lại số thứ tự nhưng không tự mở khóa.
// Giữ lý do SAFE còn ý nghĩa cho đến khi backend chấp nhận lệnh mới.
void VehicleSafety::peer_online() noexcept {
    if (peer_active_) return;
    peer_active_ = true;
    highest_command_seq_ = 0;
    armed_after_seq_ = 0;
    last_applied_seq_ = 0;
    // Lỗi backend/STOP/timeout còn ý nghĩa phải được giữ đến backend ACK mới.
    const auto reason = backend_fault_ || safe_reason_ == BACKEND_FAULT_REASON
        ? BACKEND_FAULT_REASON
        : (safe_reason_ == EXPLICIT_STOP || safe_reason_ == CONTROL_TIMEOUT_REASON
            ? safe_reason_ : WAITING_FOR_CONTROL);
    enter_safe(reason);
}

// Đánh dấu peer vắng mặt và khóa SAFE ngay, giữ lý do STOP/timeout/lỗi backend.
void VehicleSafety::peer_offline() noexcept {
    peer_active_ = false;
    // OFFLINE chốt SAFE; không ghi đè lý do SAFE có ý nghĩa bằng WAITING.
    const auto reason = backend_fault_ || safe_reason_ == BACKEND_FAULT_REASON
        ? BACKEND_FAULT_REASON
        : (safe_reason_ == EXPLICIT_STOP || safe_reason_ == CONTROL_TIMEOUT_REASON
            ? safe_reason_ : WAITING_FOR_CONTROL);
    enter_safe(reason);
}

// Xử lý mất kết nối Server bằng cách khóa SAFE tức thì như khi peer OFFLINE.
void VehicleSafety::transport_lost() noexcept {
    // TCP EOF/lỗi => SAFE ngay; không đợi 250 ms hoặc Server gửi STOP.
    peer_offline();
}

// Chấp nhận số thứ tự dương lớn hơn mốc đã thấy, không bắt buộc bắt đầu từ 1.
bool VehicleSafety::valid_new_sequence(std::uint32_t sequence) const noexcept {
    // Vehicle không đòi seq đầu tiên = 1: Vehicle-only reconnect có thể nhận seq 53.
    return sequence > 0 && sequence > highest_command_seq_;
}

// Kiểm tra control và thời gian, trả quyền gửi receipt độc lập với backend.
// Chỉ tạo lệnh backend khi đã arm và control mới hơn UNSTOP; không lưu lệnh để phát lại khi khóa.
VehicleSafety::ControlDecision VehicleSafety::control(
    const protocol::ControlState& input, TimePoint now) noexcept {
    tick(now);
    if (!peer_active_ || !valid_new_sequence(input.control_seq) ||
        !normalized(input.throttle) || !normalized(input.steering)) {
        return {};
    }
    highest_command_seq_ = input.control_seq;
    // Receipt xác nhận nhận và kiểm tra hợp lệ, KHÔNG xác nhận backend đã áp dụng.
    ControlDecision decision;
    decision.receipt = true;
    if (!armed_ || backend_fault_ || epoch_exhausted_ || input.control_seq <= armed_after_seq_) {
        return decision;
    }
    last_valid_control_ = now;
    freshness_active_ = true;
    const BackendCommand command{input.control_seq, input.throttle, input.steering, epoch_};
    if (pending_backend_) {
        latest_backend_ = RetainedControl{command, now};
    } else {
        latest_backend_.reset();
        pending_backend_ = command;
        decision.command = command;
    }
    return decision;
}

std::optional<VehicleSafety::TimePoint> VehicleSafety::control_deadline() const noexcept {
    if (!freshness_active_ || !last_valid_control_) return std::nullopt;
    return *last_valid_control_ + CONTROL_TIMEOUT;
}

std::optional<VehicleSafety::BackendCommand> VehicleSafety::release_latest(TimePoint now) noexcept {
    tick(now);
    if (pending_backend_ || !latest_backend_) return std::nullopt;
    const auto retained = *latest_backend_;
    latest_backend_.reset();
    if (!peer_active_ || !armed_ || backend_fault_ || epoch_exhausted_ ||
        retained.command.epoch != epoch_ || retained.command.sequence <= armed_after_seq_ ||
        now - retained.received >= CONTROL_TIMEOUT) return std::nullopt;
    pending_backend_ = retained.command;
    return pending_backend_;
}

// Khóa SAFE với STOP hợp lệ, kể cả số thứ tự cũ; không giảm mốc đã thấy.
// Chấp nhận riêng STOP tắt Server có số thứ tự 0 và lý do SERVER_SHUTDOWN.
bool VehicleSafety::stop(const protocol::Stop& input) noexcept {
    const bool from_server = input.command_seq == 0 && input.reason == 2;
    const bool from_controller = input.command_seq != 0 &&
                                 (input.reason == 1 || input.reason == 3);
    if (!from_server && !from_controller) return false;
    // STOP cũ vẫn an toàn và có tác dụng, nhưng không được giảm watermark.
    if (input.command_seq > highest_command_seq_)
        highest_command_seq_ = input.command_seq;
    enter_safe(EXPLICIT_STOP);
    return true;
}

// Kiểm tra phiên, số thứ tự và backend rồi trả kết quả mở khóa.
// Thành công chỉ vào SAFE_ARMED; cần control mới và ACK backend trước khi CONTROLLED.
VehicleSafety::ArmResult VehicleSafety::unstop(const protocol::Unstop& input,
                                                TimePoint now) noexcept {
    tick(now);
    if (!valid_new_sequence(input.command_seq)) return ArmResult::StaleSequence;
    if (!peer_active_) return ArmResult::NotReady;
    highest_command_seq_ = input.command_seq;
    if (backend_fault_ || epoch_exhausted_) return ArmResult::BackendFault;
    if (!backend_ready_) return ArmResult::NotReady;
    if (armed_) return ArmResult::InvalidState;

    // Thành công chỉ mở latch SAFE_ARMED, không chạy xe và không xóa SAFE reason.
    armed_ = true;
    controlled_ = false;
    armed_after_seq_ = input.command_seq;
    pending_backend_.reset();
    latest_backend_.reset();
    freshness_active_ = false;
    last_valid_control_.reset();
    return ArmResult::Ok;
}

// Chỉ nhận ACK đúng lệnh đang chờ và epoch còn hiệu lực sau khi kiểm tra timeout.
// Khi hợp lệ, vào CONTROLLED và cập nhật số thứ tự, ga/góc lái đã áp dụng.
bool VehicleSafety::backend_accepted(std::uint32_t sequence,
                                      std::uint64_t epoch, TimePoint now) noexcept {
    tick(now);
    if (!peer_active_ || !armed_ || backend_fault_ || !freshness_active_ ||
        !pending_backend_ || epoch != epoch_ ||
        pending_backend_->epoch != epoch ||
        pending_backend_->sequence != sequence) return false;

    // Chỉ ACK của setpoint đang còn hiệu lực mới được chuyển sang CONTROLLED.
    controlled_ = true;
    last_applied_seq_ = sequence;
    applied_throttle_ = pending_backend_->throttle;
    applied_steering_ = pending_backend_->steering;
    safe_reason_ = FRESH_CONTROL;
    pending_backend_.reset();
    return true;
}

// Ghi nhận lỗi backend và khóa SAFE, vô hiệu hóa các lệnh của đợt điều khiển cũ.
void VehicleSafety::backend_fault() noexcept {
    backend_fault_ = true;
    enter_safe(BACKEND_FAULT_REASON);
}

// Xóa cờ lỗi backend nhưng giữ khóa và lý do SAFE, không tự khôi phục chuyển động.
void VehicleSafety::backend_recovered() noexcept {
    // Hết lỗi backend KHÔNG tự arm hoặc replay lệnh điều khiển cũ.
    if (!epoch_exhausted_) backend_fault_ = false;
}

// Cập nhật mức sẵn sàng backend; mất sẵn sàng buộc SAFE, sẵn sàng không tự arm.
void VehicleSafety::set_backend_ready(bool ready) noexcept {
    backend_ready_ = ready;
    if (!ready) {
        const auto reason = backend_fault_ || safe_reason_ == BACKEND_FAULT_REASON
            ? BACKEND_FAULT_REASON
            : (safe_reason_ == EXPLICIT_STOP || safe_reason_ == CONTROL_TIMEOUT_REASON
                ? safe_reason_ : WAITING_FOR_CONTROL);
        if (armed_) enter_safe(reason);
        else safe_reason_ = reason;
    }
}

// Khóa SAFE khi control của đợt đang hoạt động cũ ít nhất 250 ms.
// Trả true chỉ khi lần kiểm tra này gây chuyển trạng thái do timeout.
bool VehicleSafety::tick(TimePoint now) noexcept {
    if (!freshness_active_ || !last_valid_control_) return false;
    if (now - *last_valid_control_ < CONTROL_TIMEOUT) return false;
    enter_safe(CONTROL_TIMEOUT_REASON);
    return true;
}

// Tạo trạng thái wire: chỉ báo CONTROLLED sau ACK hợp lệ, còn lại báo SAFE cùng lý do.
protocol::VehicleStatus VehicleSafety::status() const noexcept {
    return protocol::VehicleStatus{static_cast<std::uint8_t>(controlled_ ? 1 : 0),
                                   static_cast<std::uint8_t>(controlled_ ? FRESH_CONTROL : safe_reason_)};
}

} // namespace vctl::vehicle
