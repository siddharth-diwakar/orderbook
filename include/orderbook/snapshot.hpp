#pragma once

#include <cstdint>
#include <optional>

#include "orderbook/types.hpp"

namespace orderbook {

// One row of an L2 depth snapshot. The snapshot is returned best-first:
// for bids that means highest price first, for asks lowest price first
// (PRD §4.5 — top-of-book / L2 depth queries).
struct LevelView {
    Price    price;
    Quantity aggregate_qty;
};

// Per-symbol running statistics (PRD §4.5).
//
// `last_trade_price` and `vwap` are std::optional because they're undefined
// until the first trade. `vwap` is computed on demand from the running
// notional / volume so it stays internally consistent; callers should treat
// it as exact-to-1ULP for typical day-long workloads (the engine accumulates
// notional in 128-bit precision; see engine.cpp).
struct Stats {
    Quantity              total_volume{0};
    std::uint64_t         total_trade_count{0};
    std::optional<Price>  last_trade_price;
    std::optional<double> vwap;
};

}  // namespace orderbook
