#pragma once

#include <array>
#include "control_gate.h"

namespace car {
struct Mail {
    std::array<uint8_t, CMD_SIZE + 1> data{};
    size_t size = 0;
    uint32_t received = 0;
};

// Shared between BLE callbacks and loop(). Callers serialize access, including
// handling the current generation's output changes.
class SessionMailbox {
public:
    static constexpr uint16_t NONE = 0xffff;
    struct Batch {
        uint16_t owner;
        uint32_t generation;
        Mail mail;
        bool pending, overflow, subscribed;
    };

    bool connect(uint16_t handle) {
        if (owner_ != NONE) return false;
        replace(handle);
        return true;
    }

    void disconnect(uint16_t handle) {
        if (owner_ == handle) replace(NONE);
    }

    void receive(uint16_t handle, const Mail& mail) {
        if (owner_ != handle) return;
        if (pending_) overflow_ = true;
        else {
            mail_ = mail;
            pending_ = true;
        }
    }

    void subscribe(uint16_t handle, bool enabled) {
        if (owner_ != handle) return;
        if (subscribed_ && !enabled) overflow_ = true;
        subscribed_ = enabled;
    }

    void failed_ack() {
        if (owner_ != NONE) overflow_ = true;
    }

    Batch take() {
        const Batch batch{owner_, generation_, mail_, pending_, overflow_, subscribed_};
        pending_ = overflow_ = false;
        return batch;
    }

    bool pending() const { return pending_; }

    bool current(const Batch& batch) const {
        return same_session(batch) && !overflow_;
    }

    bool same_session(const Batch& batch) const {
        return batch.owner != NONE && owner_ == batch.owner && generation_ == batch.generation;
    }

private:
    void replace(uint16_t handle) {
        owner_ = handle;
        ++generation_;
        pending_ = overflow_ = subscribed_ = false;
    }

    uint16_t owner_ = NONE;
    uint32_t generation_ = 0;
    Mail mail_{};
    bool pending_ = false, overflow_ = false, subscribed_ = false;
};
} // namespace car
