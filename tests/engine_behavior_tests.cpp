// Behavior contract that BOTH engines (reference + production) must satisfy.
//
// Same input -> same emitted-event sequence (modulo `ts`). Chunk 5 extends
// this into proper differential testing on randomized streams; for now we
// share a single TYPED_TEST suite so a divergence in either engine fails the
// same assertion.

#include <gtest/gtest.h>

#include <cstddef>
#include <variant>
#include <vector>

#include "internal/reference_engine.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/types.hpp"

namespace {

using namespace orderbook;

template <typename EngineT>
class EngineBehavior : public ::testing::Test {
protected:
    EngineT            engine;
    std::vector<Event> events;

    void SetUp() override {
        engine.set_event_sink([this](const Event& e) { events.push_back(e); });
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

    template <typename T>
    [[nodiscard]] const T* as(std::size_t i) const {
        return std::get_if<T>(&this->events.at(i));
    }
};

using EngineTypes = ::testing::Types<
    orderbook::internal::reference::ReferenceMatchingEngine,
    orderbook::MatchingEngine>;
TYPED_TEST_SUITE(EngineBehavior, EngineTypes);

// ----- Resting + best-bid/ask ----------------------------------------------

TYPED_TEST(EngineBehavior, RestingBidEmitsAckAndBookDelta) {
    this->submit_limit(1, Side::Buy, 100, 10);
    ASSERT_EQ(this->events.size(), 2u);
    ASSERT_NE(this->template as<Ack>(0), nullptr);
    EXPECT_EQ(this->template as<Ack>(0)->order_id, 1u);
    const auto* d = this->template as<BookDelta>(1);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->side,          Side::Buy);
    EXPECT_EQ(d->price,         100);
    EXPECT_EQ(d->aggregate_qty, 10u);
    EXPECT_EQ(this->engine.best_bid(), 100);
    EXPECT_EQ(this->engine.best_ask(), std::nullopt);
}

TYPED_TEST(EngineBehavior, BestBidIsHighestOfTwoLevels) {
    this->submit_limit(1, Side::Buy, 100, 10);
    this->submit_limit(2, Side::Buy, 101, 5);
    EXPECT_EQ(this->engine.best_bid(), 101);
    EXPECT_EQ(this->engine.qty_at(Side::Buy, 100), 10u);
    EXPECT_EQ(this->engine.qty_at(Side::Buy, 101), 5u);
}

TYPED_TEST(EngineBehavior, BestAskIsLowestOfTwoLevels) {
    this->submit_limit(1, Side::Sell, 200, 10);
    this->submit_limit(2, Side::Sell, 199, 5);
    EXPECT_EQ(this->engine.best_ask(), 199);
}

TYPED_TEST(EngineBehavior, AggregateAcrossOrdersAtSameLevel) {
    this->submit_limit(1, Side::Buy, 100, 10);
    this->submit_limit(2, Side::Buy, 100, 7);
    EXPECT_EQ(this->engine.qty_at(Side::Buy, 100), 17u);
}

// ----- Matching: crossing taker --------------------------------------------

TYPED_TEST(EngineBehavior, MarketableLimitFullyConsumesSingleMaker) {
    this->submit_limit(1, Side::Sell, 100, 10);
    this->events.clear();
    this->submit_limit(2, Side::Buy, 100, 10);

    ASSERT_EQ(this->events.size(), 3u);
    ASSERT_NE(this->template as<Ack>(0), nullptr);
    EXPECT_EQ(this->template as<Ack>(0)->order_id, 2u);

    const auto* t = this->template as<Trade>(1);
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(t->maker_order_id, 1u);
    EXPECT_EQ(t->taker_order_id, 2u);
    EXPECT_EQ(t->price,          100);
    EXPECT_EQ(t->qty,            10u);
    EXPECT_EQ(t->aggressor,      Side::Buy);

    const auto* d = this->template as<BookDelta>(2);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->side,          Side::Sell);
    EXPECT_EQ(d->price,         100);
    EXPECT_EQ(d->aggregate_qty, 0u);

    EXPECT_EQ(this->engine.best_ask(), std::nullopt);
    EXPECT_EQ(this->engine.best_bid(), std::nullopt);
}

TYPED_TEST(EngineBehavior, PartialFillLeavesMakerResting) {
    this->submit_limit(1, Side::Sell, 100, 10);
    this->events.clear();
    this->submit_limit(2, Side::Buy, 100, 4);

    ASSERT_EQ(this->events.size(), 3u);
    EXPECT_EQ(this->template as<Trade>(1)->qty, 4u);
    const auto* d = this->template as<BookDelta>(2);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->aggregate_qty, 6u);
    EXPECT_EQ(this->engine.qty_at(Side::Sell, 100), 6u);
    EXPECT_EQ(this->engine.best_bid(), std::nullopt);
}

TYPED_TEST(EngineBehavior, TakerRemainderRestsOnBook) {
    this->submit_limit(1, Side::Sell, 100, 4);
    this->events.clear();
    this->submit_limit(2, Side::Buy, 100, 10);

    ASSERT_EQ(this->events.size(), 4u);
    const auto* d_ask = this->template as<BookDelta>(2);
    const auto* d_bid = this->template as<BookDelta>(3);
    ASSERT_NE(d_ask, nullptr);
    ASSERT_NE(d_bid, nullptr);
    EXPECT_EQ(d_ask->side,           Side::Sell);
    EXPECT_EQ(d_ask->aggregate_qty,  0u);
    EXPECT_EQ(d_bid->side,           Side::Buy);
    EXPECT_EQ(d_bid->price,          100);
    EXPECT_EQ(d_bid->aggregate_qty,  6u);

    EXPECT_EQ(this->engine.best_bid(), 100);
    EXPECT_EQ(this->engine.best_ask(), std::nullopt);
}

TYPED_TEST(EngineBehavior, FifoWithinPriceLevel) {
    this->submit_limit(1, Side::Sell, 100, 5);
    this->submit_limit(2, Side::Sell, 100, 5);
    this->events.clear();
    this->submit_limit(3, Side::Buy, 100, 10);

    ASSERT_EQ(this->events.size(), 4u);
    const auto* t1 = this->template as<Trade>(1);
    const auto* t2 = this->template as<Trade>(2);
    ASSERT_NE(t1, nullptr);
    ASSERT_NE(t2, nullptr);
    EXPECT_EQ(t1->maker_order_id, 1u);
    EXPECT_EQ(t2->maker_order_id, 2u);
}

TYPED_TEST(EngineBehavior, WalksMultipleLevelsBestFirst) {
    this->submit_limit(1, Side::Sell, 100, 3);
    this->submit_limit(2, Side::Sell, 101, 5);
    this->events.clear();
    this->submit_limit(3, Side::Buy, 102, 6);

    ASSERT_EQ(this->events.size(), 5u);
    EXPECT_EQ(this->template as<Trade>(1)->price, 100);
    EXPECT_EQ(this->template as<Trade>(1)->qty,   3u);
    EXPECT_EQ(this->template as<BookDelta>(2)->aggregate_qty, 0u);
    EXPECT_EQ(this->template as<Trade>(3)->price, 101);
    EXPECT_EQ(this->template as<Trade>(3)->qty,   3u);
    EXPECT_EQ(this->template as<BookDelta>(4)->aggregate_qty, 2u);

    EXPECT_EQ(this->engine.best_ask(), 101);
    EXPECT_EQ(this->engine.qty_at(Side::Sell, 101), 2u);
}

TYPED_TEST(EngineBehavior, NonCrossingLimitJustRests) {
    this->submit_limit(1, Side::Sell, 100, 10);
    this->events.clear();
    this->submit_limit(2, Side::Buy, 99, 5);

    ASSERT_EQ(this->events.size(), 2u);
    EXPECT_NE(this->template as<Ack>(0), nullptr);
    EXPECT_EQ(this->template as<BookDelta>(1)->price,         99);
    EXPECT_EQ(this->template as<BookDelta>(1)->aggregate_qty, 5u);
}

// ----- Cancel ---------------------------------------------------------------

TYPED_TEST(EngineBehavior, CancelRestingOrderEmitsBookDeltaAndCancelAck) {
    this->submit_limit(1, Side::Buy, 100, 10);
    this->events.clear();
    this->engine.cancel(CancelRequest{.order_id = 1});

    ASSERT_EQ(this->events.size(), 2u);
    const auto* d = this->template as<BookDelta>(0);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->aggregate_qty, 0u);
    EXPECT_NE(this->template as<CancelAck>(1), nullptr);
    EXPECT_EQ(this->engine.best_bid(), std::nullopt);
}

TYPED_TEST(EngineBehavior, CancelUnknownIdRejects) {
    this->engine.cancel(CancelRequest{.order_id = 42});
    ASSERT_EQ(this->events.size(), 1u);
    const auto* r = this->template as<Reject>(0);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->order_id, 42u);
    EXPECT_EQ(r->reason,   RejectReason::UnknownOrderId);
}

// ----- Modify ---------------------------------------------------------------

TYPED_TEST(EngineBehavior, ModifyQtyDecreasePreservesPriority) {
    this->submit_limit(1, Side::Buy, 100, 10);
    this->submit_limit(2, Side::Buy, 100, 5);
    this->events.clear();

    this->engine.modify(ModifyRequest{.order_id = 1, .new_price = 100, .new_qty = 3});
    ASSERT_EQ(this->events.size(), 2u);
    EXPECT_EQ(this->template as<BookDelta>(0)->aggregate_qty, 8u);
    EXPECT_NE(this->template as<Ack>(1), nullptr);

    this->events.clear();
    this->submit_limit(3, Side::Sell, 100, 8);
    ASSERT_EQ(this->events.size(), 4u);
    EXPECT_EQ(this->template as<Trade>(1)->maker_order_id, 1u);
    EXPECT_EQ(this->template as<Trade>(1)->qty,            3u);
    EXPECT_EQ(this->template as<Trade>(2)->maker_order_id, 2u);
    EXPECT_EQ(this->template as<Trade>(2)->qty,            5u);
}

TYPED_TEST(EngineBehavior, ModifyPriceChangeCancelsAndResubmits) {
    this->submit_limit(1, Side::Buy, 100, 10);
    this->events.clear();

    this->engine.modify(ModifyRequest{.order_id = 1, .new_price = 101, .new_qty = 10});
    ASSERT_EQ(this->events.size(), 4u);
    EXPECT_EQ(this->template as<BookDelta>(0)->price,         100);
    EXPECT_EQ(this->template as<BookDelta>(0)->aggregate_qty, 0u);
    EXPECT_NE(this->template as<CancelAck>(1), nullptr);
    EXPECT_NE(this->template as<Ack>(2), nullptr);
    EXPECT_EQ(this->template as<BookDelta>(3)->price,         101);
    EXPECT_EQ(this->template as<BookDelta>(3)->aggregate_qty, 10u);

    EXPECT_EQ(this->engine.best_bid(), 101);
}

TYPED_TEST(EngineBehavior, ModifyQtyIncreaseLosesPriority) {
    this->submit_limit(1, Side::Buy, 100, 10);
    this->submit_limit(2, Side::Buy, 100, 5);
    this->events.clear();

    this->engine.modify(ModifyRequest{.order_id = 1, .new_price = 100, .new_qty = 12});

    this->events.clear();
    this->submit_limit(3, Side::Sell, 100, 5);
    ASSERT_GE(this->events.size(), 2u);
    EXPECT_EQ(this->template as<Trade>(1)->maker_order_id, 2u);
}

TYPED_TEST(EngineBehavior, ModifyUnknownIdRejects) {
    this->engine.modify(ModifyRequest{.order_id = 99, .new_price = 100, .new_qty = 1});
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::UnknownOrderId);
}

TYPED_TEST(EngineBehavior, ModifyInvalidPriceRejects) {
    this->submit_limit(1, Side::Buy, 100, 10);
    this->events.clear();
    this->engine.modify(ModifyRequest{.order_id = 1, .new_price = 0, .new_qty = 5});
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::InvalidPrice);
}

// ----- Submission edge cases ------------------------------------------------

TYPED_TEST(EngineBehavior, DuplicateOrderIdRejected) {
    this->submit_limit(1, Side::Buy, 100, 10);
    this->events.clear();
    this->submit_limit(1, Side::Buy, 100, 5);
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::DuplicateOrderId);
}

// ----- Market ---------------------------------------------------------------

TYPED_TEST(EngineBehavior, MarketOnEmptyBookRejectsWithNoLiquidity) {
    this->engine.submit(NewOrder{
        .order_id = 1, .side = Side::Buy, .type = OrderType::Market,
        .price = 0, .limit_price = 0, .qty = 5,
    });
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::MarketNoLiquidity);
}

TYPED_TEST(EngineBehavior, MarketBuyFullyConsumesBestAsk) {
    this->submit_limit(1, Side::Sell, 100, 10);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Market,
        .price = 0, .limit_price = 0, .qty = 10,
    });
    // Ack -> Trade(100,10) -> BookDelta(ask cleared)
    ASSERT_EQ(this->events.size(), 3u);
    EXPECT_EQ(this->template as<Trade>(1)->price, 100);
    EXPECT_EQ(this->template as<Trade>(1)->qty,   10u);
    EXPECT_EQ(this->template as<BookDelta>(2)->aggregate_qty, 0u);
    EXPECT_EQ(this->engine.best_ask(), std::nullopt);
}

TYPED_TEST(EngineBehavior, MarketBuyWalksMultipleLevels) {
    this->submit_limit(1, Side::Sell, 100, 3);
    this->submit_limit(2, Side::Sell, 101, 5);
    this->submit_limit(3, Side::Sell, 102, 5);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 4, .side = Side::Buy, .type = OrderType::Market,
        .price = 0, .limit_price = 0, .qty = 7,
    });
    // Ack, Trade@100/3, BookDelta(100 cleared), Trade@101/4, BookDelta(101: 1)
    ASSERT_EQ(this->events.size(), 5u);
    EXPECT_EQ(this->template as<Trade>(1)->price, 100);
    EXPECT_EQ(this->template as<Trade>(3)->price, 101);
    EXPECT_EQ(this->engine.best_ask(), 101);
    EXPECT_EQ(this->engine.qty_at(Side::Sell, 101), 1u);
}

TYPED_TEST(EngineBehavior, MarketBuyPartialFillEmitsCancelAckForRemainder) {
    this->submit_limit(1, Side::Sell, 100, 4);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Market,
        .price = 0, .limit_price = 0, .qty = 10,
    });
    // Ack, Trade, BookDelta(ask cleared), CancelAck(remainder)
    ASSERT_EQ(this->events.size(), 4u);
    EXPECT_EQ(this->template as<Trade>(1)->qty, 4u);
    EXPECT_NE(this->template as<CancelAck>(3), nullptr);
    EXPECT_EQ(this->engine.best_ask(), std::nullopt);
    EXPECT_EQ(this->engine.best_bid(), std::nullopt);
}

// ----- IOC ------------------------------------------------------------------

TYPED_TEST(EngineBehavior, IocFullyMatchableEmitsNoCancelAck) {
    this->submit_limit(1, Side::Sell, 100, 10);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Ioc,
        .price = 100, .limit_price = 0, .qty = 5,
    });
    // Ack, Trade, BookDelta(ask: 5 remaining)
    ASSERT_EQ(this->events.size(), 3u);
    EXPECT_EQ(this->template as<Trade>(1)->qty, 5u);
    EXPECT_EQ(this->engine.qty_at(Side::Sell, 100), 5u);
}

TYPED_TEST(EngineBehavior, IocUnmatchablePriceCancelsImmediately) {
    this->submit_limit(1, Side::Sell, 101, 10);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Ioc,
        .price = 100, .limit_price = 0, .qty = 5,
    });
    // Ack, CancelAck (no trades, no resting)
    ASSERT_EQ(this->events.size(), 2u);
    EXPECT_NE(this->template as<Ack>(0), nullptr);
    EXPECT_NE(this->template as<CancelAck>(1), nullptr);
    EXPECT_EQ(this->engine.best_bid(), std::nullopt);
    EXPECT_EQ(this->engine.qty_at(Side::Sell, 101), 10u);
}

TYPED_TEST(EngineBehavior, IocPartialFillCancelsRemainder) {
    this->submit_limit(1, Side::Sell, 100, 4);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Ioc,
        .price = 100, .limit_price = 0, .qty = 10,
    });
    // Ack, Trade, BookDelta(cleared), CancelAck(remainder)
    ASSERT_EQ(this->events.size(), 4u);
    EXPECT_EQ(this->template as<Trade>(1)->qty, 4u);
    EXPECT_NE(this->template as<CancelAck>(3), nullptr);
    EXPECT_EQ(this->engine.best_bid(), std::nullopt);
}

// ----- FOK ------------------------------------------------------------------

TYPED_TEST(EngineBehavior, FokInsufficientLiquidityRejects) {
    this->submit_limit(1, Side::Sell, 100, 4);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Fok,
        .price = 100, .limit_price = 0, .qty = 10,
    });
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::FokInsufficientQty);
    EXPECT_EQ(this->engine.qty_at(Side::Sell, 100), 4u);  // book untouched
}

TYPED_TEST(EngineBehavior, FokSufficientLiquidityFillsAtomically) {
    this->submit_limit(1, Side::Sell, 100, 6);
    this->submit_limit(2, Side::Sell, 101, 5);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 3, .side = Side::Buy, .type = OrderType::Fok,
        .price = 101, .limit_price = 0, .qty = 10,
    });
    // Ack, Trade@100/6, BookDelta(cleared), Trade@101/4, BookDelta(101:1)
    ASSERT_EQ(this->events.size(), 5u);
    EXPECT_EQ(this->template as<Trade>(1)->price, 100);
    EXPECT_EQ(this->template as<Trade>(3)->price, 101);
    EXPECT_EQ(this->engine.qty_at(Side::Sell, 101), 1u);
}

TYPED_TEST(EngineBehavior, FokRequiresPriceCrossingNotJustPresence) {
    // Resting ask at 101 — FOK Buy at 100 must not see it as available.
    this->submit_limit(1, Side::Sell, 101, 10);
    this->events.clear();
    this->engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Fok,
        .price = 100, .limit_price = 0, .qty = 5,
    });
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::FokInsufficientQty);
}

// ----- Stop / StopLimit -----------------------------------------------------

TYPED_TEST(EngineBehavior, StopRestsUntilLastTradeReaches) {
    this->submit_limit(1, Side::Sell, 105, 10);  // resting ask
    // Submit a Buy Stop at 105 — no last-trade yet, so just Ack.
    this->engine.submit(NewOrder{
        .order_id = 2, .side = Side::Buy, .type = OrderType::Stop,
        .price = 105, .limit_price = 0, .qty = 5,
    });
    // Resting ask BookDelta + Ack for the stop.
    EXPECT_EQ(this->engine.best_ask(), 105);
    // qty_at on the ask still untouched
    EXPECT_EQ(this->engine.qty_at(Side::Sell, 105), 10u);
}

TYPED_TEST(EngineBehavior, BuyStopFiresWhenTradeAtOrAboveStopPrice) {
    // Pre-load asks: 100, 105, 110
    this->submit_limit(1, Side::Sell, 100, 5);
    this->submit_limit(2, Side::Sell, 105, 5);
    this->submit_limit(3, Side::Sell, 110, 5);
    // Buy Stop at 105 — armed but not yet eligible.
    this->engine.submit(NewOrder{
        .order_id = 4, .side = Side::Buy, .type = OrderType::Stop,
        .price = 105, .limit_price = 0, .qty = 5,
    });
    this->events.clear();
    // Trigger trade at 100 — does NOT fire the stop (100 < 105 for a buy stop).
    this->submit_limit(5, Side::Buy, 100, 5);
    // Ack(5), Trade@100/5, BookDelta(100 cleared). No stop firing.
    ASSERT_EQ(this->events.size(), 3u);
    // Now a buy at 105 — trade at 105 >= 105 fires the buy stop, which becomes
    // a Market that consumes 5 @ 110 (next available ask).
    this->events.clear();
    this->submit_limit(6, Side::Buy, 105, 5);
    // The matching emits: Ack(6), Trade@105/5, BookDelta(105 cleared),
    // then drain processes stop id=4: Trade@110/5, BookDelta(110 cleared).
    ASSERT_EQ(this->events.size(), 5u);
    EXPECT_EQ(this->template as<Trade>(1)->taker_order_id, 6u);
    EXPECT_EQ(this->template as<Trade>(1)->price,          105);
    EXPECT_EQ(this->template as<Trade>(3)->taker_order_id, 4u);  // the stop
    EXPECT_EQ(this->template as<Trade>(3)->price,          110);
    EXPECT_EQ(this->engine.best_ask(), std::nullopt);
}

TYPED_TEST(EngineBehavior, SellStopFiresWhenTradeAtOrBelowStopPrice) {
    this->submit_limit(1, Side::Buy, 100, 5);  // bids at 100
    this->submit_limit(2, Side::Buy, 95, 5);   // bids at 95
    // Sell Stop at 100 — armed but not eligible.
    this->engine.submit(NewOrder{
        .order_id = 3, .side = Side::Sell, .type = OrderType::Stop,
        .price = 100, .limit_price = 0, .qty = 5,
    });
    this->events.clear();
    // Sell at 100 — trade at 100 fires the sell stop. Sell stop becomes Market
    // selling 5, hits 95 (next bid).
    this->submit_limit(4, Side::Sell, 100, 5);
    // Ack(4), Trade@100, BookDelta(100 cleared), Trade@95, BookDelta(95 cleared)
    ASSERT_EQ(this->events.size(), 5u);
    EXPECT_EQ(this->template as<Trade>(1)->price, 100);
    EXPECT_EQ(this->template as<Trade>(3)->price, 95);
    EXPECT_EQ(this->template as<Trade>(3)->taker_order_id, 3u);  // the stop
    EXPECT_EQ(this->engine.best_bid(), std::nullopt);
}

TYPED_TEST(EngineBehavior, StopAlreadyEligibleAtSubmissionFiresImmediately) {
    this->submit_limit(1, Side::Sell, 100, 5);
    this->submit_limit(2, Side::Sell, 110, 5);
    // Establish a last-trade at 100.
    this->submit_limit(3, Side::Buy, 100, 5);
    this->events.clear();
    // Now submit a Buy Stop at 100. Already eligible: fires immediately,
    // consumes the 110 ask (only one left).
    this->engine.submit(NewOrder{
        .order_id = 4, .side = Side::Buy, .type = OrderType::Stop,
        .price = 100, .limit_price = 0, .qty = 5,
    });
    // Ack(4), Trade@110/5, BookDelta(110 cleared)
    ASSERT_EQ(this->events.size(), 3u);
    EXPECT_NE(this->template as<Ack>(0), nullptr);
    EXPECT_EQ(this->template as<Trade>(1)->price, 110);
}

TYPED_TEST(EngineBehavior, StopLimitTriggersAndRestsRemainder) {
    this->submit_limit(1, Side::Sell, 100, 5);
    this->submit_limit(2, Side::Sell, 110, 5);
    // Establish last-trade at 100.
    this->submit_limit(3, Side::Buy, 100, 5);
    this->events.clear();
    // Buy StopLimit: stop=100 (already eligible), limit=105.
    // Becomes a Limit Buy at 105 — does NOT cross the 110 ask. Rests at 105.
    this->engine.submit(NewOrder{
        .order_id = 4, .side = Side::Buy, .type = OrderType::StopLimit,
        .price = 100, .limit_price = 105, .qty = 5,
    });
    // Ack(4), BookDelta(bid 105: 5).
    ASSERT_EQ(this->events.size(), 2u);
    EXPECT_EQ(this->engine.best_bid(), 105);
    EXPECT_EQ(this->engine.qty_at(Side::Buy, 105), 5u);
}

TYPED_TEST(EngineBehavior, CancelPendingStop) {
    this->engine.submit(NewOrder{
        .order_id = 1, .side = Side::Buy, .type = OrderType::Stop,
        .price = 105, .limit_price = 0, .qty = 5,
    });
    this->events.clear();
    this->engine.cancel(CancelRequest{.order_id = 1});
    // Only a CancelAck — no BookDelta (the stop wasn't on the book).
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_NE(this->template as<CancelAck>(0), nullptr);
}

TYPED_TEST(EngineBehavior, ModifyPendingStopRejectsAsUnsupported) {
    this->engine.submit(NewOrder{
        .order_id = 1, .side = Side::Buy, .type = OrderType::Stop,
        .price = 105, .limit_price = 0, .qty = 5,
    });
    this->events.clear();
    this->engine.modify(ModifyRequest{.order_id = 1, .new_price = 110, .new_qty = 3});
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::Unsupported);
}

TYPED_TEST(EngineBehavior, DuplicateIdAcrossPendingStopAndLimitRejected) {
    this->engine.submit(NewOrder{
        .order_id = 1, .side = Side::Buy, .type = OrderType::Stop,
        .price = 105, .limit_price = 0, .qty = 5,
    });
    this->events.clear();
    this->submit_limit(1, Side::Buy, 99, 5);
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::DuplicateOrderId);
}

TYPED_TEST(EngineBehavior, StructuralRejectPropagated) {
    this->engine.submit(NewOrder{
        .order_id = 1, .side = Side::Buy, .type = OrderType::Limit,
        .price = -1, .limit_price = 0, .qty = 10,
    });
    ASSERT_EQ(this->events.size(), 1u);
    EXPECT_EQ(this->template as<Reject>(0)->reason, RejectReason::InvalidPrice);
}

// ----- Event sequencing -----------------------------------------------------

TYPED_TEST(EngineBehavior, AllEmittedSequencesAreStrictlyMonotonic) {
    this->submit_limit(1, Side::Sell, 100, 5);
    this->submit_limit(2, Side::Sell, 101, 5);
    this->submit_limit(3, Side::Buy,  102, 8);
    this->engine.cancel(CancelRequest{.order_id = 0});
    this->submit_limit(4, Side::Buy, 99, 1);

    Sequence prev = 0;
    for (const auto& e : this->events) {
        const Sequence s = std::visit([](const auto& ev) { return ev.seq; }, e);
        ASSERT_GT(s, prev);
        prev = s;
    }
}

}  // namespace
