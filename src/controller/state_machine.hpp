#pragma once

// state_machine.hpp — Controller State Machine
// Manages connection, peer readiness, operator control states, sequence numbers, and timers.

#include <chrono>
#include <cstdint>
#include <optional>

#include "vctl/protocol.hpp"

namespace vctl::controller {

// ─── States ──────────────────────────────────────────────────────────────────

enum class ConnectionState {
    Disconnected,
    Connecting,
    Authenticating,
    Authenticated
};

enum class PeerReadiness {
    Offline,
    Online
};

enum class OperatorState {
    Stopped,
    WaitingUnstopResult,
    ArmedWaitInput,
    Publishing
};

struct UnstopTransaction {
    std::uint32_t command_seq = 0;
    bool send_completed = false;
    std::chrono::steady_clock::time_point send_completed_time{};
    std::chrono::steady_clock::time_point deadline{};
};

// ─── State Machine ───────────────────────────────────────────────────────────

class ControllerStateMachine {
public:
    explicit ControllerStateMachine(std::uint32_t operator_idle_ms = 2000,
                                   std::uint32_t auth_timeout_ms = 7000)
        : operator_idle_ms_(operator_idle_ms),
          auth_timeout_ms_(auth_timeout_ms) {}

    // Lifecycle transitions
    void on_tcp_connected(std::chrono::steady_clock::time_point now) {
        conn_state_ = ConnectionState::Authenticating;
        auth_connected_time_ = now;
        auth_deadline_ = now + std::chrono::milliseconds(auth_timeout_ms_);
    }

    void on_authenticated(std::chrono::steady_clock::time_point now) {
        conn_state_ = ConnectionState::Authenticated;
        peer_readiness_ = PeerReadiness::Offline;
        op_state_ = OperatorState::Stopped;
        command_seq_ = 0; // First command emitted will be 1
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
        last_activity_time_ = now;
    }

    void on_disconnected() {
        conn_state_ = ConnectionState::Disconnected;
        peer_readiness_ = PeerReadiness::Offline;
        op_state_ = OperatorState::Stopped;
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
    }

    void set_peer_readiness(PeerReadiness readiness) {
        peer_readiness_ = readiness;
        if (readiness == PeerReadiness::Offline) {
            // When peer goes offline, pause publications, stop locally, reset setpoint
            op_state_ = OperatorState::Stopped;
            desired_throttle_ = 0;
            desired_steering_ = 0;
            pending_unstop_.reset();
        }
    }

    // Sequence generator: monotonic, positive, shared across ControlState/Stop/Unstop
    std::uint32_t next_seq() {
        ++command_seq_;
        return command_seq_;
    }

    std::uint32_t current_seq() const noexcept { return command_seq_; }

    // Human commands
    bool can_unstop() const noexcept {
        return conn_state_ == ConnectionState::Authenticated &&
               peer_readiness_ == PeerReadiness::Online &&
               op_state_ == OperatorState::Stopped;
    }

    std::optional<vctl::protocol::Unstop> handle_user_unstop(std::chrono::steady_clock::time_point now) {
        if (!can_unstop()) return std::nullopt;

        const std::uint32_t seq = next_seq();
        UnstopTransaction tx;
        tx.command_seq = seq;
        tx.send_completed = false;
        pending_unstop_ = tx;
        op_state_ = OperatorState::WaitingUnstopResult;
        last_activity_time_ = now; // Valid command committed

        vctl::protocol::Unstop msg;
        msg.command_seq = seq;
        return msg;
    }

    // Start 1000ms deadline only AFTER entire frame is sent into local socket
    void mark_unstop_fully_sent(std::chrono::steady_clock::time_point now) {
        if (pending_unstop_.has_value() && !pending_unstop_->send_completed) {
            pending_unstop_->send_completed = true;
            pending_unstop_->send_completed_time = now;
            pending_unstop_->deadline = now + std::chrono::milliseconds(1000);
        }
    }

    enum class UnstopResultOutcome {
        Armed,
        Rejected,
        Ignored
    };

    UnstopResultOutcome handle_unstop_result(const vctl::protocol::UnstopResult& res) {
        if (!pending_unstop_.has_value()) {
            return UnstopResultOutcome::Ignored;
        }
        if (res.command_seq != pending_unstop_->command_seq) {
            // Mismatched or stale sequence: ignore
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

    enum class SetResult {
        AcceptedNewPublishing,
        AcceptedUpdatedSetpoint,
        RejectedNotArmed
    };

    SetResult handle_user_set(std::int16_t throttle, std::int16_t steering,
                              std::chrono::steady_clock::time_point now) {
        if (op_state_ == OperatorState::ArmedWaitInput) {
            desired_throttle_ = throttle;
            desired_steering_ = steering;
            op_state_ = OperatorState::Publishing;
            last_activity_time_ = now; // Valid command committed
            return SetResult::AcceptedNewPublishing;
        } else if (op_state_ == OperatorState::Publishing) {
            desired_throttle_ = throttle;
            desired_steering_ = steering;
            last_activity_time_ = now; // Valid command committed
            return SetResult::AcceptedUpdatedSetpoint;
        }
        // Rejected if STOPPED or WAITING_UNSTOP_RESULT: does NOT change state, does NOT refresh idle
        return SetResult::RejectedNotArmed;
    }

    std::optional<vctl::protocol::Stop> handle_user_stop(std::chrono::steady_clock::time_point now) {
        op_state_ = OperatorState::Stopped;
        desired_throttle_ = 0;
        desired_steering_ = 0;
        pending_unstop_.reset();
        last_activity_time_ = now; // Valid command committed

        if (conn_state_ == ConnectionState::Authenticated &&
            peer_readiness_ == PeerReadiness::Online) {
            vctl::protocol::Stop msg;
            msg.command_seq = next_seq();
            msg.reason = 1; // USER_REQUEST
            return msg;
        }
        return std::nullopt;
    }

    // Timeout management
    struct TimeoutEvents {
        bool auth_timed_out = false;
        bool unstop_timed_out = false;
        std::optional<vctl::protocol::Stop> idle_stop;
    };

    TimeoutEvents check_timeouts(std::chrono::steady_clock::time_point now) {
        TimeoutEvents ev;

        // 1. Auth timeout (7000ms from connect)
        if (conn_state_ == ConnectionState::Authenticating) {
            if (now >= auth_deadline_) {
                ev.auth_timed_out = true;
                conn_state_ = ConnectionState::Disconnected;
            }
        }

        // 2. UNSTOP timeout (1000ms from full frame send)
        if (pending_unstop_.has_value() && pending_unstop_->send_completed) {
            if (now >= pending_unstop_->deadline) {
                pending_unstop_.reset();
                op_state_ = OperatorState::Stopped;
                desired_throttle_ = 0;
                desired_steering_ = 0;
                ev.unstop_timed_out = true;
            }
        }

        // 3. Operator idle timeout (2000ms from last valid committed command)
        // Applies to WAITING_UNSTOP_RESULT, ARMED_WAIT_INPUT, and PUBLISHING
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
                    msg.reason = 2; // OPERATOR_IDLE
                    ev.idle_stop = msg;
                }
            }
        }

        return ev;
    }

    bool should_publish_control() const noexcept {
        return op_state_ == OperatorState::Publishing &&
               conn_state_ == ConnectionState::Authenticated &&
               peer_readiness_ == PeerReadiness::Online;
    }

    vctl::protocol::ControlState create_control_state() {
        vctl::protocol::ControlState msg;
        msg.control_seq = next_seq();
        msg.throttle = desired_throttle_;
        msg.steering = desired_steering_;
        return msg;
    }

    // Accessors
    ConnectionState connection_state() const noexcept { return conn_state_; }
    PeerReadiness peer_readiness() const noexcept { return peer_readiness_; }
    OperatorState operator_state() const noexcept { return op_state_; }
    std::int16_t desired_throttle() const noexcept { return desired_throttle_; }
    std::int16_t desired_steering() const noexcept { return desired_steering_; }

private:
    std::uint32_t operator_idle_ms_ = 2000;
    std::uint32_t auth_timeout_ms_  = 7000;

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

