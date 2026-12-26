#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "motor_calibration.h"
#include "control_gate.h"
#include "src/it4062_drive/motor_outputs.h"

namespace car {

constexpr uint8_t CAL_REQ_MAGIC = 0xC1;
constexpr uint8_t CAL_ACK_MAGIC = 0xC2;
constexpr uint8_t CAL_OP_GET = 1;
constexpr uint8_t CAL_OP_SET = 2;

constexpr uint8_t CAL_OK = 0;
constexpr uint8_t CAL_BAD_FRAME = 1;
constexpr uint8_t CAL_BAD_SEQ = 2;
constexpr uint8_t CAL_OUT_OF_RANGE = 3;
constexpr uint8_t CAL_NOT_READY = 4;

constexpr size_t CAL_CMD_SIZE = 12;
constexpr size_t CAL_ACK_SIZE = 16;

struct CalMail {
    std::array<uint8_t, CAL_CMD_SIZE + 1> data{};
    size_t size = 0;
};

inline uint32_t cal_u32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline void cal_put16(uint8_t* p, uint16_t v) {
    p[0] = uint8_t(v & 0xffu);
    p[1] = uint8_t((v >> 8) & 0xffu);
}

inline void cal_put32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v & 0xffu);
    p[1] = uint8_t((v >> 8) & 0xffu);
    p[2] = uint8_t((v >> 16) & 0xffu);
    p[3] = uint8_t((v >> 24) & 0xffu);
}

inline uint16_t calibration_crc16(const uint8_t* data, size_t len) {
    uint16_t crc = 0xffffu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= uint16_t(data[i]) << 8;
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 0x8000u) ? uint16_t((crc << 1) ^ 0x1021u) : uint16_t(crc << 1);
        }
    }
    return crc;
}

inline uint16_t calibration_profile_crc(
    const Gains& gains,
    const Motors& motors,
    uint32_t revision,
    uint8_t schema = IT4062_MOTOR_CALIBRATION_SCHEMA_VERSION) {
    uint8_t sign_bits = 0;
    for (size_t i = 0; i < motors.size(); ++i) {
        if (motors[i].sign == 1) sign_bits |= uint8_t(1u << i);
    }
    uint8_t buf[10]{};
    buf[0] = schema;
    buf[1] = gains[0];
    buf[2] = gains[1];
    buf[3] = gains[2];
    buf[4] = gains[3];
    buf[5] = sign_bits;
    cal_put32(buf + 6, revision);
    return calibration_crc16(buf, sizeof(buf));
}

struct CalibrationState {
    Gains gains{{
        uint8_t(IT4062_M1_GAIN_PERCENT),
        uint8_t(IT4062_M2_GAIN_PERCENT),
        uint8_t(IT4062_M3_GAIN_PERCENT),
        uint8_t(IT4062_M4_GAIN_PERCENT)
    }};
    uint32_t revision = IT4062_MOTOR_CALIBRATION_REVISION;
    uint16_t last_seq = 0;

    void reset_session() {
        // Session reconnect resets sequence tracking only; active confirmed gains remain.
        last_seq = 0;
    }

    uint8_t handle(const uint8_t* data, size_t size, const Motors& motors, bool ready,
                   std::array<uint8_t, CAL_ACK_SIZE>& reply) {
        reply.fill(0);
        reply[0] = CAL_ACK_MAGIC;

        const uint8_t op = size >= 2 ? data[1] : 0;
        const uint16_t seq = size >= 4 ? u16(data + 2) : 0;
        reply[1] = op;
        cal_put16(reply.data() + 2, seq);

        auto finish = [&](uint8_t status, bool applied) -> uint8_t {
            reply[4] = status;
            reply[5] = applied ? 1 : 0;
            for (size_t i = 0; i < 4; ++i) reply[6 + i] = gains[i];
            cal_put32(reply.data() + 10, revision);
            cal_put16(reply.data() + 14, calibration_profile_crc(gains, motors, revision));
            return status;
        };

        if (size != CAL_CMD_SIZE || data[0] != CAL_REQ_MAGIC ||
            (op != CAL_OP_GET && op != CAL_OP_SET)) {
            return finish(CAL_BAD_FRAME, false);
        }

        if (seq == 0) {
            return finish(CAL_BAD_SEQ, false);
        }
        if (last_seq != 0) {
            const uint16_t diff = uint16_t(seq - last_seq);
            if (diff == 0 || diff >= 0x8000u) {
                return finish(CAL_BAD_SEQ, false);
            }
        }

        const Gains req_gains{{data[4], data[5], data[6], data[7]}};
        const uint32_t req_rev = cal_u32(data + 8);

        if (op == CAL_OP_GET) {
            if (req_gains != Gains{{0, 0, 0, 0}} || req_rev != 0) {
                return finish(CAL_BAD_FRAME, false);
            }
            if (!ready) {
                return finish(CAL_NOT_READY, false);
            }
            last_seq = seq;
            return finish(CAL_OK, false);
        }

        if (!valid_gains(req_gains) || req_rev < 1u) {
            return finish(CAL_OUT_OF_RANGE, false);
        }
        if (!ready) {
            return finish(CAL_NOT_READY, false);
        }

        gains = req_gains;
        revision = req_rev;
        last_seq = seq;
        return finish(CAL_OK, true);
    }
};

// Dedicated calibration mailbox decoupled from SessionMailbox so calibration
// writes never interfere with motion command framing or cause motion overflow.
class CalibrationMailbox {
public:
    static constexpr uint16_t NONE = 0xffffu;

    struct Batch {
        uint16_t owner = NONE;
        uint32_t generation = 0;
        CalMail mail{};
        bool pending = false;
        bool subscribed = false;
    };

    void sync(uint16_t owner, uint32_t generation) {
        if (owner != owner_ || generation != generation_) {
            owner_ = owner;
            generation_ = generation;
            pending_ = false;
            subscribed_ = false;
            mail_ = {};
        }
    }

    void subscribe(uint16_t handle, bool enabled) {
        if (owner_ != NONE && owner_ == handle) {
            subscribed_ = enabled;
        }
    }

    void receive(uint16_t handle, const CalMail& mail) {
        if (owner_ != NONE && owner_ == handle) {
            // Latest-only management request; never overflows motion SessionMailbox.
            mail_ = mail;
            pending_ = true;
        }
    }

    Batch take(uint16_t owner, uint32_t generation) {
        Batch b{owner_, generation_, mail_, pending_, subscribed_};
        if (owner != owner_ || generation != generation_) {
            b.pending = false;
            return b;
        }
        pending_ = false;
        return b;
    }

private:
    uint16_t owner_ = NONE;
    uint32_t generation_ = 0;
    CalMail mail_{};
    bool pending_ = false;
    bool subscribed_ = false;
};

} // namespace car
