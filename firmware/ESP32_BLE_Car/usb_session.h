#pragma once

#include <array>
#include <cstdint>
#include "bench_run.h"
#include "drive_mode.h"
#include "usb_pulse.h"

namespace car::usb {
struct Session {
    static constexpr uint32_t UNPLUG_DEBOUNCE_MS = 50;
    static constexpr uint32_t SETTLE_US = 2000000 / car::PWM_FREQ;

    enum class Phase { idle, configure, startup_stop, running };

    Phase phase = Phase::idle;
    Parser parser{};
    Frame neutral_reply{};
    ReplyTx tx{};
    Pulse pulse{};
    uint32_t pulse_limit = 0;
    uint64_t identity = 0;
    uint32_t next_request = 0, last_request = 0, tx_request = 0;
    unsigned pressure = 0, short_writes = 0, unplug_glitches = 0;
    bool tx_pressured = false, tx_short = false;
    uint8_t tx_rejection = car::OK;
    bool pending_retire_after_neutral = false;
    uint8_t pending_retire_detail = car::OK;
    bool unplug_pending = false;
    uint32_t unplug_since = 0;
    bool pwm_zero_settled = false;
    uint32_t pwm_zero_at_us = 0;
    const char* last_end = "boot";
    uint32_t last_end_request = 0;
    unsigned last_end_detail = 0;

    void init_boot(unsigned reset_reason) {
        last_end = "boot";
        last_end_request = 0;
        last_end_detail = reset_reason;
    }

    void mark_zero_written(uint32_t now_us) {
        pwm_zero_at_us = now_us;
        pwm_zero_settled = false;
    }

    template<class Host>
    bool motor_outputs_zero(Host& host) {
        if (host.outputs_faulted() || !host.ramp_at_zero()) {
            pwm_zero_settled = false;
            return false;
        }
        if (!pwm_zero_settled) {
            if (host.now_us() - pwm_zero_at_us < SETTLE_US) return false;
            pwm_zero_settled = true;
        }
        return host.read_all_pwm_zero();
    }

    template<class Host>
    void retire(Host& host, uint32_t now, const char* event, unsigned detail = 0) {
        const bool active = identity != 0;
        phase = Phase::idle;
        identity = 0;
        neutral_reply = {};
        tx = {};
        pulse_limit = 0;
        pulse = {};
        tx_rejection = car::OK;
        pending_retire_after_neutral = false;
        pending_retire_detail = car::OK;
        host.fault(now, car::End::fault);
        if (active) {
            last_end = event;
            last_end_request = last_request;
            last_end_detail = detail;
            host.log(event, last_request, detail, pressure, short_writes);
        }
    }

    void send(const Frame& frame, uint32_t now, uint8_t rejection = car::OK) {
        tx.start(frame, now);
        tx_request = frame.request;
        tx_pressured = tx_short = false;
        tx_rejection = rejection;
    }

    template<class Host>
    void handle(Host& host, const Frame& frame, uint32_t now) {
        if (frame.kind == hello && frame.identity && frame.request == 0) {
            // HELLO can only retire the old session. Only the new board-generated
            // token can complete configuration, even if the board just rebooted.
            if (identity) retire(host, now, "new-hello");
            else host.log(last_end, last_end_request, last_end_detail, pressure, short_writes);
            host.gate().reset(now);
            host.force_safe(now, car::End::none);
            if (host.outputs_faulted()) {
                host.log("pwm-fault", 0, 0, pressure, short_writes);
                return;
            }
            identity = host.random_token();
            if (!identity) {
                retire(host, now, "token-fault");
                return;
            }
            phase = Phase::configure;
            last_request = 0;
            next_request = 1;
            neutral_reply = {challenge, frame.identity, frame.request};
            write_le(neutral_reply.payload.data(), identity, 8);
            return;
        }
        // Bench STOP can overtake a canceled command's ACK. It cuts PWM now,
        // lets any preceding framed reply finish, then confirms settled zero.
        if (frame.kind == bench_stop && pulse_limit && phase == Phase::running &&
            frame.identity == identity && next_request && frame.request != UINT32_MAX &&
            (frame.request == next_request || frame.request == next_request + 1) &&
            !neutral_reply.kind) {
            last_request = frame.request;
            next_request = frame.request + 1;
            host.gate().stop();
            host.gate().expected = 1;
            pulse = {};
            host.force_safe(now, car::End::stop);
            neutral_reply = {bench_stopped, identity, frame.request};
            return;
        }
        if (!identity || frame.identity != identity) {
            retire(host, now, "session-mismatch", frame.request);
            return;
        }
        if (!next_request || frame.request != next_request || neutral_reply.kind || tx.busy()) {
            retire(host, now, "request-order", frame.request);
            return;
        }
        last_request = frame.request;
        ++next_request;
        if (frame.kind == config && phase == Phase::configure) {
            const uint8_t choice = frame.payload[0];
            const auto mode = car::parse_drive_mode(frame.payload[0]);
            if ((choice != 'B' && choice != 'E' &&
                 (mode == car::DriveMode::none || choice != uint8_t(mode))) ||
                host.gate().armed || host.gate().fault || host.target_pending() || !motor_outputs_zero(host)) {
                retire(host, now, "config-rejected", choice);
                return;
            }
            host.drive_mode() = mode;
            pulse_limit = choice == 'B' ? Pulse::SHORT_MS : choice == 'E' ? Pulse::EXTENDED_MS : 0;
            phase = Phase::startup_stop;
            send({config_ack, identity, frame.request, {choice}}, now);
            return;
        }
        if (frame.kind == car::usb::pulse && pulse_limit && phase == Phase::running) {
            unsigned reason = 0;
            if (host.gate().armed) reason = 1;
            else if (host.gate().fault) reason = 2;
            else if (!motor_outputs_zero(host)) reason = 3;
            else if (now - parser.received >= car::MAX_MAIL_AGE_MS) reason = 4;
            else if (!pulse.prepare(frame, pulse_limit)) reason = 5;
            if (reason) {
                retire(host, now, "pulse-rejected", reason);
                return;
            }
            send({pulse_ack, identity, frame.request, frame.payload}, now);
            return;
        }
        if (frame.kind != command ||
            (phase != Phase::running &&
             !(phase == Phase::startup_stop && frame.payload[0] == car::STOP))) {
            retire(host, now, "phase-rejected", frame.kind);
            return;
        }
        if (pulse_limit && !pulse.allows(frame.payload.data())) {
            retire(host, now, "pulse-command-rejected", frame.payload[0]);
            return;
        }

        car::Mail mail;
        mail.size = car::CMD_SIZE;
        mail.received = parser.received;
        for (size_t i = 0; i < mail.size; ++i) mail.data[i] = frame.payload[i];
        const auto ack_bytes = host.apply_command(mail, now);
        if (pulse_limit && ack_bytes[3] == car::OK && ack_bytes[0] == car::DRIVE) pulse.refresh(now);
        Frame reply{ack, identity, frame.request};
        for (size_t i = 0; i < ack_bytes.size(); ++i) reply.payload[i] = ack_bytes[i];
        if (ack_bytes[3] == car::OK && ack_bytes[0] == car::STOP) {
            pulse = {};
            neutral_reply = reply;
        } else {
            send(reply, now, ack_bytes[3]);
        }
    }

    template<class Host>
    void service(Host& host) {
        auto now = host.now_ms();
        if (host.service_gate_timeout(now)) {
            const char* event = now - host.gate().last >= car::WATCHDOG_MS ? "watchdog" : "motion-lease";
            if (tx.busy()) retire(host, now, event);
            else host.log(event, last_request, 0, pressure, short_writes);
        }
        if (pulse.expire(now)) {
            host.gate().stop();
            host.force_safe(now, car::End::timeout);
            host.log("pulse-deadline", last_request, 0, pressure, short_writes);
        }
        if (!host.is_plugged()) {
            if (!unplug_pending) {
                unplug_pending = true;
                unplug_since = now;
            }
            if (now - unplug_since >= UNPLUG_DEBOUNCE_MS) {
                if (identity) retire(host, now, "unplugged");
                parser = {};
                for (int i = 0; i < 64 && host.read_byte() >= 0; ++i) {}
                return;
            }
        } else if (unplug_pending) {
            const uint32_t glitch_ms = now - unplug_since;
            unplug_pending = false;
            ++unplug_glitches;
            host.log("unplug-glitch", last_request, unsigned(glitch_ms), pressure, short_writes);
        }
        if (parser.expire(now)) retire(host, now, "partial-rx-expired");
        for (int i = 0; i < 64; ++i) {
            const int byte = host.read_byte();
            if (byte < 0) break;
            Frame frame{};
            const auto result = parser.feed(byte, now, frame);
            if (result == Parser::invalid) retire(host, now, "malformed-rx");
            if (result == Parser::complete) handle(host, frame, now);
        }
        now = host.now_ms();
        if (!tx.busy() && neutral_reply.kind) {
            if (!pwm_zero_settled && host.now_us() - pwm_zero_at_us < SETTLE_US) return;
            if (!motor_outputs_zero(host)) {
                host.latch_outputs_fault();
                retire(host, now, "pwm-readback");
                return;
            }
            const auto reply = neutral_reply;
            neutral_reply = {};
            const bool deferred_retire = pending_retire_after_neutral;
            const uint8_t post_reject = deferred_retire ? pending_retire_detail : car::OK;
            pending_retire_after_neutral = false;
            pending_retire_detail = car::OK;
            send(reply, now, post_reject);
            if (reply.kind == ack) phase = Phase::running;
        }
        if (tx.busy()) {
            const auto result = tx.service(host.serial(), now);
            if ((result == ReplyTx::blocked || result == ReplyTx::pending) && !tx_pressured) {
                tx_pressured = true;
                ++pressure;
                host.log("tx-pressure", tx_request, 0, pressure, short_writes);
            }
            if (result == ReplyTx::short_write && !tx_short) {
                tx_short = true;
                ++short_writes;
                host.log("tx-short-write", tx_request, 0, pressure, short_writes);
            }
            if (result == ReplyTx::expired) {
                retire(host, now, "tx-deadline", tx_request);
            } else if (result == ReplyTx::sent && tx_rejection != car::OK) {
                if (neutral_reply.kind) {
                    pending_retire_after_neutral = true;
                    pending_retire_detail = tx_rejection;
                    tx_rejection = car::OK;
                } else {
                    retire(host, now, "command-rejected", tx_rejection);
                }
            }
        }
        host.service_ramp(now);
        if (!host.ramp_at_zero()) pwm_zero_settled = false;
        if (identity && host.outputs_faulted()) retire(host, now, "pwm-fault");
    }
};
} // namespace car::usb
