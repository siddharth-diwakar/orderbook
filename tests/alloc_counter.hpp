#pragma once

#include <cstddef>

// Heap-allocation accounting harness for tests (PRD §5.2 / §7).
//
// The corresponding .cpp file overrides the global operator new/delete forms
// for the entire test binary. Allocations are only counted while
// counting is enabled, so test setup, gtest internals, and teardown don't
// pollute the measurement.
//
// Usage:
//
//     reset_alloc_counter();
//     enable_alloc_counter();
//     // ...hot path under test...
//     disable_alloc_counter();
//     EXPECT_LE(alloc_count(), budget);
//
// The counter is process-global, not thread-local — the engine and our
// tests are single-threaded today.

namespace orderbook::testing {

void enable_alloc_counter() noexcept;
void disable_alloc_counter() noexcept;
void reset_alloc_counter() noexcept;
[[nodiscard]] std::size_t alloc_count() noexcept;

}  // namespace orderbook::testing
