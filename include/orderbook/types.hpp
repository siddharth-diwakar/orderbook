#pragma once

#include <cstdint>

namespace orderbook {

// Price expressed in integer ticks. Floating point is forbidden on the
// matching path; the tick-to-decimal conversion is a presentation concern.
// PRD §11.2 Q1 — decision: int64_t ticks.
using Price = std::int64_t;

// Order quantity in instrument-defined units (shares, contracts, lots).
using Quantity = std::uint64_t;

// Client- or engine-assigned identifier. Uniqueness scope: per symbol.
using OrderId = std::uint64_t;

// Monotonically increasing engine sequence number — the *sole* source
// of "time" for priority decisions (PRD §6.3).
using Sequence = std::uint64_t;

// Wall-clock timestamp in nanoseconds since the Unix epoch. Recorded on
// events for observability but NEVER used for ordering decisions.
using Timestamp = std::int64_t;

enum class Side : std::uint8_t {
    Buy  = 0,
    Sell = 1,
};

enum class OrderType : std::uint8_t {
    Limit     = 0,
    Market    = 1,
    Ioc       = 2,
    Fok       = 3,
    Stop      = 4,
    StopLimit = 5,
};

constexpr Side opposite(Side s) noexcept {
    return s == Side::Buy ? Side::Sell : Side::Buy;
}

}  // namespace orderbook
