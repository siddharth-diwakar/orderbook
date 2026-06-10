#include <gtest/gtest.h>

#include <cstddef>

#include "internal/order.hpp"

namespace {

using orderbook::internal::Order;

TEST(Order, FitsInOneCacheLine) {
    EXPECT_EQ(sizeof(Order), 64u);
    EXPECT_EQ(alignof(Order), 8u);
}

TEST(Order, HotFieldsHaveExpectedOffsets) {
    // Locking the layout in the test makes any accidental reorder loud.
    EXPECT_EQ(offsetof(Order, id),            0u);
    EXPECT_EQ(offsetof(Order, seq),           8u);
    EXPECT_EQ(offsetof(Order, price),        16u);
    EXPECT_EQ(offsetof(Order, qty_remaining), 24u);
    EXPECT_EQ(offsetof(Order, prev),         32u);
    EXPECT_EQ(offsetof(Order, next),         40u);
    EXPECT_EQ(offsetof(Order, level),        48u);
    EXPECT_EQ(offsetof(Order, side),         56u);
    EXPECT_EQ(offsetof(Order, type),         57u);
    EXPECT_EQ(offsetof(Order, flags),        58u);
}

TEST(Order, IsTriviallyConstructibleAndCopyable) {
    // Important for slab allocation in Chunk 7: we want to memcpy and
    // skip per-element ctors.
    EXPECT_TRUE(std::is_trivially_copyable_v<Order>);
    EXPECT_TRUE(std::is_trivially_destructible_v<Order>);
}

}  // namespace
