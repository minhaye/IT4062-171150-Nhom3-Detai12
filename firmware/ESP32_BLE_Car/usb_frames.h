#pragma once

#include <array>
#include "control_gate.h"

namespace car::usb {
enum Kind : uint8_t {
    hello = 1, challenge, config, config_ack, command, ack,
    pulse, pulse_ack, bench_stop, bench_stopped
};
constexpr size_t PAYLOAD_SIZES[]{0, 0, 8, 1, 1, CMD_SIZE, ACK_SIZE, 7, 7, 0, 0};
constexpr size_t HEADER = 13, CRC = 2, MAX_PAYLOAD = 8;
constexpr size_t MAX_RAW = HEADER + MAX_PAYLOAD + CRC;
constexpr size_t MAX_WIRE = 2 * MAX_RAW + 2;

struct Frame {
    uint8_t kind;
    uint64_t identity;
    uint32_t request;
    std::array<uint8_t, MAX_PAYLOAD> payload{};
};

inline uint64_t read_le(const uint8_t* bytes, size_t size) {
    uint64_t value = 0;
    while (size) value = (value << 8) | bytes[--size];
    return value;
}

inline void write_le(uint8_t* bytes, uint64_t value, size_t size) {
    for (size_t i = 0; i < size; ++i, value >>= 8) bytes[i] = uint8_t(value);
}

inline uint16_t crc16(const uint8_t* bytes, size_t size) {
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < size; ++i) {
        crc ^= uint16_t(bytes[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc;
}

inline size_t encode(const Frame& frame, std::array<uint8_t, MAX_WIRE>& wire) {
    if (frame.kind < hello || frame.kind > bench_stopped) return 0;
    std::array<uint8_t, MAX_RAW> raw{};
    raw[0] = frame.kind;
    write_le(raw.data() + 1, frame.identity, 8);
    write_le(raw.data() + 9, frame.request, 4);
    const size_t size = HEADER + PAYLOAD_SIZES[frame.kind];
    for (size_t i = HEADER; i < size; ++i) raw[i] = frame.payload[i - HEADER];
    write_le(raw.data() + size, crc16(raw.data(), size), CRC);
    constexpr char hex[] = "0123456789abcdef";
    wire[0] = '!';
    size_t pos = 1;
    for (size_t i = 0; i < size + CRC; ++i) {
        wire[pos++] = hex[raw[i] >> 4];
        wire[pos++] = hex[raw[i] & 15];
    }
    wire[pos++] = '\n';
    return pos;
}

// One reply, never a command. Allow time for transient TX pressure without
// blocking the motor loop or restarting a frame after a short write.
class ReplyTx {
public:
    static constexpr uint32_t BUDGET_MS = 100;
    enum Result { blocked, short_write, pending, sent, expired };

    bool busy() const { return size_ != 0; }
    void start(const Frame& frame, uint32_t now) {
        size_ = encode(frame, wire_);
        offset_ = 0;
        started_ = now;
    }

    template<class SerialPort>
    Result service(SerialPort& port, uint32_t now) {
        if (now - started_ >= BUDGET_MS) return expired;
        const int room = port.availableForWrite();
        if (room <= 0) return blocked;
        const size_t remaining = size_ - offset_;
        const size_t count = size_t(room) < remaining ? size_t(room) : remaining;
        const size_t written = port.write(wire_.data() + offset_, count);
        offset_ += written;
        if (offset_ == size_) {
            size_ = 0;
            return sent;
        }
        return written < count ? short_write : pending;
    }

private:
    std::array<uint8_t, MAX_WIRE> wire_{};
    size_t size_ = 0, offset_ = 0;
    uint32_t started_ = 0;
};

class Parser {
public:
    enum Result { incomplete, complete, invalid };

    Result feed(int byte, uint32_t now, Frame& frame) {
        if (byte == '!') {
            const bool abandoned = active_;
            active_ = true;
            digits_ = 0;
            received = now;
            return abandoned ? invalid : incomplete;
        }
        if (!active_) return invalid;
        if (byte == '\n') {
            active_ = false;
            const size_t size = digits_ / 2;
            if (digits_ % 2 || size < HEADER + CRC || raw_[0] < hello || raw_[0] > bench_stopped ||
                size != HEADER + PAYLOAD_SIZES[raw_[0]] + CRC ||
                read_le(raw_.data() + size - CRC, CRC) != crc16(raw_.data(), size - CRC))
                return invalid;
            frame = {raw_[0], read_le(raw_.data() + 1, 8), uint32_t(read_le(raw_.data() + 9, 4))};
            for (size_t i = 0; i < PAYLOAD_SIZES[frame.kind]; ++i) frame.payload[i] = raw_[HEADER + i];
            return complete;
        }
        int nibble = -1;
        if (byte >= '0' && byte <= '9') nibble = byte - '0';
        if (byte >= 'a' && byte <= 'f') nibble = byte - 'a' + 10;
        if (nibble < 0 || digits_ == 2 * MAX_RAW) {
            active_ = false;
            return invalid;
        }
        if (digits_ % 2) raw_[digits_ / 2] |= uint8_t(nibble);
        else raw_[digits_ / 2] = uint8_t(nibble << 4);
        ++digits_;
        return incomplete;
    }

    bool expire(uint32_t now) {
        if (!active_ || now - received < MAX_MAIL_AGE_MS) return false;
        active_ = false;
        return true;
    }

    uint32_t received = 0;

private:
    std::array<uint8_t, MAX_RAW> raw_{};
    size_t digits_ = 0;
    bool active_ = false;
};
} // namespace car::usb
