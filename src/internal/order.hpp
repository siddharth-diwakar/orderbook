#pragma once

#include <cstdint>

#include "orderbook/types.hpp"

namespace orderbook::internal {

struct PriceLevel;  // defined in Chunk 4

// An order resting on the book (or in flight through the matching path).
// Hot fields only — cold metadata (e.g., client-supplied tags) is the
// caller's concern, not the engine's.
//
// Layout target (PRD §5.2): fits in one 64-byte cache line.
// Intrusive doubly-linked list: each PriceLevel owns a list of Orders
// in FIFO order; prev/next thread that list. The 'level' back-pointer
// lets cancel-by-id reach the containing level in O(1) once the hash
// map gives us the Order*.
struct Order {
    OrderId      id;             // 8
    Sequence     seq;            // 8 — priority within its price level
    Price        price;          // 8
    Quantity     qty_remaining;  // 8 — mutated by partial fills
    Order*       prev;           // 8
    Order*       next;           // 8
    PriceLevel*  level;          // 8 — owning level; null if not resting
    Side         side;           // 1
    OrderType    type;           // 1
    std::uint8_t flags;          // 1 — reserved (STP / per-order hooks)
    // 5 bytes implicit padding → struct ends on 8-byte boundary
};

static_assert(sizeof(Order) == 64, "Order must fit one cache line (PRD §5.2)");
static_assert(alignof(Order) == 8, "Order should align naturally on 8 bytes");

}  // namespace orderbook::internal
