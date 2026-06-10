// Snapshot & per-symbol-stats tests — PRD §4.5.
//
// Shared TYPED_TEST surface so both engines (reference + production) must
// agree on:
//   * top-of-book size queries
//   * L2 depth ordering (best-first) and truncation by max_levels
//   * full-book snapshot
//   * running stats: volume, trade count, last trade price, VWAP

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <vector>

#include "internal/reference_engine.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/snapshot.hpp"
#include "orderbook/types.hpp"

namespace {

using namespace orderbook;

template <typename EngineT>
class SnapshotBehavior : public ::testing::Test {
protected:
    EngineT engine;

    void SetUp() override {
        // Sink is set but discards — we're querying state, not events.
        engine.set_event_sink([](const Event&) {});
    }

    void submit_limit(OrderId id, Side s, Price p, Quantity q) {
        engine.submit(NewOrder{
            .order_id    = id,
            .side        = s,
            .type        = OrderType::Limit,
            .price       = p,
            .limit_price = 0,
            .qty         = q,
        });
    }
};

using EngineTypes = ::testing::Types<
    orderbook::internal::reference::ReferenceMatchingEngine,
    orderbook::MatchingEngine>;
TYPED_TEST_SUITE(SnapshotBehavior, EngineTypes);

// ----- Top-of-book sizes ----------------------------------------------------

TYPED_TEST(SnapshotBehavior, BestSidesNullOnEmptyBook) {
    EXPECT_EQ(this->engine.best_bid_qty(), std::nullopt);
    EXPECT_EQ(this->engine.best_ask_qty(), std::nullopt);
}

TYPED_TEST(SnapshotBehavior, BestBidQtyAggregatesAtBestPrice) {
    this->submit_limit(1, Side::Buy, 100, 3);
    this->submit_limit(2, Side::Buy, 100, 4);
    this->submit_limit(3, Side::Buy,  99, 7);  // lower — should not contribute
    EXPECT_EQ(this->engine.best_bid_qty(), 7u);
}

TYPED_TEST(SnapshotBehavior, BestAskQtyAggregatesAtBestPrice) {
    this->submit_limit(1, Side::Sell, 101, 2);
    this->submit_limit(2, Side::Sell, 101, 6);
    this->submit_limit(3, Side::Sell, 102, 9);
    EXPECT_EQ(this->engine.best_ask_qty(), 8u);
}

// ----- Depth ----------------------------------------------------------------

TYPED_TEST(SnapshotBehavior, DepthEmptyOnEmptyBook) {
    EXPECT_TRUE(this->engine.depth(Side::Buy, 5).empty());
    EXPECT_TRUE(this->engine.depth(Side::Sell, 5).empty());
}

TYPED_TEST(SnapshotBehavior, DepthMaxLevelsZeroReturnsEmpty) {
    this->submit_limit(1, Side::Buy, 100, 5);
    EXPECT_TRUE(this->engine.depth(Side::Buy, 0).empty());
}

TYPED_TEST(SnapshotBehavior, BidsReturnedHighPriceFirst) {
    this->submit_limit(1, Side::Buy, 100, 5);
    this->submit_limit(2, Side::Buy, 102, 2);
    this->submit_limit(3, Side::Buy,  99, 7);

    const auto d = this->engine.full_book(Side::Buy);
    ASSERT_EQ(d.size(), 3u);
    EXPECT_EQ(d[0].price, 102);
    EXPECT_EQ(d[0].aggregate_qty, 2u);
    EXPECT_EQ(d[1].price, 100);
    EXPECT_EQ(d[1].aggregate_qty, 5u);
    EXPECT_EQ(d[2].price, 99);
    EXPECT_EQ(d[2].aggregate_qty, 7u);
}

TYPED_TEST(SnapshotBehavior, AsksReturnedLowPriceFirst) {
    this->submit_limit(1, Side::Sell, 105, 4);
    this->submit_limit(2, Side::Sell, 101, 9);
    this->submit_limit(3, Side::Sell, 110, 1);

    const auto d = this->engine.full_book(Side::Sell);
    ASSERT_EQ(d.size(), 3u);
    EXPECT_EQ(d[0].price, 101);
    EXPECT_EQ(d[1].price, 105);
    EXPECT_EQ(d[2].price, 110);
}

TYPED_TEST(SnapshotBehavior, DepthTruncatesToMaxLevels) {
    for (OrderId i = 1; i <= 6; ++i) {
        this->submit_limit(i, Side::Sell, 100 + static_cast<Price>(i), 1);
    }
    const auto d2 = this->engine.depth(Side::Sell, 2);
    ASSERT_EQ(d2.size(), 2u);
    EXPECT_EQ(d2[0].price, 101);
    EXPECT_EQ(d2[1].price, 102);
}

TYPED_TEST(SnapshotBehavior, FullBookSeesEveryLevel) {
    for (OrderId i = 1; i <= 6; ++i) {
        this->submit_limit(i, Side::Buy, 95 + static_cast<Price>(i), 1);
    }
    EXPECT_EQ(this->engine.full_book(Side::Buy).size(), 6u);
}

TYPED_TEST(SnapshotBehavior, DepthReflectsPartialFill) {
    this->submit_limit(1, Side::Sell, 100, 10);
    this->submit_limit(2, Side::Buy,  100, 3);  // matches 3 against id=1

    const auto asks = this->engine.full_book(Side::Sell);
    ASSERT_EQ(asks.size(), 1u);
    EXPECT_EQ(asks[0].price, 100);
    EXPECT_EQ(asks[0].aggregate_qty, 7u);
    EXPECT_TRUE(this->engine.full_book(Side::Buy).empty());
}

TYPED_TEST(SnapshotBehavior, DepthReflectsCancelClearingLevel) {
    this->submit_limit(1, Side::Buy, 100, 5);
    this->engine.cancel(CancelRequest{.order_id = 1});
    EXPECT_TRUE(this->engine.full_book(Side::Buy).empty());
}

// ----- Stats ----------------------------------------------------------------

TYPED_TEST(SnapshotBehavior, StatsAreZeroAndUnsetBeforeAnyTrade) {
    const auto s = this->engine.stats();
    EXPECT_EQ(s.total_volume,      0u);
    EXPECT_EQ(s.total_trade_count, 0u);
    EXPECT_EQ(s.last_trade_price,  std::nullopt);
    EXPECT_EQ(s.vwap,              std::nullopt);
}

TYPED_TEST(SnapshotBehavior, RestingOrdersDoNotMoveStats) {
    this->submit_limit(1, Side::Buy,  100, 5);
    this->submit_limit(2, Side::Sell, 102, 5);
    const auto s = this->engine.stats();
    EXPECT_EQ(s.total_volume,      0u);
    EXPECT_EQ(s.total_trade_count, 0u);
    EXPECT_EQ(s.last_trade_price,  std::nullopt);
}

TYPED_TEST(SnapshotBehavior, SingleTradeUpdatesAllStats) {
    this->submit_limit(1, Side::Sell, 100, 10);
    this->submit_limit(2, Side::Buy,  100, 4);  // one Trade of 4 @ 100

    const auto s = this->engine.stats();
    EXPECT_EQ(s.total_volume,      4u);
    EXPECT_EQ(s.total_trade_count, 1u);
    ASSERT_TRUE(s.last_trade_price.has_value());
    EXPECT_EQ(*s.last_trade_price, 100);
    ASSERT_TRUE(s.vwap.has_value());
    EXPECT_DOUBLE_EQ(*s.vwap, 100.0);
}

TYPED_TEST(SnapshotBehavior, VwapWeightsTradesByQuantity) {
    // Build asks at 100 (qty 4) and 110 (qty 6). A buy of 10 will cross both,
    // producing two Trades: (100, 4) and (110, 6).
    // VWAP = (100*4 + 110*6) / (4 + 6) = (400 + 660) / 10 = 106.0
    this->submit_limit(1, Side::Sell, 100, 4);
    this->submit_limit(2, Side::Sell, 110, 6);
    this->submit_limit(3, Side::Buy,  110, 10);

    const auto s = this->engine.stats();
    EXPECT_EQ(s.total_volume,      10u);
    EXPECT_EQ(s.total_trade_count, 2u);
    EXPECT_EQ(*s.last_trade_price, 110);
    ASSERT_TRUE(s.vwap.has_value());
    EXPECT_DOUBLE_EQ(*s.vwap, 106.0);
}

TYPED_TEST(SnapshotBehavior, CancelDoesNotMoveStats) {
    this->submit_limit(1, Side::Sell, 100, 10);
    this->submit_limit(2, Side::Buy,  100, 4);
    const auto before = this->engine.stats();
    this->engine.cancel(CancelRequest{.order_id = 1});
    const auto after = this->engine.stats();
    EXPECT_EQ(before.total_volume,      after.total_volume);
    EXPECT_EQ(before.total_trade_count, after.total_trade_count);
    EXPECT_EQ(before.last_trade_price,  after.last_trade_price);
}

}  // namespace
