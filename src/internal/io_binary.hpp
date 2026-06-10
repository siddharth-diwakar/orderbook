#pragma once

#include <cstdint>

#include "orderbook/types.hpp"

namespace orderbook::internal::io {

// Binary wire format (PRD §9.1).
//
// All multi-byte fields are little-endian. We assert at compile time that
// we're on a little-endian host — both PRD targets (x86_64 + arm64) are LE,
// so this is a sanity check, not a real constraint.
//
// Structure of a file:
//
//     [BinaryHeader] [Record_0] [Record_1] ... [Record_N-1]
//
// The header carries a magic tag (different for input messages vs. output
// events so the two streams can't be silently swapped) and a 32-bit format
// version. Records are fixed-size so seek/index operations are O(1).

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "orderbook binary I/O assumes a little-endian host (PRD §9.1)."
#endif

// "ORDB" little-endian — i.e. bytes O,R,D,B in file order.
inline constexpr std::uint32_t kMagicMessages = 0x42'44'52'4F;
// "ORDE" — events stream.
inline constexpr std::uint32_t kMagicEvents   = 0x45'44'52'4F;

inline constexpr std::uint32_t kFormatVersion = 1;

struct BinaryHeader {
    std::uint32_t magic;
    std::uint32_t version;
};
static_assert(sizeof(BinaryHeader) == 8);

// Input messages. The op/type discriminators select which fields of NewOrder /
// CancelRequest / ModifyRequest are populated. Unused fields are zero.
//
//   op = 0  NEW           — type + side + price + limit_price + qty + order_id
//   op = 1  CANCEL        — order_id only
//   op = 2  MODIFY        — price + qty + order_id
//
// `type` mirrors orderbook::OrderType (0=Limit ... 5=StopLimit). For
// CANCEL/MODIFY it is 0 and ignored.

enum : std::uint8_t {
    kOpNew    = 0,
    kOpCancel = 1,
    kOpModify = 2,
};

struct BinaryMessage {
    std::int64_t  ts;          // ns since epoch; ignored for ordering
    std::uint64_t order_id;
    std::int64_t  price;
    std::int64_t  limit_price;
    std::uint64_t qty;
    std::uint8_t  op;          // kOpNew | kOpCancel | kOpModify
    std::uint8_t  side;        // orderbook::Side (0=Buy, 1=Sell); "-" => 0
    std::uint8_t  type;        // orderbook::OrderType for NEW; 0 otherwise
    std::uint8_t  reserved[5];
};
static_assert(sizeof(BinaryMessage) == 48);
static_assert(alignof(BinaryMessage) == 8);

// Output events. `kind` selects which fields are populated:
//
//   kind = 0  ACK         — order_id
//   kind = 1  REJECT      — order_id + reason
//   kind = 2  TRADE       — order_id (taker) + maker_order_id + price + qty + side (aggressor)
//   kind = 3  BOOK_DELTA  — price + qty (= aggregate_qty) + side
//   kind = 4  CANCEL_ACK  — order_id

enum : std::uint8_t {
    kKindAck       = 0,
    kKindReject    = 1,
    kKindTrade     = 2,
    kKindBookDelta = 3,
    kKindCancelAck = 4,
};

struct BinaryEventRecord {
    std::uint64_t seq;
    std::int64_t  ts;
    std::uint64_t order_id;
    std::uint64_t maker_order_id;
    std::int64_t  price;
    std::uint64_t qty;
    std::uint8_t  kind;
    std::uint8_t  side;
    std::uint8_t  reason;
    std::uint8_t  reserved[5];
};
static_assert(sizeof(BinaryEventRecord) == 56);
static_assert(alignof(BinaryEventRecord) == 8);

}  // namespace orderbook::internal::io
