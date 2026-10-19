#include "vctl/frame_parser.hpp"

#include <algorithm>

namespace vctl::protocol {

ParseResult FrameParser::feed(const std::uint8_t* data, std::size_t length,
                              const FrameHandler& on_frame) {
    ParseResult result;

    // Caller giữ input và callback hợp lệ. Mỗi lần chỉ buffer tối đa một frame.
    while (result.bytes_consumed < length) {
        const std::size_t target = (buffered_ < HEADER_SIZE)
            ? HEADER_SIZE
            : HEADER_SIZE +
                ((static_cast<std::size_t>(buffer_[6]) << 8) | buffer_[7]);
        const std::size_t take = std::min(target - buffered_,
                                           length - result.bytes_consumed);
        std::copy_n(data + result.bytes_consumed, take,
                    buffer_.begin() + buffered_);
        buffered_ += take;
        result.bytes_consumed += take;

        if (buffered_ < HEADER_SIZE) continue;

        // Chỉ tin length sau khi header đủ 8 byte và hợp lệ.
        if (!std::equal(MAGIC_BYTES.begin(), MAGIC_BYTES.end(), buffer_.begin())) {
            result.status = ParseStatus::BadMagic;
            return result;
        }
        if (buffer_[4] != WIRE_VERSION) {
            result.status = ParseStatus::UnsupportedVersion;
            return result;
        }
        const std::size_t payload_size =
            (static_cast<std::size_t>(buffer_[6]) << 8) | buffer_[7];
        if (payload_size > MAX_PAYLOAD_SIZE) {
            result.status = ParseStatus::OversizedPayload;
            return result;
        }
        if (buffered_ < HEADER_SIZE + payload_size) continue;

        // Hoàn tất một frame, phát ngay callback; không giữ FIFO frame đã decode.
        RawFrame frame;
        frame.message_type = buffer_[5];
        frame.payload.assign(buffer_.begin() + HEADER_SIZE,
                             buffer_.begin() + buffered_);
        buffered_ = 0;
        on_frame(std::move(frame));
        ++result.frames_emitted;
    }
    return result;
}

ParseStatus FrameParser::finish_on_eof() const noexcept {
    return buffered_ == 0 ? ParseStatus::Ok : ParseStatus::TruncatedAtEof;
}

void FrameParser::reset() noexcept { buffered_ = 0; }

std::size_t FrameParser::buffered_bytes() const noexcept { return buffered_; }

} // namespace vctl::protocol
