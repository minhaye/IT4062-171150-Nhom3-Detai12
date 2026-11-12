#pragma once

// Controller-private scheduling; TxCursor itself has no event/STOP policy.
#include <algorithm>
#include <cerrno>
#include <deque>
#include <utility>

#include "state_machine.hpp"
#include "vctl/transport.hpp"

namespace vctl::controller {

// One monotonic nominal schedule per publishing episode, not a control FIFO.
// Missed slots are skipped in O(1), including while required/partial TX blocks
// sampling. A late pass may sample once; it never replays missed snapshots.
class ControllerPublicationSchedule {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::milliseconds period{50};

    void synchronize(bool publishing, Clock::time_point now) {
        if (!publishing) deadline_.reset();
        else if (!deadline_) deadline_ = now + period;
    }

    bool take_due(Clock::time_point now) {
        if (!deadline_ || now < *deadline_) return false;
        *deadline_ += period * ((now - *deadline_) / period + 1);
        return true;
    }

    int poll_timeout_ms(Clock::time_point now,
                        std::optional<Clock::time_point> other_deadline) const {
        auto deadline = other_deadline;
        if (deadline_ && (!deadline || *deadline_ < *deadline)) deadline = deadline_;
        if (!deadline) return 25; // Keep the existing signal-service cap.
        if (*deadline <= now) return 0;
        // Round UP: sub-ms remaining time must not cause a zero-timeout spin.
        const auto wait = std::chrono::ceil<std::chrono::milliseconds>(*deadline - now).count();
        return static_cast<int>(std::min<decltype(wait)>(25, wait));
    }

private:
    std::optional<Clock::time_point> deadline_;
};

class ControllerTx {
public:
    static constexpr std::size_t event_limit = 16; // Excludes current frame.

    explicit ControllerTx(ControllerStateMachine& state) : state_(state) {}

    bool empty() const noexcept { return cursor_.empty() && events_.empty(); }
    bool failed() const noexcept { return failed_; }
    std::size_t queued_events() const noexcept { return events_.size(); }

    // OFFLINE is a local stop and a TX retirement boundary, not a new
    // Controller session. Never rewind the shared command sequence.
    // False means terminal retirement: the owner MUST close the socket.
    bool on_peer_offline() {
        state_.set_peer_readiness(PeerReadiness::Offline);
        if (failed_) return false;
        const auto stale = [](Kind kind) {
            return kind == Kind::Control || kind == Kind::Unstop;
        };
        if (!cursor_.empty() && stale(current_kind_)) {
            if (cursor_.started()) {
                // Completing old motion/UNSTOP could reach a replacement peer.
                // Do not truncate and continue; retire the entire stream.
                fail();
                return false;
            }
            cursor_.clear(); // Exactly zero bytes entered the live stream.
        }
        events_.erase(std::remove_if(events_.begin(), events_.end(),
            [&](const Frame& pending) { return stale(pending.kind); }), events_.end());
        // Previously accepted STOPs/other required events keep FIFO order,
        // including any partial current STOP. OFFLINE creates no new STOP.
        select_next();
        return true;
    }

    // Ordinary controls have no FIFO or pending snapshot: sample again on the
    // next publication tick once TX is empty. Never retain motion after STOP.
    bool enqueue(const vctl::protocol::Message& message) {
        if (state_.sequence_exhausted()) fail();
        if (failed_) return false;
        const bool control = std::holds_alternative<vctl::protocol::ControlState>(message);
        if (control && (!state_.should_publish_control() || !empty())) return false;
        if (std::holds_alternative<vctl::protocol::Unstop>(message) &&
            (state_.connection_state() != ConnectionState::Authenticated ||
             state_.peer_readiness() != PeerReadiness::Online)) return false;

        auto encoded = vctl::protocol::encode_frame(message);
        if (!std::holds_alternative<std::vector<std::uint8_t>>(encoded)) {
            fail();
            return false;
        }
        Frame frame{std::get<std::vector<std::uint8_t>>(std::move(encoded)), Kind::Event, 0};
        if (control) frame.kind = Kind::Control;
        if (const auto* unstop = std::get_if<vctl::protocol::Unstop>(&message)) {
            frame.kind = Kind::Unstop;
            frame.unstop_seq = unstop->command_seq;
        }
        if (std::holds_alternative<vctl::protocol::Stop>(message)) {
            // A STOP cancels zero-byte UNSTOP, but never an earlier STOP/event.
            // A partial UNSTOP must finish; its canceled result cannot arm.
            if (!cursor_.started() && (current_kind_ == Kind::Control ||
                                      current_kind_ == Kind::Unstop)) {
                cursor_.clear();
            }
            events_.erase(std::remove_if(events_.begin(), events_.end(),
                [](const Frame& pending) { return pending.kind == Kind::Unstop; }), events_.end());
        }
        if (cursor_.empty() && events_.empty()) {
            install(std::move(frame));
        } else {
            if (events_.size() == event_limit) {
                fail(); // Required events are NOT silently dropped/coalesced.
                return false;
            }
            events_.push_back(std::move(frame));
            select_next();
        }
        return true;
    }

    // Exactly one nonblocking send attempt per loop. Tests supply controlled
    // byte counts/errors; production supplies the unchanged shared send_some.
    template <typename Send>
    vctl::net::IoResult send_one(Send&& send, std::chrono::steady_clock::time_point now) {
        return send_one(std::forward<Send>(send), [now] { return now; });
    }

    // Production samples the clock AFTER the final successful send returns.
    // The fixed-time overload above keeps deterministic syscall tests simple.
    template <typename Send, typename Now>
    vctl::net::IoResult send_one(Send&& send, Now&& now) {
        if (state_.sequence_exhausted()) fail();
        if (failed_) return {vctl::net::IoStatus::Error, 0, EIO};
        select_next();
        if (cursor_.empty()) return {vctl::net::IoStatus::WouldBlock, 0, 0};
        auto io = send(cursor_.current_data(), cursor_.remaining());
        if (io.status == vctl::net::IoStatus::Progress) {
            if (io.bytes == 0 || !cursor_.advance(io.bytes)) {
                fail();
                return {vctl::net::IoStatus::Error, 0, EIO};
            }
            if (cursor_.empty()) {
                if (current_kind_ == Kind::Unstop) {
                    state_.mark_unstop_fully_sent(current_unstop_seq_, now());
                }
                select_next();
            }
        } else if (io.status == vctl::net::IoStatus::Error ||
                   io.status == vctl::net::IoStatus::Closed) {
            fail();
        }
        return io;
    }

    // Teardown only: caller must close the socket, never continue this stream.
    void fail() {
        failed_ = true;
        state_.on_disconnected();
        cursor_.clear();
        events_.clear();
    }

private:
    enum class Kind { Event, Control, Unstop };
    struct Frame {
        std::vector<std::uint8_t> bytes;
        Kind kind;
        std::uint32_t unstop_seq;
    };

    void install(Frame frame) {
        current_kind_ = frame.kind;
        current_unstop_seq_ = frame.unstop_seq;
        if (!cursor_.set_unsent_frame(std::move(frame.bytes))) fail();
    }

    void select_next() {
        if (!cursor_.empty() || events_.empty()) return;
        auto frame = std::move(events_.front());
        events_.pop_front();
        install(std::move(frame));
    }

    ControllerStateMachine& state_;
    vctl::net::TxCursor cursor_;
    std::deque<Frame> events_;
    Kind current_kind_ = Kind::Event;
    std::uint32_t current_unstop_seq_ = 0;
    bool failed_ = false;
};

} // namespace vctl::controller
