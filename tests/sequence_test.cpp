#include <gtest/gtest.h>

#include "internal/sequence.hpp"

namespace {

using orderbook::internal::SequenceGenerator;

TEST(SequenceGenerator, StartsAtZeroAndFirstNextIsOne) {
    SequenceGenerator g;
    EXPECT_EQ(g.peek(), 0u);
    EXPECT_EQ(g.next(), 1u);
    EXPECT_EQ(g.peek(), 1u);
}

TEST(SequenceGenerator, MonotonicAcrossManyCalls) {
    SequenceGenerator g;
    constexpr int kN = 100'000;
    auto prev = g.next();
    for (int i = 1; i < kN; ++i) {
        auto cur = g.next();
        ASSERT_EQ(cur, prev + 1) << "non-contiguous sequence at iteration " << i;
        prev = cur;
    }
    EXPECT_EQ(g.peek(), static_cast<orderbook::Sequence>(kN));
}

TEST(SequenceGenerator, PeekDoesNotAdvance) {
    SequenceGenerator g;
    (void)g.next();
    (void)g.next();
    auto p1 = g.peek();
    auto p2 = g.peek();
    auto p3 = g.peek();
    EXPECT_EQ(p1, 2u);
    EXPECT_EQ(p2, 2u);
    EXPECT_EQ(p3, 2u);
}

}  // namespace
