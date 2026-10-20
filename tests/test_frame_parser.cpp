#include "vctl/frame_parser.hpp"
#include "vctl/protocol.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <variant>
#include <vector>

using namespace vctl::protocol;

std::vector<std::uint8_t> frame_for(const Message& msg) {
    return std::get<std::vector<std::uint8_t>>(encode_frame(msg));
}

int main() {
    const auto first = frame_for(ControlState{42, 20, -15});
    const auto second = frame_for(Unstop{103});

    // Thử TẤT CẢ vị trí cắt giữa hai lần feed() cho cùng frame.
    for (std::size_t cut = 0; cut <= first.size(); ++cut) {
        FrameParser parser;
        int callbacks = 0;
        const auto handler = [&](RawFrame&& raw) {
            assert(raw.message_type == 0x05 && raw.payload.size() == 8);
            ++callbacks;
        };
        const auto a = parser.feed(first.data(), cut, handler);
        const auto b = parser.feed(first.data() + cut, first.size() - cut, handler);
        assert(a.status == ParseStatus::Ok && a.bytes_consumed == cut);
        assert(b.status == ParseStatus::Ok && b.bytes_consumed == first.size() - cut);
        assert(callbacks == 1 && a.frames_emitted + b.frames_emitted == 1);
        assert(parser.buffered_bytes() == 0 && parser.finish_on_eof() == ParseStatus::Ok);
    }

    // Hai frame dính nhau và frame tiếp theo chỉ có header một phần.
    FrameParser parser;
    int callbacks = 0;
    const auto handler = [&](RawFrame&& raw) {
        ++callbacks;
        if (callbacks <= 2) assert(raw.message_type == 0x05 || raw.message_type == 0x0B);
    };
    std::vector<std::uint8_t> combo = first;
    combo.insert(combo.end(), second.begin(), second.end());
    combo.insert(combo.end(), first.begin(), first.begin() + 3);
    const auto batch = parser.feed(combo.data(), combo.size(), handler);
    assert(batch.status == ParseStatus::Ok && batch.frames_emitted == 2);
    assert(batch.bytes_consumed == combo.size());
    assert(callbacks == 2 && parser.buffered_bytes() == 3);
    assert(parser.finish_on_eof() == ParseStatus::TruncatedAtEof);
    parser.reset();
    assert(parser.buffered_bytes() == 0 && parser.finish_on_eof() == ParseStatus::Ok);

    // Bounded unknown type: parser chấp nhận framing, decoder mới từ chối.
    auto unknown = second;
    unknown[5] = 0xFE;
    int unknown_callbacks = 0;
    auto report_unknown = [&](RawFrame&& raw) {
        ++unknown_callbacks;
        assert(std::get<CodecError>(decode_payload(raw.message_type, raw.payload)) ==
               CodecError::UnknownMessageType);
    };
    assert(parser.feed(unknown.data(), unknown.size(), report_unknown).status == ParseStatus::Ok);
    assert(unknown_callbacks == 1);

    // Known type nhưng chiều dài payload không chính xác: vẫn là FRAME hợp lệ.
    std::vector<std::uint8_t> wrong_size{'V','C','T','L', 3, 5, 0, 1, 0x2A};
    auto report_wrong_size = [&](RawFrame&& raw) {
        assert(std::get<CodecError>(decode_payload(raw.message_type, raw.payload)) ==
               CodecError::WrongPayloadSize);
    };
    assert(parser.feed(wrong_size.data(), wrong_size.size(), report_wrong_size).frames_emitted == 1);

    // Fatal header chỉ đọc tới byte cuối header trong lần feed hiện tại.
    for (const auto problem : {ParseStatus::BadMagic, ParseStatus::UnsupportedVersion,
                               ParseStatus::OversizedPayload}) {
        FrameParser fresh;
        auto broken = first;
        if (problem == ParseStatus::BadMagic) broken[0] = 0x00;
        if (problem == ParseStatus::UnsupportedVersion) broken[4] = 2;
        if (problem == ParseStatus::OversizedPayload) {
            broken[6] = 0x01; broken[7] = 0x01; // 257 > 256
        }
        const auto result = fresh.feed(broken.data(), broken.size(), handler);
        assert(result.status == problem && result.bytes_consumed == HEADER_SIZE);
        assert(result.frames_emitted == 0 && fresh.buffered_bytes() <= MAX_FRAME_SIZE);
    }

    // Payload tối đa 256 bytes, được chia sau header: buffer không vượt 264 bytes.
    std::vector<std::uint8_t> maximum{'V', 'C', 'T', 'L', 3, 250, 1, 0};
    maximum.insert(maximum.end(), MAX_PAYLOAD_SIZE, 0xCC);
    FrameParser max_parser;
    assert(max_parser.feed(maximum.data(), 10, handler).status == ParseStatus::Ok);
    assert(max_parser.buffered_bytes() == 10);
    int maximum_seen = 0;
    const auto max_result = max_parser.feed(maximum.data() + 10, maximum.size() - 10,
        [&](RawFrame&& raw) {
            assert(raw.message_type == 250 && raw.payload.size() == MAX_PAYLOAD_SIZE);
            ++maximum_seen;
        });
    assert(max_result.frames_emitted == 1 && maximum_seen == 1);
    assert(max_parser.buffered_bytes() == 0);

    // Frame 0 payload hợp lệ ở lớp framing dù known-type decoding sẽ từ chối length.
    const std::vector<std::uint8_t> zero_payload{'V', 'C', 'T', 'L', 3, 3, 0, 0};
    FrameParser zero_parser;
    const auto zero_result = zero_parser.feed(zero_payload.data(), zero_payload.size(),
        [&](RawFrame&& raw) {
            assert(raw.payload.empty());
            assert(std::get<CodecError>(decode_payload(raw.message_type, raw.payload)) ==
                   CodecError::WrongPayloadSize);
        });
    assert(zero_result.frames_emitted == 1 && zero_parser.buffered_bytes() == 0);

    // EOF với payload chưa đủ là fatal; buffer không vượt giới hạn.
    FrameParser incomplete;
    assert(incomplete.feed(first.data(), first.size() - 1, handler).status == ParseStatus::Ok);
    assert(incomplete.finish_on_eof() == ParseStatus::TruncatedAtEof);
    assert(incomplete.buffered_bytes() == first.size() - 1);
    std::cout << "PASS M1 parser: all split offsets, coalesced, partial, EOF, fatal headers, app errors\n";
}
