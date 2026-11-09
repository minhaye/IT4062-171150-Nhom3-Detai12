#include "server/control_gate.hpp"

namespace vctl::server {

void ControlGate::offer(const protocol::ControlState& control,
                        ConnectionGeneration controller_generation) noexcept {
    if (controller_generation == 0 || retiring_barrier_) return;
    Snapshot latest{control, controller_generation};
    if (stage_ == Stage::Idle || stage_ == Stage::Selected) {
        // Zero-byte selected là replaceable. Tuyệt đối không tạo FIFO controls.
        selected_ = latest;
        stage_ = Stage::Selected;
    } else {
        pending_ = latest;
    }
}

bool ControlGate::on_positive_tx(std::size_t bytes) noexcept {
    if (bytes == 0 || !selected_) return false;
    if (stage_ == Stage::Selected) {
        stage_ = Stage::PartialTx;
        return true;
    }
    return stage_ == Stage::PartialTx;
}

bool ControlGate::on_full_tx(TimePoint now) noexcept {
    if (stage_ != Stage::PartialTx || !selected_) return false;
    stage_ = Stage::AwaitReceipt;
    receipt_deadline_ = now + RECEIPT_TIMEOUT;
    return true;
}

ControlGate::Receipt ControlGate::acknowledge(std::uint32_t seq, TimePoint now) noexcept {
    if (stage_ == Stage::Idle || stage_ == Stage::Selected) return Receipt::Unsolicited;
    if (stage_ == Stage::PartialTx) return Receipt::TooEarly;
    if (!selected_ || !receipt_deadline_) return Receipt::Unsolicited;
    // Monotonic deadline luôn được kiểm tra trước khi chấp nhận receipt.
    if (now >= *receipt_deadline_) return Receipt::Expired;
    if (seq != selected_->control.control_seq) return Receipt::WrongSequence;

    selected_.reset();
    receipt_deadline_.reset();
    stage_ = Stage::Idle;
    if (retiring_barrier_) {
        // Giữ nguyên safety: không replay control của Controller đã thoát.
        retiring_barrier_ = false;
        pending_.reset();
    } else if (pending_) {
        selected_ = pending_;
        pending_.reset();
        stage_ = Stage::Selected;
    }
    return Receipt::Matched;
}

bool ControlGate::receipt_expired(TimePoint now) const noexcept {
    return stage_ == Stage::AwaitReceipt && receipt_deadline_ &&
           now >= *receipt_deadline_;
}

bool ControlGate::has_outstanding_barrier() const noexcept {
    return stage_ == Stage::PartialTx || stage_ == Stage::AwaitReceipt;
}

bool ControlGate::has_retiring_barrier() const noexcept {
    return retiring_barrier_ && has_outstanding_barrier();
}

void ControlGate::stop_normal_controls() noexcept {
    pending_.reset();
    if (stage_ == Stage::Selected) {
        // Phải đồng thời hủy TxCursor zero-byte ở tầng TX scheduler.
        selected_.reset();
        stage_ = Stage::Idle;
    }
}

void ControlGate::retire_controller(ConnectionGeneration generation) noexcept {
    if (generation == 0) return;
    if (pending_ && pending_->controller_generation == generation) pending_.reset();
    if (!selected_ || selected_->controller_generation != generation) return;
    if (stage_ == Stage::Selected) {
        selected_.reset();
        stage_ = Stage::Idle;
    } else if (has_outstanding_barrier()) {
        retiring_barrier_ = true;
    }
}

void ControlGate::reset_for_vehicle_disconnect() noexcept {
    selected_.reset();
    pending_.reset();
    receipt_deadline_.reset();
    retiring_barrier_ = false;
    stage_ = Stage::Idle;
}

} // namespace vctl::server
