// FlatIdMap unit tests — PRD §6.1 / §11.1 R2.
//
// We test the structure in isolation: round-trip insert/find/erase, collision
// chains, backshift correctness on deletion (the algorithm that keeps probe
// chains tight without tombstones), capacity exhaustion, and that the
// power-of-2 rounding rule is honored.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <new>
#include <unordered_set>
#include <vector>

#include "internal/flat_id_map.hpp"
#include "orderbook/types.hpp"

namespace {

using orderbook::OrderId;
using orderbook::internal::FlatIdMap;

// ----- Basics ---------------------------------------------------------------

TEST(FlatIdMap, EmptyMapIsEmpty) {
    FlatIdMap<int> m(8);
    EXPECT_EQ(m.size(), 0u);
    EXPECT_FALSE(m.contains(42));
    EXPECT_EQ(m.find(42), nullptr);
}

TEST(FlatIdMap, CapacityRoundedToPowerOfTwo) {
    FlatIdMap<int> a(1);   // ceil(1 * 2) = 2
    FlatIdMap<int> b(5);   // ceil(5 * 2) = 16
    FlatIdMap<int> c(64);  // ceil(64 * 2) = 128
    EXPECT_EQ(a.capacity(), 2u);
    EXPECT_EQ(b.capacity(), 16u);
    EXPECT_EQ(c.capacity(), 128u);
}

TEST(FlatIdMap, InsertFindRoundTrip) {
    FlatIdMap<int> m(8);
    m.insert(1,  10);
    m.insert(2,  20);
    m.insert(99, 990);
    EXPECT_EQ(m.size(), 3u);

    auto* p = m.find(2);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(*p, 20);

    EXPECT_NE(m.find(1),  nullptr);
    EXPECT_NE(m.find(99), nullptr);
    EXPECT_EQ(m.find(7),  nullptr);
}

TEST(FlatIdMap, EraseRemovesAndAllowsReinsert) {
    FlatIdMap<int> m(8);
    m.insert(1, 10);
    EXPECT_TRUE(m.erase(1));
    EXPECT_EQ(m.size(), 0u);
    EXPECT_EQ(m.find(1), nullptr);
    EXPECT_FALSE(m.erase(1));  // second erase is a no-op
    // Reinsertion should work.
    m.insert(1, 99);
    auto* p = m.find(1);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(*p, 99);
}

TEST(FlatIdMap, InsertPastCapacityThrows) {
    FlatIdMap<int> m(1);  // capacity rounds to 2
    m.insert(1, 1);
    m.insert(2, 2);
    EXPECT_THROW(m.insert(3, 3), std::bad_alloc);
}

// ----- Collisions + backshift correctness ----------------------------------

// We can't easily force collisions without knowing the exact mixer output,
// so this test exercises collisions probabilistically: insert many ids,
// erase them in different orders, ensure all remaining ids stay findable.

TEST(FlatIdMap, ManyInsertsAndPartialErasesStayConsistent) {
    constexpr std::size_t N = 1024;
    FlatIdMap<int> m(N);

    std::unordered_set<OrderId> live;
    for (OrderId id = 1; id <= N; ++id) {
        m.insert(id, static_cast<int>(id));
        live.insert(id);
    }
    EXPECT_EQ(m.size(), N);

    // Erase every third id, then verify the rest are still reachable.
    for (OrderId id = 1; id <= N; id += 3) {
        m.erase(id);
        live.erase(id);
    }
    EXPECT_EQ(m.size(), live.size());

    for (OrderId id = 1; id <= N; ++id) {
        if (live.contains(id)) {
            auto* p = m.find(id);
            ASSERT_NE(p, nullptr) << "missing id=" << id;
            EXPECT_EQ(*p, static_cast<int>(id));
        } else {
            EXPECT_EQ(m.find(id), nullptr) << "ghost id=" << id;
        }
    }
}

TEST(FlatIdMap, ChurnUnderLoad) {
    // Cycle N inserts and erases through a small map without exhausting it.
    // After backshift deletion, the steady-state size stays bounded and
    // every entry remains findable.
    constexpr std::size_t cap = 128;
    constexpr std::size_t reps = 100'000;
    FlatIdMap<OrderId> m(cap / 2);

    OrderId head = 1;
    OrderId tail = 1;
    for (std::size_t i = 0; i < reps; ++i) {
        m.insert(head, head);
        ++head;
        if (head - tail > cap / 4) {
            m.erase(tail);
            ++tail;
        }
    }

    EXPECT_EQ(m.size(), head - tail);
    for (OrderId id = tail; id < head; ++id) {
        EXPECT_NE(m.find(id), nullptr) << "lost id=" << id;
    }
    for (OrderId id = 1; id < tail; ++id) {
        EXPECT_EQ(m.find(id), nullptr) << "ghost id=" << id;
    }
}

// ----- find returns mutable view -------------------------------------------

TEST(FlatIdMap, FindReturnsMutableReference) {
    FlatIdMap<int> m(8);
    m.insert(7, 70);
    int* p = m.find(7);
    ASSERT_NE(p, nullptr);
    *p = 700;
    EXPECT_EQ(*m.find(7), 700);
}

}  // namespace
