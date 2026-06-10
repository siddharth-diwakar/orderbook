// Google Benchmark microbenches for the hot ops (PRD §8.5).
//
// Microbenches isolate a single op type and measure its core cost. Each
// bench is bounded — fixed iteration count via Iterations(N), pools sized
// to fit — so the harness produces stable numbers that don't drift with
// google/benchmark's auto-iteration sizing.
//
// Caveats:
//   * Event sink discards events. We're measuring matching cost, not
//     downstream consumption.
//   * Wall-clock from std::chrono on macOS arm64 (PRD §5.4 dev-convenience
//     target); the headline numbers come from Linux x86_64 reference
//     hardware via bench/run_bench.sh.

#include <benchmark/benchmark.h>

#include <cstdint>

#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/types.hpp"

namespace {

using namespace orderbook;

constexpr auto noop_sink = [](const Event&) noexcept {};

// All benches run this many iterations. Pools sized to comfortably fit the
// largest scenario (add: book grows to N; cancel: book shrinks from N).
constexpr std::int64_t kIters    = 100'000;
constexpr std::size_t  kPoolSize = 200'000;

EngineConfig make_cfg() {
    EngineConfig cfg;
    cfg.order_pool_capacity = kPoolSize;
    cfg.id_map_max_entries  = kPoolSize;
    return cfg;
}

// ----- BM_AddCancelNoncrossing ---------------------------------------------
//
// Steady-state cost of adding a non-crossing Limit and immediately cancelling
// it, with persistent orders on both sides keeping std::map levels alive
// (same setup as the zero-alloc integration test). Each iteration goes
// through submit + cancel — divide the reported time by 2 for per-op cost.

static void BM_AddCancelNoncrossing(benchmark::State& state) {
    MatchingEngine engine(make_cfg());
    engine.set_event_sink(noop_sink);

    engine.submit(NewOrder{
        .order_id = 1, .side = Side::Sell, .type = OrderType::Limit,
        .price = 1'000'000, .limit_price = 0, .qty = 1,
    });
    engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Limit,
        .price = 100, .limit_price = 0, .qty = 1,
    });

    OrderId id = 100;
    for (auto _ : state) {
        engine.submit(NewOrder{
            .order_id    = id,
            .side        = Side::Buy,
            .type        = OrderType::Limit,
            .price       = 100,
            .limit_price = 0,
            .qty         = 1,
        });
        engine.cancel(CancelRequest{.order_id = id});
        ++id;
    }
    state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_AddCancelNoncrossing)->Iterations(kIters);

// ----- BM_AddCrossing ------------------------------------------------------
//
// Pre-seeds N resting asks at one price; the timed loop submits N marketable
// Buys, each fully consuming one ask. Measures the matching path through
// emit_trade + level cleanup.

static void BM_AddCrossing(benchmark::State& state) {
    MatchingEngine engine(make_cfg());
    engine.set_event_sink(noop_sink);

    OrderId next_id = 1;
    for (std::int64_t i = 0; i < kIters; ++i) {
        engine.submit(NewOrder{
            .order_id    = next_id++,
            .side        = Side::Sell,
            .type        = OrderType::Limit,
            .price       = 100,
            .limit_price = 0,
            .qty         = 1,
        });
    }
    for (auto _ : state) {
        engine.submit(NewOrder{
            .order_id    = next_id++,
            .side        = Side::Buy,
            .type        = OrderType::Limit,
            .price       = 100,
            .limit_price = 0,
            .qty         = 1,
        });
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_AddCrossing)->Iterations(kIters);

// ----- BM_CancelResting ----------------------------------------------------
//
// Pre-seed N resting orders, then cancel them in submission order. Measures
// cancel() — the FlatIdMap find/erase + Pool release + PriceLevel unlink.

static void BM_CancelResting(benchmark::State& state) {
    MatchingEngine engine(make_cfg());
    engine.set_event_sink(noop_sink);

    OrderId next_id = 1;
    for (std::int64_t i = 0; i < kIters; ++i) {
        engine.submit(NewOrder{
            .order_id    = next_id++,
            .side        = Side::Buy,
            .type        = OrderType::Limit,
            .price       = 100 + (i & 0x3F),  // spread across 64 price levels
            .limit_price = 0,
            .qty         = 1,
        });
    }
    OrderId cancel_id = 1;
    for (auto _ : state) {
        engine.cancel(CancelRequest{.order_id = cancel_id++});
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_CancelResting)->Iterations(kIters);

// ----- BM_BestBid ----------------------------------------------------------

static void BM_BestBid(benchmark::State& state) {
    MatchingEngine engine;
    engine.set_event_sink(noop_sink);
    for (int i = 0; i < 64; ++i) {
        engine.submit(NewOrder{
            .order_id    = static_cast<OrderId>(i + 1),
            .side        = Side::Buy,
            .type        = OrderType::Limit,
            .price       = 100 - i,
            .limit_price = 0,
            .qty         = 1,
        });
    }
    for (auto _ : state) {
        benchmark::DoNotOptimize(engine.best_bid());
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_BestBid);

// ----- BM_BestBidQty -------------------------------------------------------

static void BM_BestBidQty(benchmark::State& state) {
    MatchingEngine engine;
    engine.set_event_sink(noop_sink);
    for (int i = 0; i < 64; ++i) {
        engine.submit(NewOrder{
            .order_id    = static_cast<OrderId>(i + 1),
            .side        = Side::Buy,
            .type        = OrderType::Limit,
            .price       = 100 - i,
            .limit_price = 0,
            .qty         = 1,
        });
    }
    for (auto _ : state) {
        benchmark::DoNotOptimize(engine.best_bid_qty());
    }
    state.SetItemsProcessed(state.iterations());
}
BENCHMARK(BM_BestBidQty);

}  // namespace
