#include <gtest/gtest.h>

#include "internal/validation.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/types.hpp"

namespace {

using namespace orderbook;
using internal::validate_modify;
using internal::validate_new;

// Convenience: a baseline valid Limit buy at price 100, qty 10.
NewOrder good_limit() {
    return NewOrder{
        .order_id    = 1,
        .side        = Side::Buy,
        .type        = OrderType::Limit,
        .price       = 100,
        .limit_price = 0,
        .qty         = 10,
    };
}

TEST(ValidateNew, BaselineLimitAccepted) {
    EXPECT_FALSE(validate_new(good_limit()).has_value());
}

TEST(ValidateNew, ZeroQuantityRejected) {
    auto o = good_limit();
    o.qty = 0;
    auto r = validate_new(o);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, RejectReason::InvalidQuantity);
}

TEST(ValidateNew, ZeroQuantityRejectedEvenForMarket) {
    auto o = good_limit();
    o.type = OrderType::Market;
    o.qty  = 0;
    o.price = 0;  // legitimately ignored for market
    auto r = validate_new(o);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, RejectReason::InvalidQuantity);
}

TEST(ValidateNew, LimitWithNonPositivePriceRejected) {
    for (Price p : {Price{0}, Price{-1}, Price{-100}}) {
        auto o = good_limit();
        o.price = p;
        auto r = validate_new(o);
        ASSERT_TRUE(r.has_value()) << "price=" << p;
        EXPECT_EQ(*r, RejectReason::InvalidPrice) << "price=" << p;
    }
}

TEST(ValidateNew, MarketIgnoresPrice) {
    auto o = good_limit();
    o.type  = OrderType::Market;
    o.price = -42;  // garbage; should not matter
    EXPECT_FALSE(validate_new(o).has_value());
}

TEST(ValidateNew, IocAndFokRequirePositivePrice) {
    for (auto t : {OrderType::Ioc, OrderType::Fok}) {
        auto o  = good_limit();
        o.type  = t;
        o.price = 0;
        auto r  = validate_new(o);
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(*r, RejectReason::InvalidPrice);
    }
}

TEST(ValidateNew, StopRequiresPositiveStopPrice) {
    auto o  = good_limit();
    o.type  = OrderType::Stop;
    o.price = 0;
    auto r  = validate_new(o);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, RejectReason::InvalidPrice);
}

TEST(ValidateNew, StopLimitRequiresBothPrices) {
    auto o        = good_limit();
    o.type        = OrderType::StopLimit;
    o.price       = 100;
    o.limit_price = 0;
    auto r        = validate_new(o);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, RejectReason::InvalidPrice);

    o.price       = 0;
    o.limit_price = 100;
    r = validate_new(o);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(*r, RejectReason::InvalidPrice);

    o.price       = 100;
    o.limit_price = 99;
    EXPECT_FALSE(validate_new(o).has_value());
}

TEST(ValidateModify, BaselineAccepted) {
    ModifyRequest r{.order_id = 1, .new_price = 100, .new_qty = 5};
    EXPECT_FALSE(validate_modify(r).has_value());
}

TEST(ValidateModify, ZeroQuantityRejected) {
    ModifyRequest r{.order_id = 1, .new_price = 100, .new_qty = 0};
    auto v = validate_modify(r);
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, RejectReason::InvalidQuantity);
}

TEST(ValidateModify, NonPositivePriceRejected) {
    for (Price p : {Price{0}, Price{-1}}) {
        ModifyRequest r{.order_id = 1, .new_price = p, .new_qty = 5};
        auto v = validate_modify(r);
        ASSERT_TRUE(v.has_value()) << "price=" << p;
        EXPECT_EQ(*v, RejectReason::InvalidPrice);
    }
}

}  // namespace
