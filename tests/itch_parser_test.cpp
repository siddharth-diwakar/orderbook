// ITCH 5.0 parser tests (PRD M5).
//
// We hand-craft each supported message's byte layout per the ITCH 5.0
// specification and verify the parser pulls the right big-endian fields
// out at the right offsets.

#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <variant>

#include "internal/itch_parser.hpp"

namespace {

using namespace orderbook::internal::itch;

// Helpers for constructing big-endian field bytes inline.
void put_u16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v >> 8);
    p[1] = static_cast<std::uint8_t>(v);
}
void put_u32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v >> 24);
    p[1] = static_cast<std::uint8_t>(v >> 16);
    p[2] = static_cast<std::uint8_t>(v >>  8);
    p[3] = static_cast<std::uint8_t>(v);
}
void put_u48(std::uint8_t* p, std::uint64_t v) {
    p[0] = static_cast<std::uint8_t>(v >> 40);
    p[1] = static_cast<std::uint8_t>(v >> 32);
    p[2] = static_cast<std::uint8_t>(v >> 24);
    p[3] = static_cast<std::uint8_t>(v >> 16);
    p[4] = static_cast<std::uint8_t>(v >>  8);
    p[5] = static_cast<std::uint8_t>(v);
}
void put_u64(std::uint8_t* p, std::uint64_t v) {
    put_u32(p,     static_cast<std::uint32_t>(v >> 32));
    put_u32(p + 4, static_cast<std::uint32_t>(v));
}

TEST(ItchParser, BigEndianDecodersRoundtrip) {
    std::uint8_t buf[8] = {};
    put_u16(buf, 0xBEEF);
    EXPECT_EQ(be_u16(buf), 0xBEEFu);
    put_u32(buf, 0xCAFEBABEu);
    EXPECT_EQ(be_u32(buf), 0xCAFEBABEu);
    put_u48(buf, 0x010203040506ULL);
    EXPECT_EQ(be_u48(buf), 0x010203040506ULL);
    put_u64(buf, 0x0102030405060708ULL);
    EXPECT_EQ(be_u64(buf), 0x0102030405060708ULL);
}

TEST(ItchParser, AddOrderDecodesAllFields) {
    std::uint8_t buf[kSizeAddOrder] = {};
    buf[0] = 'A';
    put_u16(buf + 1,  42);                 // stock_locate
    put_u16(buf + 3,  0);                  // tracking
    put_u48(buf + 5,  123'456'789ULL);     // timestamp
    put_u64(buf + 11, 0xABCD'EFFFULL);     // order_ref
    buf[19] = 'B';                         // side
    put_u32(buf + 20, 100);                // shares
    std::memcpy(buf + 24, "AAPL    ", 8);  // stock
    put_u32(buf + 32, 1'500'000);          // price = $150.0000

    const auto msg = decode(std::span{buf, kSizeAddOrder});
    ASSERT_TRUE(msg.has_value());
    const auto* a = std::get_if<AddOrder>(&*msg);
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(a->stock_locate, 42u);
    EXPECT_EQ(a->timestamp_ns, 123'456'789u);
    EXPECT_EQ(a->order_ref,    0xABCD'EFFFu);
    EXPECT_EQ(a->side,         'B');
    EXPECT_EQ(a->shares,       100u);
    EXPECT_EQ(a->price,        1'500'000u);
    EXPECT_EQ(std::string_view(a->stock, 4), "AAPL");
}

TEST(ItchParser, AddOrderWithMpidUsesSameDecoder) {
    // 'F' carries A's payload + 4 bytes attribution. Decoder ignores the trailer.
    std::uint8_t buf[kSizeAddOrderMpid] = {};
    buf[0] = 'F';
    put_u64(buf + 11, 0x1234'5678ULL);
    buf[19] = 'S';
    put_u32(buf + 20, 75);
    put_u32(buf + 32, 999);
    std::memcpy(buf + 36, "MPID", 4);

    const auto msg = decode(std::span{buf, kSizeAddOrderMpid});
    ASSERT_TRUE(msg.has_value());
    const auto* a = std::get_if<AddOrder>(&*msg);
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(a->order_ref, 0x1234'5678u);
    EXPECT_EQ(a->side,      'S');
    EXPECT_EQ(a->shares,    75u);
    EXPECT_EQ(a->price,     999u);
}

TEST(ItchParser, OrderDeleteDecodesRef) {
    std::uint8_t buf[kSizeOrderDelete] = {};
    buf[0] = 'D';
    put_u64(buf + 11, 0xDEAD'BEEFULL);
    const auto msg = decode(std::span{buf, kSizeOrderDelete});
    ASSERT_TRUE(msg.has_value());
    const auto* d = std::get_if<OrderDelete>(&*msg);
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->order_ref, 0xDEAD'BEEFu);
}

TEST(ItchParser, OrderCancelDecodesPartialQty) {
    std::uint8_t buf[kSizeOrderCancel] = {};
    buf[0] = 'X';
    put_u64(buf + 11, 0xCAFE'F00DULL);
    put_u32(buf + 19, 42);
    const auto msg = decode(std::span{buf, kSizeOrderCancel});
    ASSERT_TRUE(msg.has_value());
    const auto* x = std::get_if<OrderCancel>(&*msg);
    ASSERT_NE(x, nullptr);
    EXPECT_EQ(x->order_ref,        0xCAFE'F00Du);
    EXPECT_EQ(x->cancelled_shares, 42u);
}

TEST(ItchParser, OrderReplaceDecodesBothRefs) {
    std::uint8_t buf[kSizeOrderReplace] = {};
    buf[0] = 'U';
    put_u64(buf + 11, 0x1111ULL);  // original
    put_u64(buf + 19, 0x2222ULL);  // new
    put_u32(buf + 27, 500);        // shares
    put_u32(buf + 31, 999'999);    // price
    const auto msg = decode(std::span{buf, kSizeOrderReplace});
    ASSERT_TRUE(msg.has_value());
    const auto* u = std::get_if<OrderReplace>(&*msg);
    ASSERT_NE(u, nullptr);
    EXPECT_EQ(u->original_order_ref, 0x1111u);
    EXPECT_EQ(u->new_order_ref,      0x2222u);
    EXPECT_EQ(u->shares,             500u);
    EXPECT_EQ(u->price,              999'999u);
}

TEST(ItchParser, UnknownTagBecomesSkipped) {
    std::uint8_t buf[8] = {'R', 0, 0, 0, 0, 0, 0, 0};
    const auto msg = decode(std::span{buf, sizeof(buf)});
    ASSERT_TRUE(msg.has_value());
    const auto* s = std::get_if<Skipped>(&*msg);
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->tag, 'R');
}

TEST(ItchParser, EmptyPayloadReturnsNullopt) {
    EXPECT_FALSE(decode(std::span<const std::uint8_t>{}).has_value());
}

TEST(ItchParser, TooShortPayloadReturnsNullopt) {
    std::uint8_t buf[3] = {'A', 0, 0};  // 'A' needs 36 bytes
    EXPECT_FALSE(decode(std::span{buf, sizeof(buf)}).has_value());
}

}  // namespace
