// Differential testing — PRD §8.4.
//
// Same random message stream fed to ReferenceMatchingEngine and to
// MatchingEngine; emitted event streams must be identical except for
// the (wall-clock) `ts` field. The reference engine is correct by
// inspection; the production engine matching it event-for-event
// gives us I3 and I4 transitively.

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include <cstddef>
#include <vector>

#include "internal/reference_engine.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "randomized_helpers.hpp"

namespace {

using namespace orderbook;
using orderbook::internal::reference::ReferenceMatchingEngine;
using orderbook::testing::dispatch;
using orderbook::testing::gen_stream;
using orderbook::testing::same_event_modulo_ts;

RC_GTEST_PROP(Differential, BothEnginesEmitSameEventStream, ()) {
    const auto stream = *gen_stream();

    ReferenceMatchingEngine ref;
    MatchingEngine          prod;

    std::vector<Event> ref_events;
    std::vector<Event> prod_events;
    ref.set_event_sink ([&](const Event& e) { ref_events.push_back(e);  });
    prod.set_event_sink([&](const Event& e) { prod_events.push_back(e); });

    for (const auto& m : stream) {
        dispatch(ref,  m);
        dispatch(prod, m);
    }

    RC_ASSERT(ref_events.size() == prod_events.size());
    for (std::size_t i = 0; i < ref_events.size(); ++i) {
        RC_ASSERT(same_event_modulo_ts(ref_events[i], prod_events[i]));
    }
}

// Snapshot parity: after the stream is fully drained into both engines,
// top-of-book queries should agree. This is a cheaper, complementary check
// to the per-event diff above.
RC_GTEST_PROP(Differential, SnapshotQueriesAgree, ()) {
    const auto stream = *gen_stream();

    ReferenceMatchingEngine ref;
    MatchingEngine          prod;
    ref.set_event_sink ([](const Event&) {});
    prod.set_event_sink([](const Event&) {});

    for (const auto& m : stream) {
        dispatch(ref,  m);
        dispatch(prod, m);
    }

    RC_ASSERT(ref.best_bid()     == prod.best_bid());
    RC_ASSERT(ref.best_ask()     == prod.best_ask());
    RC_ASSERT(ref.best_bid_qty() == prod.best_bid_qty());
    RC_ASSERT(ref.best_ask_qty() == prod.best_ask_qty());

    // Full-book parity: every price level must match, level-by-level. The
    // reference engine is the oracle so the production engine has nowhere
    // to hide a mis-ordered or off-by-one level.
    const auto rb = ref.full_book(Side::Buy);
    const auto pb = prod.full_book(Side::Buy);
    RC_ASSERT(rb.size() == pb.size());
    for (std::size_t i = 0; i < rb.size(); ++i) {
        RC_ASSERT(rb[i].price         == pb[i].price);
        RC_ASSERT(rb[i].aggregate_qty == pb[i].aggregate_qty);
    }
    const auto ra = ref.full_book(Side::Sell);
    const auto pa = prod.full_book(Side::Sell);
    RC_ASSERT(ra.size() == pa.size());
    for (std::size_t i = 0; i < ra.size(); ++i) {
        RC_ASSERT(ra[i].price         == pa[i].price);
        RC_ASSERT(ra[i].aggregate_qty == pa[i].aggregate_qty);
    }

    const auto rs = ref.stats();
    const auto ps = prod.stats();
    RC_ASSERT(rs.total_volume      == ps.total_volume);
    RC_ASSERT(rs.total_trade_count == ps.total_trade_count);
    RC_ASSERT(rs.last_trade_price  == ps.last_trade_price);
    // VWAP is a derived double — both engines use the same u128 accumulator
    // and the same divisor, so bit-equality is the expected and correct
    // assertion here (it's not an approximate quantity).
    RC_ASSERT(rs.vwap == ps.vwap);
}

}  // namespace
