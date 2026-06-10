#pragma once

#include <cstdint>

#include "orderbook/types.hpp"

namespace orderbook::internal {

// Running notional (Σ price * qty) for VWAP, in 128-bit precision so we don't
// have to reason about overflow for a day-long run. Validation guarantees
// price > 0 and qty > 0 at the boundary, so unsigned suffices.
using Notional = unsigned __int128;

inline Notional notional_of(Price price, Quantity qty) noexcept {
    // price is validated > 0 before reaching this point; cast to unsigned to
    // multiply in u128 without surprise sign-extension.
    return static_cast<Notional>(static_cast<std::uint64_t>(price))
         * static_cast<Notional>(qty);
}

// Convert a u128 notional to double without going through __int128->double
// directly (not portable across the toolchains we support).
inline double to_double(Notional x) noexcept {
    constexpr double k2_64 = 18446744073709551616.0;  // 2^64
    const auto hi = static_cast<std::uint64_t>(x >> 64);
    const auto lo = static_cast<std::uint64_t>(x);
    return static_cast<double>(hi) * k2_64 + static_cast<double>(lo);
}

}  // namespace orderbook::internal
