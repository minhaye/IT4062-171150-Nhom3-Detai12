#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "vctl/protocol.hpp"

// This module only handles frame boundaries and fatal framing errors.
// It does not decode application messages or own a message/event queue.
namespace vctl::protocol {

struct RawFrame {
    std::uint8_t message_type = 0;
    std::vector<std::uint8_t> payload;
};

enum class ParseStatus {
    Ok,
    BadMagic,
    UnsupportedVersion,
    OversizedPayload,
    TruncatedAtEof
};

struct ParseResult {
    ParseStatus status = ParseStatus::Ok;
    std::size_t bytes_consumed = 0;  // bytes read from THIS feed() input
    std::size_t frames_emitted = 0;  // callbacks invoked during THIS feed()
};

using FrameHandler = std::function<void(RawFrame&&)>;

class FrameParser {
public:
    // Single connection, single-thread ownership. On a fatal framing error,
    // the caller closes that connection; do not scan for another magic marker.
    // The callback runs synchronously and must not throw. Caller bounds input
    // size/time per poll() iteration; parser never queues completed frames.
    ParseResult feed(const std::uint8_t* data, std::size_t length,
                     const FrameHandler& on_frame);

    // After recv()==0, detects whether the stream ended mid-frame.
    ParseStatus finish_on_eof() const noexcept;
    void reset() noexcept;
    std::size_t buffered_bytes() const noexcept;

private:
    std::array<std::uint8_t, MAX_FRAME_SIZE> buffer_{};
    std::size_t buffered_ = 0;
};

} // namespace vctl::protocol
