#pragma once

#include "server/pairing/pair_registry.hpp"
#include "vctl/protocol.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace vctl::server {

// Chính sách một CONTROL_STATE đang gửi/chờ receipt + một snapshot mới nhất.
// Đây là state machine độc lập socket; TX scheduler sẽ nối vào ở patch kế tiếp.
class ControlGate {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    enum class Stage { Idle, Selected, PartialTx, AwaitReceipt };
    enum class Receipt { Matched, Unsolicited, TooEarly, WrongSequence, Expired };

    static constexpr auto RECEIPT_TIMEOUT = std::chrono::milliseconds(500);

    struct Snapshot {
        protocol::ControlState control{};
        ConnectionGeneration controller_generation = 0;
    };

    // Các snapshot hợp lệ đã được Server kiểm tra trước khi gọi offer().
    // Stage Selected còn có thể bị thay thế vì chưa gửi byte nào.
    void offer(const protocol::ControlState& control,
               ConnectionGeneration controller_generation) noexcept;

    // Trả giai đoạn hiện tại của luồng gửi điều khiển.
    Stage stage() const noexcept { return stage_; }
    // Trả snapshot được chọn, đang gửi dở hoặc đang chờ receipt.
    const std::optional<Snapshot>& selected() const noexcept { return selected_; }
    // Trả snapshot mới nhất đang chờ barrier được giải phóng.
    const std::optional<Snapshot>& latest_pending() const noexcept { return pending_; }

    // Gọi khi send() thực sự ghi >0 bytes thuộc CONTROL_STATE hiện tại.
    // Khi đó khung không còn được thay thế hay hủy giữa chừng.
    bool on_positive_tx(std::size_t bytes) noexcept;

    // Gọi CHỈ sau khi toàn bộ frame đã được local send() chấp nhận.
    // Deadline bắt đầu ở đây, không phải khi frame được chọn hay gửi byte đầu.
    bool on_full_tx(TimePoint now) noexcept;

    // Bắt buộc receipt đúng seq, đúng phase và trước deadline.
    // Khi thành công có thể chọn newest pending nếu phiên cũ chưa retired.
    Receipt acknowledge(std::uint32_t control_seq, TimePoint now) noexcept;

    // Kiểm tra hạn receipt bằng thời gian đơn điệu do bên gọi cung cấp.
    bool receipt_expired(TimePoint now) const noexcept;
    // Trả mốc hết hạn receipt chỉ khi khung đã gửi trọn và đang chờ CONTROL_RECEIVED.
    std::optional<TimePoint> receipt_deadline() const noexcept {
        return stage_ == Stage::AwaitReceipt ? receipt_deadline_ : std::nullopt;
    }
    // Cho biết còn barrier của Controller đã rời đi hay không.
    bool has_retiring_barrier() const noexcept;
    // Cho biết có khung gửi dở hoặc đang chờ receipt hay không.
    bool has_outstanding_barrier() const noexcept;

    // STOP loại bỏ normal controls chưa phát byte; không hủy partial/receipt.
    void stop_normal_controls() noexcept;

    // Controller cũ rời đi: drop snapshot chưa gửi và pending, nhưng giữ
    // nguyên partial/receipt cho Vehicle hoàn tất trước khi thay phiên.
    void retire_controller(ConnectionGeneration generation) noexcept;

    // Chỉ gọi khi Vehicle session đóng; không mang state qua TCP session mới.
    void reset_for_vehicle_disconnect() noexcept;

private:
    Stage stage_ = Stage::Idle;
    std::optional<Snapshot> selected_;
    std::optional<Snapshot> pending_;
    std::optional<TimePoint> receipt_deadline_;
    bool retiring_barrier_ = false;
};

} // namespace vctl::server
