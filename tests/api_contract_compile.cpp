// This file is checked with -fsyntax-only. It is NOT a runtime unit test.
// It locks public API types to prevent drift while M1 functions are implemented.
#include "vctl/protocol.hpp"
#include "vctl/frame_parser.hpp"
#include "vctl/transport.hpp"

#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

using namespace vctl;

static_assert(protocol::WIRE_VERSION == 3);
static_assert(protocol::HEADER_SIZE == 8);
static_assert(protocol::MAX_PAYLOAD_SIZE == 256);
static_assert(protocol::MAX_FRAME_SIZE == 264);
static_assert(std::variant_size_v<protocol::Message> == 12);
static_assert(static_cast<int>(protocol::MessageType::Stop) == 0x07);
static_assert(static_cast<int>(protocol::MessageType::Unstop) == 0x0B);
static_assert(static_cast<int>(protocol::MessageType::UnstopResult) == 0x0C);

static_assert(!std::is_copy_constructible_v<net::UniqueFd>);
static_assert(std::is_move_constructible_v<net::UniqueFd>);
static_assert(std::is_same_v<decltype(protocol::encode_frame(
    std::declval<const protocol::Message&>())), protocol::EncodeResult>);
static_assert(std::is_same_v<decltype(protocol::decode_payload(
    std::declval<std::uint8_t>(),
    std::declval<const std::vector<std::uint8_t>&>())), protocol::DecodeResult>);
static_assert(std::is_same_v<decltype(std::declval<protocol::FrameParser&>().feed(
    std::declval<const std::uint8_t*>(),
    std::declval<std::size_t>(),
    std::declval<const protocol::FrameHandler&>())), protocol::ParseResult>);

// Compile-only sample of message DTO use; no socket/codecs are linked.
void usage_example() {
    protocol::Message message = protocol::Stop{101U, 3U};
    message = protocol::Unstop{102U};
    message = protocol::UnstopResult{102U, 0U};
    message = protocol::ControlState{103U, 40, 0};
    (void) message;
}
