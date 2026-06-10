#include <gtest/gtest.h>

#include "orderbook/types.hpp"
#include "orderbook/version.hpp"

namespace {

TEST(Smoke, VersionStringIsReportable) {
    EXPECT_EQ(orderbook::version_string(), "0.1.0");
    EXPECT_EQ(orderbook::kVersion.major, 0);
    EXPECT_EQ(orderbook::kVersion.minor, 1);
    EXPECT_EQ(orderbook::kVersion.patch, 0);
}

TEST(Smoke, SideOppositeIsInvolution) {
    EXPECT_EQ(orderbook::opposite(orderbook::Side::Buy), orderbook::Side::Sell);
    EXPECT_EQ(orderbook::opposite(orderbook::Side::Sell), orderbook::Side::Buy);
    EXPECT_EQ(orderbook::opposite(orderbook::opposite(orderbook::Side::Buy)),
              orderbook::Side::Buy);
}

}  // namespace
