#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <variant>

// Minimal Nasdaq ITCH 5.0 parser — PRD M5 / §11.1 R3.
//
// We only decode the message types the orderbook engine cares about:
//
//   S — System Event
//   A — Add Order (no MPID)
//   F — Add Order with MPID Attribution
//   D — Order Delete
//   X — Order Cancel (partial)
//   U — Order Replace
//
// Everything else (R, E, C, P, Q, etc.) is skipped by the converter that
// uses this parser. ITCH is big-endian on the wire; the decoders here
// byte-swap into native types.
//
// This is intentionally a one-off "good enough to stress the engine"
// converter, not a faithful re-execution of Nasdaq's matching engine.
// Order Executed (E) and Order Executed With Price (C) are dropped; the
// resulting input stream will produce trades against OUR matching, not
// Nasdaq's, and the book state will drift from theirs. That's expected.

namespace orderbook::internal::itch {

// ----- Big-endian decoders -------------------------------------------------

[[nodiscard]] inline std::uint16_t be_u16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(p[0]) << 8) |
         static_cast<std::uint16_t>(p[1]));
}

[[nodiscard]] inline std::uint32_t be_u32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) <<  8) |
            static_cast<std::uint32_t>(p[3]);
}

[[nodiscard]] inline std::uint64_t be_u48(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(p[0]) << 40) |
           (static_cast<std::uint64_t>(p[1]) << 32) |
           (static_cast<std::uint64_t>(p[2]) << 24) |
           (static_cast<std::uint64_t>(p[3]) << 16) |
           (static_cast<std::uint64_t>(p[4]) <<  8) |
            static_cast<std::uint64_t>(p[5]);
}

[[nodiscard]] inline std::uint64_t be_u64(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(be_u32(p)) << 32) |
            static_cast<std::uint64_t>(be_u32(p + 4));
}

// ----- Decoded message types ------------------------------------------------

struct SystemEvent {
    std::uint16_t stock_locate;
    std::uint64_t timestamp_ns;
    char          event_code;
};

struct AddOrder {
    std::uint16_t stock_locate;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
    char          side;        // 'B' or 'S'
    std::uint32_t shares;
    char          stock[8];    // space-padded
    std::uint32_t price;       // fixed-point, 4 decimal places
};

struct OrderDelete {
    std::uint16_t stock_locate;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
};

struct OrderCancel {
    std::uint16_t stock_locate;
    std::uint64_t timestamp_ns;
    std::uint64_t order_ref;
    std::uint32_t cancelled_shares;
};

struct OrderReplace {
    std::uint16_t stock_locate;
    std::uint64_t timestamp_ns;
    std::uint64_t original_order_ref;
    std::uint64_t new_order_ref;
    std::uint32_t shares;
    std::uint32_t price;
};

// Anything else — caller can choose to skip or count.
struct Skipped {
    char          tag;
    std::uint32_t length;
};

using Message = std::variant<SystemEvent, AddOrder, OrderDelete,
                              OrderCancel, OrderReplace, Skipped>;

// ----- Sizes (1-byte tag + payload) ----------------------------------------

inline constexpr std::uint32_t kSizeSystemEvent  = 12;
inline constexpr std::uint32_t kSizeAddOrder     = 36;
inline constexpr std::uint32_t kSizeAddOrderMpid = 40;
inline constexpr std::uint32_t kSizeOrderDelete  = 19;
inline constexpr std::uint32_t kSizeOrderCancel  = 23;
inline constexpr std::uint32_t kSizeOrderReplace = 35;

// ----- Per-message decoders -------------------------------------------------
//
// Each `decode_*` takes the raw payload starting with the tag byte. They
// trust the caller to have framed the message at the right length; the
// converter does that with a 2-byte length prefix (BinaryFile framing).

[[nodiscard]] inline SystemEvent decode_system(const std::uint8_t* p) noexcept {
    SystemEvent m;
    m.stock_locate = be_u16(p + 1);
    m.timestamp_ns = be_u48(p + 5);
    m.event_code   = static_cast<char>(p[11]);
    return m;
}

[[nodiscard]] inline AddOrder decode_add(const std::uint8_t* p) noexcept {
    AddOrder m;
    m.stock_locate = be_u16(p + 1);
    m.timestamp_ns = be_u48(p + 5);
    m.order_ref    = be_u64(p + 11);
    m.side         = static_cast<char>(p[19]);
    m.shares       = be_u32(p + 20);
    std::memcpy(m.stock, p + 24, 8);
    m.price        = be_u32(p + 32);
    return m;
}

[[nodiscard]] inline OrderDelete decode_delete(const std::uint8_t* p) noexcept {
    OrderDelete m;
    m.stock_locate = be_u16(p + 1);
    m.timestamp_ns = be_u48(p + 5);
    m.order_ref    = be_u64(p + 11);
    return m;
}

[[nodiscard]] inline OrderCancel decode_cancel(const std::uint8_t* p) noexcept {
    OrderCancel m;
    m.stock_locate     = be_u16(p + 1);
    m.timestamp_ns     = be_u48(p + 5);
    m.order_ref        = be_u64(p + 11);
    m.cancelled_shares = be_u32(p + 19);
    return m;
}

[[nodiscard]] inline OrderReplace decode_replace(const std::uint8_t* p) noexcept {
    OrderReplace m;
    m.stock_locate        = be_u16(p + 1);
    m.timestamp_ns        = be_u48(p + 5);
    m.original_order_ref  = be_u64(p + 11);
    m.new_order_ref       = be_u64(p + 19);
    m.shares              = be_u32(p + 27);
    m.price               = be_u32(p + 31);
    return m;
}

// Dispatch on the tag byte. Returns Skipped (with the tag) for message types
// the engine doesn't translate; the caller may want to count them. Returns
// std::nullopt if the payload is too short to contain even the tag.
[[nodiscard]] inline std::optional<Message>
decode(std::span<const std::uint8_t> payload) noexcept {
    if (payload.empty()) return std::nullopt;
    const auto tag = static_cast<char>(payload[0]);
    switch (tag) {
        case 'S':
            if (payload.size() < kSizeSystemEvent) return std::nullopt;
            return Message{decode_system(payload.data())};
        case 'A':
            if (payload.size() < kSizeAddOrder) return std::nullopt;
            return Message{decode_add(payload.data())};
        case 'F':
            // Same layout as 'A' for the first 36 bytes; we ignore the MPID.
            if (payload.size() < kSizeAddOrderMpid) return std::nullopt;
            return Message{decode_add(payload.data())};
        case 'D':
            if (payload.size() < kSizeOrderDelete) return std::nullopt;
            return Message{decode_delete(payload.data())};
        case 'X':
            if (payload.size() < kSizeOrderCancel) return std::nullopt;
            return Message{decode_cancel(payload.data())};
        case 'U':
            if (payload.size() < kSizeOrderReplace) return std::nullopt;
            return Message{decode_replace(payload.data())};
        default:
            return Message{Skipped{.tag = tag,
                                    .length = static_cast<std::uint32_t>(payload.size())}};
    }
}

}  // namespace orderbook::internal::itch
