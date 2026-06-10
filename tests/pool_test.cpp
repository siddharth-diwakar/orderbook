// Slab pool unit tests — PRD §5.2 / §6.1.
//
// We test the storage substrate in isolation: lifecycle, LIFO reuse,
// exhaustion behavior, in_use/peak tracking, and ownership checks.
// Integration with the engine is covered in pool_integration_test.cpp.

#include <gtest/gtest.h>

#include <cstdint>
#include <new>
#include <set>
#include <vector>

#include "internal/pool.hpp"

namespace {

using orderbook::internal::Pool;

// A trivially-destructible payload large enough to satisfy Pool's
// size_t-fits-in-slot requirement.
struct Widget {
    std::uint64_t id{0};
    std::uint64_t data{0};
};

TEST(Pool, AcquireRespectsCapacity) {
    Pool<Widget> p(4);
    EXPECT_EQ(p.capacity(), 4u);
    EXPECT_EQ(p.in_use(),   0u);

    std::vector<Widget*> live;
    for (int i = 0; i < 4; ++i) live.push_back(p.acquire());
    EXPECT_EQ(p.in_use(), 4u);
    EXPECT_THROW((void)p.acquire(), std::bad_alloc);

    for (auto* w : live) p.release(w);
    EXPECT_EQ(p.in_use(), 0u);
}

TEST(Pool, ReuseIsLifo) {
    // The most-recently-released slot should be the next one returned —
    // keeps the hot cache line warm.
    Pool<Widget> p(8);
    auto* a = p.acquire();
    auto* b = p.acquire();
    auto* c = p.acquire();
    p.release(b);
    auto* d = p.acquire();
    EXPECT_EQ(b, d);  // LIFO reuse
    p.release(a);
    p.release(c);
    p.release(d);
    EXPECT_EQ(p.in_use(), 0u);
}

TEST(Pool, PeakTracksHighWaterMark) {
    Pool<Widget> p(16);
    std::vector<Widget*> live;
    for (int i = 0; i < 10; ++i) live.push_back(p.acquire());
    EXPECT_EQ(p.peak_in_use(), 10u);
    for (auto* w : live) p.release(w);
    EXPECT_EQ(p.peak_in_use(), 10u);  // peak does not decrease
    auto* x = p.acquire();
    EXPECT_EQ(p.peak_in_use(), 10u);  // still 10 — current is just 1
    p.release(x);
}

TEST(Pool, AcquireReturnsUniqueAddressesWhileLive) {
    Pool<Widget> p(64);
    std::set<Widget*> seen;
    for (int i = 0; i < 64; ++i) {
        Widget* w = p.acquire();
        EXPECT_TRUE(seen.insert(w).second);
    }
}

TEST(Pool, OwnsRecognizesPoolPointers) {
    Pool<Widget> p(8);
    auto* w = p.acquire();
    EXPECT_TRUE(p.owns(w));
    Widget stack_widget{};
    EXPECT_FALSE(p.owns(&stack_widget));
    EXPECT_FALSE(p.owns(nullptr));
}

TEST(Pool, AcquireInitializesViaValueConstruction) {
    Pool<Widget> p(2);
    auto* w = p.acquire();
    // Widget has default member initializers → value-init → zeros.
    EXPECT_EQ(w->id,   0u);
    EXPECT_EQ(w->data, 0u);
    w->id = 42;
    p.release(w);

    // After release+acquire we get the same slot but it must be re-initialized.
    auto* w2 = p.acquire();
    EXPECT_EQ(w2, w);
    EXPECT_EQ(w2->id,   0u);  // construct_at zeroed it again
    EXPECT_EQ(w2->data, 0u);
}

TEST(Pool, ZeroCapacityAcquireThrows) {
    Pool<Widget> p(0);
    EXPECT_EQ(p.capacity(), 0u);
    EXPECT_THROW((void)p.acquire(), std::bad_alloc);
}

// Cache-line alignment knob: Order uses Pool<Order, 64>. Verify the slot
// type honors that.
TEST(Pool, AlignmentTemplateParamIsHonored) {
    Pool<Widget, 64> p(4);
    auto* a = p.acquire();
    auto* b = p.acquire();
    // Both pointers fall on 64-byte boundaries.
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(a) & 0x3F, 0u);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(b) & 0x3F, 0u);
    p.release(a);
    p.release(b);
}

}  // namespace
