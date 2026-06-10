// Engine ⇄ slab-pool integration tests — PRD §5.2 / §6.1.
//
// Goals:
//   * Verify the engine routes Order/PriceLevel through the pools and that
//     pool peak occupancy plateaus under steady-state cycling (i.e. the
//     pool actually reuses slots rather than growing without bound).
//   * Demonstrate the chunk-10 reduction in hot-path heap allocations.
//     Pool acquire/release do not call malloc, so the remaining hot-path
//     allocations come from std::unordered_map node inserts (id_map_).
//     These will be eliminated in chunk 11 when we swap to a flat hash map.
//
// We don't yet assert "zero heap allocations on the hot path" — that goal
// is chunk 11's responsibility. What we DO assert is the right scaling: the
// allocation count per hot-path message is bounded by a small constant and
// does not grow as we cycle more orders through the same pool.

#include <gtest/gtest.h>

#include <cstddef>

#include "alloc_counter.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/types.hpp"
#include "orderbook/workload.hpp"

namespace {

using namespace orderbook;
using orderbook::testing::alloc_count;
using orderbook::testing::disable_alloc_counter;
using orderbook::testing::enable_alloc_counter;
using orderbook::testing::reset_alloc_counter;

// ----- Pool peak / reuse ----------------------------------------------------

TEST(PoolIntegration, OrderPoolReusesSlotsUnderSteadyState) {
    MatchingEngine engine;
    engine.set_event_sink([](const Event&) {});

    // Open with a persistent resting bid so subsequent NEWs add to the
    // existing level instead of creating and destroying a PriceLevel
    // every iteration.
    engine.submit(NewOrder{
        .order_id = 1, .side = Side::Buy, .type = OrderType::Limit,
        .price = 99, .limit_price = 0, .qty = 1,
    });

    constexpr OrderId    kBase = 1'000;
    constexpr std::size_t N    = 5'000;

    for (OrderId i = 0; i < N; ++i) {
        const OrderId id = kBase + i;
        engine.submit(NewOrder{
            .order_id = id, .side = Side::Buy, .type = OrderType::Limit,
            .price = 99, .limit_price = 0, .qty = 1,
        });
        engine.cancel(CancelRequest{.order_id = id});
    }

    const auto ps = engine.pool_stats();
    // At peak we hold at most: the persistent order + one transient order =
    // 2 slots from the order pool. Tight upper bound proves reuse works.
    EXPECT_LE(ps.order_peak, 2u);
    EXPECT_EQ(ps.order_in_use, 1u);  // only the persistent order remains
    // PriceLevel pool: one level, persistent, never released.
    EXPECT_EQ(ps.level_peak,   1u);
    EXPECT_EQ(ps.level_in_use, 1u);
}

TEST(PoolIntegration, RealisticWorkloadStaysWithinPoolCapacity) {
    EngineConfig cfg;
    cfg.order_pool_capacity = 4'096;
    cfg.level_pool_capacity = 512;
    MatchingEngine engine(cfg);
    engine.set_event_sink([](const Event&) {});

    WorkloadParams p;
    p.seed               = 0xABCD;
    p.message_count      = 20'000;
    p.mid_price          = 1000;
    p.price_stddev       = 5.0;
    p.qty_mean           = 8.0;
    p.target_live_orders = 256;
    WorkloadGenerator gen(p);
    while (auto m = gen.next()) dispatch(engine, *m);

    const auto ps = engine.pool_stats();
    // Sanity: pool was exercised but never came close to overflowing.
    EXPECT_GT(ps.order_peak, 100u);
    EXPECT_LT(ps.order_peak, ps.order_capacity);
    EXPECT_GT(ps.level_peak, 0u);
    EXPECT_LT(ps.level_peak, ps.level_capacity);
}

// ----- Heap-allocation accounting ------------------------------------------

TEST(PoolIntegration, HotPathAllocationsAreBoundedAndDoNotGrowWithReuse) {
    // Persistent orders on both sides keep both std::map<Price, PriceLevel*>
    // entries alive across the measurement, so they don't churn map nodes
    // either. With these plus the pools and the FlatIdMap, the only
    // resources touched on the hot path are pool slots and flat-map slots.
    MatchingEngine engine;
    engine.set_event_sink([](const Event&) {});

    engine.submit(NewOrder{
        .order_id = 1, .side = Side::Sell, .type = OrderType::Limit,
        .price = 200, .limit_price = 0, .qty = 1'000'000,
    });
    engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Limit,
        .price = 100, .limit_price = 0, .qty = 1,
    });

    auto cycle_one = [&](OrderId id) {
        engine.submit(NewOrder{
            .order_id = id, .side = Side::Buy, .type = OrderType::Limit,
            .price = 100, .limit_price = 0, .qty = 1,
        });
        engine.cancel(CancelRequest{.order_id = id});
    };

    // Warmup — pushes id_map_ buckets past their rehash threshold, primes
    // the slab pool, primes std::map node pool inside libc++/libstdc++ if
    // any.
    for (OrderId i = 1'000; i < 6'000; ++i) cycle_one(i);

    // Measurement window.
    constexpr std::size_t N = 5'000;
    reset_alloc_counter();
    enable_alloc_counter();
    for (OrderId i = 100'000; i < 100'000 + N; ++i) cycle_one(i);
    disable_alloc_counter();

    const auto count = alloc_count();

    // Chunk-11 deliverable (PRD §5.2 / §7): zero heap allocations on the
    // hot path after warmup.
    //
    // After chunks 10 + 11 every hot-path data structure has either a slab
    // pool (Order, PriceLevel) or a pre-allocated open-addressed flat map
    // (id_map_, pending_stops_idx_). The persistent ask + a single live
    // bid level keeps std::map<Price, PriceLevel*> from churning. The
    // event-sink lambda is small enough to fit std::function's SBO. The
    // budget for this loop is therefore zero.
    EXPECT_EQ(count, 0u)
        << "hot-path allocated " << count << " times — chunk-11 regression";
}

TEST(PoolIntegration, EngineProducesCorrectEventsThroughPool) {
    // Same scenario as engine_behavior_tests.cpp MarketableLimitFullyConsumes,
    // but exercised here to confirm the pool-routed code path produces
    // identical observable behavior.
    MatchingEngine engine;
    std::vector<Event> events;
    engine.set_event_sink([&](const Event& e) { events.push_back(e); });

    engine.submit(NewOrder{
        .order_id = 1, .side = Side::Sell, .type = OrderType::Limit,
        .price = 100, .limit_price = 0, .qty = 10,
    });
    events.clear();
    engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Limit,
        .price = 100, .limit_price = 0, .qty = 10,
    });

    ASSERT_EQ(events.size(), 3u);  // Ack, Trade, BookDelta
    EXPECT_TRUE(std::holds_alternative<Ack>      (events[0]));
    EXPECT_TRUE(std::holds_alternative<Trade>    (events[1]));
    EXPECT_TRUE(std::holds_alternative<BookDelta>(events[2]));
    const auto& t = std::get<Trade>(events[1]);
    EXPECT_EQ(t.price, 100);
    EXPECT_EQ(t.qty,   10u);

    // Both Order and the PriceLevel should have been returned to their pools.
    const auto ps = engine.pool_stats();
    EXPECT_EQ(ps.order_in_use, 0u);
    EXPECT_EQ(ps.level_in_use, 0u);
}

}  // namespace
