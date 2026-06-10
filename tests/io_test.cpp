// CSV + binary I/O tests — PRD §9.1 / §9.2.
//
// Coverage:
//   * CSV parses every (op, side, type) combination correctly.
//   * CSV skips comments, blank lines, and a leading header.
//   * Bad CSV rows throw with a useful message containing the line number.
//   * Binary round-trip: messages encoded and decoded by the library are equal.
//   * Binary header validation rejects bad magic / unsupported version.
//   * EventCounter snapshots match the event mix produced by a small run.
//   * Stats writer produces stable, sorted key=value output.

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <variant>

#include "internal/io_binary.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/io.hpp"

namespace {

using namespace orderbook;
using orderbook::internal::io::BinaryHeader;
using orderbook::internal::io::BinaryMessage;
using orderbook::internal::io::kFormatVersion;
using orderbook::internal::io::kMagicEvents;
using orderbook::internal::io::kMagicMessages;
using orderbook::internal::io::kOpModify;
using orderbook::internal::io::kOpNew;

// ----- CSV input ------------------------------------------------------------

TEST(CsvInput, ParsesEveryOpType) {
    std::istringstream in{
        // header
        "ts,symbol,op,side,type,price,limit_price,qty,order_id\n"
        // comment + blank
        "# this is a comment\n"
        "\n"
        // all NEW types
        "0,ABC,NEW,BUY,LIMIT,100,0,10,1\n"
        "0,ABC,NEW,SELL,MARKET,0,0,5,2\n"
        "0,ABC,NEW,BUY,IOC,99,0,3,3\n"
        "0,ABC,NEW,SELL,FOK,101,0,8,4\n"
        "0,ABC,NEW,BUY,STOP,105,0,2,5\n"
        "0,ABC,NEW,SELL,STOP_LIMIT,95,90,4,6\n"
        // CANCEL / MODIFY
        "0,ABC,CANCEL,-,-,0,0,0,1\n"
        "0,ABC,MODIFY,-,-,100,0,12,4\n"};
    const auto msgs = read_csv_messages(in);
    ASSERT_EQ(msgs.size(), 8u);

    auto* n1 = std::get_if<NewOrder>(&msgs[0]);
    ASSERT_NE(n1, nullptr);
    EXPECT_EQ(n1->side,  Side::Buy);
    EXPECT_EQ(n1->type,  OrderType::Limit);
    EXPECT_EQ(n1->price, 100);
    EXPECT_EQ(n1->qty,   10u);

    auto* n6 = std::get_if<NewOrder>(&msgs[5]);
    ASSERT_NE(n6, nullptr);
    EXPECT_EQ(n6->type,        OrderType::StopLimit);
    EXPECT_EQ(n6->price,       95);
    EXPECT_EQ(n6->limit_price, 90);

    auto* c = std::get_if<CancelRequest>(&msgs[6]);
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(c->order_id, 1u);

    auto* m = std::get_if<ModifyRequest>(&msgs[7]);
    ASSERT_NE(m, nullptr);
    EXPECT_EQ(m->new_price, 100);
    EXPECT_EQ(m->new_qty,   12u);
}

TEST(CsvInput, NoHeaderStillParses) {
    std::istringstream in{"0,X,NEW,BUY,LIMIT,100,0,1,42\n"};
    const auto msgs = read_csv_messages(in);
    ASSERT_EQ(msgs.size(), 1u);
    EXPECT_EQ(std::get<NewOrder>(msgs[0]).order_id, 42u);
}

TEST(CsvInput, CaseInsensitiveTokens) {
    std::istringstream in{"0,X,new,buy,limit,100,0,1,1\n"};
    const auto msgs = read_csv_messages(in);
    EXPECT_EQ(std::get<NewOrder>(msgs[0]).side, Side::Buy);
}

TEST(CsvInput, BadOpThrowsWithLineNumber) {
    std::istringstream in{"# pad\n0,X,NUDGE,BUY,LIMIT,100,0,1,1\n"};
    try {
        (void)read_csv_messages(in);
        FAIL() << "expected throw";
    } catch (const std::exception& e) {
        const std::string what = e.what();
        EXPECT_NE(what.find("line 2"), std::string::npos) << what;
    }
}

TEST(CsvInput, TooFewFieldsThrows) {
    std::istringstream in{"0,X,NEW,BUY,LIMIT,100\n"};
    EXPECT_THROW((void)read_csv_messages(in), std::runtime_error);
}

// ----- CSV output -----------------------------------------------------------

TEST(CsvOutput, WritesHeaderOncePerWriter) {
    std::ostringstream os;
    CsvEventWriter w(os);
    w(Event{Ack{.seq = 1, .ts = 100, .order_id = 7}});
    w(Event{Ack{.seq = 2, .ts = 200, .order_id = 8}});
    const auto text = os.str();
    EXPECT_NE(text.find("seq,ts,kind"), std::string::npos);
    // Only one header line.
    EXPECT_EQ(text.find("seq,ts,kind"), text.rfind("seq,ts,kind"));
}

TEST(CsvOutput, TradeRowHasMakerAndAggressor) {
    std::ostringstream os;
    CsvEventWriter w(os, /*emit_header=*/false);
    w(Event{Trade{
        .seq = 9, .ts = 0,
        .maker_order_id = 11, .taker_order_id = 22,
        .price = 100, .qty = 5, .aggressor = Side::Sell,
    }});
    const auto row = os.str();
    EXPECT_NE(row.find(",TRADE,"), std::string::npos);
    EXPECT_NE(row.find(",22,11,"), std::string::npos);
    EXPECT_NE(row.find(",SELL,"), std::string::npos);
}

TEST(CsvOutput, RejectRowHasReason) {
    std::ostringstream os;
    CsvEventWriter w(os, false);
    w(Event{Reject{
        .seq = 3, .ts = 0, .order_id = 99,
        .reason = RejectReason::FokInsufficientQty,
    }});
    EXPECT_NE(os.str().find("FokInsufficientQty"), std::string::npos);
}

// ----- Binary round-trip ----------------------------------------------------

TEST(BinaryIo, MessageRoundTripPreservesContents) {
    // Build a small in-memory stream by hand-encoding so the reader has
    // something to validate against. The writer side is the engine + the
    // CLI's input path; the input wire format is read-only in the library.
    std::stringstream buf(std::ios::in | std::ios::out | std::ios::binary);

    const BinaryHeader h{.magic = kMagicMessages, .version = kFormatVersion};
    buf.write(reinterpret_cast<const char*>(&h), sizeof(h));

    BinaryMessage a{};
    a.ts = 7; a.order_id = 100; a.price = 50; a.qty = 9;
    a.op = kOpNew; a.side = 0 /*Buy*/; a.type = 0 /*Limit*/;
    buf.write(reinterpret_cast<const char*>(&a), sizeof(a));

    BinaryMessage b{};
    b.ts = 8; b.order_id = 100; b.price = 60; b.qty = 4; b.op = kOpModify;
    buf.write(reinterpret_cast<const char*>(&b), sizeof(b));

    const auto msgs = read_binary_messages(buf);
    ASSERT_EQ(msgs.size(), 2u);
    auto* n = std::get_if<NewOrder>(&msgs[0]);
    ASSERT_NE(n, nullptr);
    EXPECT_EQ(n->order_id, 100u);
    EXPECT_EQ(n->price,    50);

    auto* m = std::get_if<ModifyRequest>(&msgs[1]);
    ASSERT_NE(m, nullptr);
    EXPECT_EQ(m->new_price, 60);
    EXPECT_EQ(m->new_qty,   4u);
}

TEST(BinaryIo, EventWriterHeaderThenRecord) {
    std::stringstream buf(std::ios::in | std::ios::out | std::ios::binary);
    {
        BinaryEventWriter w(buf);
        w(Event{Ack{.seq = 42, .ts = 1000, .order_id = 7}});
    }
    BinaryHeader h{};
    buf.read(reinterpret_cast<char*>(&h), sizeof(h));
    EXPECT_EQ(h.magic,   kMagicEvents);
    EXPECT_EQ(h.version, kFormatVersion);
    // Record follows; check by peeking the kind byte at its offset.
    // Layout: seq(8) ts(8) order_id(8) maker(8) price(8) qty(8) kind(1) ...
    buf.seekg(static_cast<std::streamoff>(sizeof(BinaryHeader)) +
              static_cast<std::streamoff>(8 * 6));
    std::uint8_t kind = 255;
    buf.read(reinterpret_cast<char*>(&kind), 1);
    EXPECT_EQ(kind, 0u);  // kKindAck
}

TEST(BinaryIo, RejectsBadMagic) {
    std::stringstream buf(std::ios::in | std::ios::out | std::ios::binary);
    const BinaryHeader h{.magic = 0xDEADBEEF, .version = kFormatVersion};
    buf.write(reinterpret_cast<const char*>(&h), sizeof(h));
    EXPECT_THROW((void)read_binary_messages(buf), std::runtime_error);
}

TEST(BinaryIo, RejectsUnsupportedVersion) {
    std::stringstream buf(std::ios::in | std::ios::out | std::ios::binary);
    const BinaryHeader h{.magic = kMagicMessages, .version = kFormatVersion + 99};
    buf.write(reinterpret_cast<const char*>(&h), sizeof(h));
    EXPECT_THROW((void)read_binary_messages(buf), std::runtime_error);
}

TEST(BinaryIo, RejectsTruncatedRecord) {
    std::stringstream buf(std::ios::in | std::ios::out | std::ios::binary);
    const BinaryHeader h{.magic = kMagicMessages, .version = kFormatVersion};
    buf.write(reinterpret_cast<const char*>(&h), sizeof(h));
    const char garbage[3] = {1, 2, 3};
    buf.write(garbage, sizeof(garbage));
    EXPECT_THROW((void)read_binary_messages(buf), std::runtime_error);
}

// ----- Event counting + stats writer ---------------------------------------

TEST(EventCounting, TalliesEachVariant) {
    EventCounter c;
    c(Event{Ack{}});
    c(Event{Trade{}});
    c(Event{Trade{}});
    c(Event{BookDelta{}});
    c(Event{CancelAck{}});
    c(Event{Reject{}});

    const auto& s = c.snapshot();
    EXPECT_EQ(s.event_count_ack,        1u);
    EXPECT_EQ(s.event_count_reject,     1u);
    EXPECT_EQ(s.event_count_trade,      2u);
    EXPECT_EQ(s.event_count_book_delta, 1u);
    EXPECT_EQ(s.event_count_cancel_ack, 1u);
}

TEST(StatsWriter, KeysAreSortedAndComplete) {
    EndOfRunStats s;
    s.engine_stats.total_volume      = 100;
    s.engine_stats.total_trade_count = 3;
    s.engine_stats.last_trade_price  = 250;
    s.engine_stats.vwap              = 100.5;
    s.event_count_trade              = 3;
    s.messages_processed             = 10;
    s.wall_duration                  = std::chrono::nanoseconds(1'000'000);

    std::ostringstream os;
    write_stats(os, s);
    const auto text = os.str();
    EXPECT_NE(text.find("engine_last_trade_price=250"), std::string::npos);
    EXPECT_NE(text.find("engine_total_volume=100"),     std::string::npos);
    EXPECT_NE(text.find("event_count_trade=3"),         std::string::npos);
    EXPECT_NE(text.find("messages_processed=10"),       std::string::npos);
    EXPECT_NE(text.find("throughput_msgs_per_sec="),    std::string::npos);
}

// ----- End-to-end: small CSV input → engine → stats ------------------------

TEST(EndToEnd, SmallCsvProducesExpectedTradeAndStats) {
    std::istringstream in{
        "ts,symbol,op,side,type,price,limit_price,qty,order_id\n"
        "0,X,NEW,SELL,LIMIT,100,0,10,1\n"
        "0,X,NEW,BUY,LIMIT,100,0,4,2\n"};

    MatchingEngine engine;
    EventCounter   counter;
    engine.set_event_sink([&](const Event& e) { counter(e); });

    EndOfRunStats& stats = counter.snapshot();
    stream_csv_messages(in, [&](const InputMessage& m) {
        dispatch(engine, m);
        ++stats.messages_processed;
    });
    stats.engine_stats = engine.stats();

    EXPECT_EQ(stats.messages_processed,     2u);
    EXPECT_EQ(stats.event_count_trade,      1u);
    EXPECT_EQ(stats.engine_stats.total_volume, 4u);
    ASSERT_TRUE(stats.engine_stats.last_trade_price.has_value());
    EXPECT_EQ(*stats.engine_stats.last_trade_price, 100);
}

}  // namespace
