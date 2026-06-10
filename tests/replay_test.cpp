// Replay tests — drive both engines with realistic synthetic workloads and
// assert the invariants and parities PRD §5.1 / §8.2 / §8.3 / §8.4 call for.
//
//   Invariants    — book never crosses/locks; sequences strictly monotonic.
//   Determinism   — same seed → bit-identical events (modulo wall-clock ts).
//   Differential  — production engine matches the reference oracle on a
//                   long synthetic run (event-for-event, plus snapshot+stats).

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

#include "internal/reference_engine.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/snapshot.hpp"
#include "orderbook/types.hpp"
#include "orderbook/workload.hpp"
#include "randomized_helpers.hpp"

namespace {

using namespace orderbook;
using orderbook::internal::reference::ReferenceMatchingEngine;
using orderbook::testing::same_event_modulo_ts;

// Smaller than the headline benchmark workload but large enough to exercise
// the matching path under realistic mix without making CI sluggish.
constexpr std::size_t kReplayCount = 20'000;

WorkloadParams params(std::uint64_t seed,
                      std::size_t   count = kReplayCount) {
    WorkloadParams p;
    p.seed               = seed;
    p.message_count      = count;
    p.mid_price          = 1000;
    p.price_stddev       = 5.0;
    p.qty_mean           = 8.0;
    p.target_live_orders = 256;
    return p;
}

template <typename Engine, typename Callback>
void drive(Engine& eng, const WorkloadParams& p, Callback&& on_event) {
    eng.set_event_sink(std::forward<Callback>(on_event));
    WorkloadGenerator gen(p);
    while (auto m = gen.next()) dispatch(eng, *m);
}

// ----- I1 + I5 under realistic workload (PRD §8.2) -------------------------

TEST(Replay, ProductionEngineNeverCrossesOrLocks) {
    MatchingEngine eng;
    drive(eng, params(0xC0FFEE), [&](const Event&) {
        const auto bid = eng.best_bid();
        const auto ask = eng.best_ask();
        if (bid && ask) ASSERT_LT(*bid, *ask);
    });
}

TEST(Replay, ProductionEngineSequenceStrictlyMonotonic) {
    MatchingEngine eng;
    Sequence prev = 0;
    bool monotonic = true;
    drive(eng, params(0xBADC0DE), [&](const Event& e) {
        const Sequence s = std::visit([](const auto& ev) { return ev.seq; }, e);
        if (s <= prev) monotonic = false;
        prev = s;
    });
    EXPECT_TRUE(monotonic);
}

// ----- Determinism under realistic workload (PRD §5.1) ---------------------

TEST(Replay, SameSeedProducesSameEventStreamModuloTs) {
    auto run = [&](std::uint64_t seed) {
        std::vector<Event> events;
        MatchingEngine eng;
        drive(eng, params(seed, 5'000),
              [&](const Event& e) { events.push_back(e); });
        return events;
    };
    const auto a = run(0xFEEDFACE);
    const auto b = run(0xFEEDFACE);
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        ASSERT_TRUE(same_event_modulo_ts(a[i], b[i])) << "diverged at i=" << i;
    }
}

// ----- Differential on realistic workload (PRD §8.4) -----------------------

TEST(Replay, ReferenceAndProductionAgreeEventForEvent) {
    const auto p = params(0xDEADBEEF, 10'000);

    std::vector<Event> ref_events, prod_events;
    ReferenceMatchingEngine ref;
    MatchingEngine          prod;
    ref.set_event_sink ([&](const Event& e) { ref_events.push_back(e);  });
    prod.set_event_sink([&](const Event& e) { prod_events.push_back(e); });

    WorkloadGenerator gen_a(p), gen_b(p);
    while (auto m = gen_a.next()) dispatch(ref,  *m);
    while (auto m = gen_b.next()) dispatch(prod, *m);

    ASSERT_EQ(ref_events.size(), prod_events.size());
    for (std::size_t i = 0; i < ref_events.size(); ++i) {
        ASSERT_TRUE(same_event_modulo_ts(ref_events[i], prod_events[i]))
            << "event mismatch at i=" << i;
    }
}

TEST(Replay, ReferenceAndProductionAgreeOnSnapshotAndStats) {
    const auto p = params(0x12345, 8'000);

    ReferenceMatchingEngine ref;
    MatchingEngine          prod;
    ref.set_event_sink ([](const Event&) {});
    prod.set_event_sink([](const Event&) {});

    WorkloadGenerator gen_a(p), gen_b(p);
    while (auto m = gen_a.next()) dispatch(ref,  *m);
    while (auto m = gen_b.next()) dispatch(prod, *m);

    EXPECT_EQ(ref.best_bid(),     prod.best_bid());
    EXPECT_EQ(ref.best_ask(),     prod.best_ask());
    EXPECT_EQ(ref.best_bid_qty(), prod.best_bid_qty());
    EXPECT_EQ(ref.best_ask_qty(), prod.best_ask_qty());

    const auto rb = ref.full_book(Side::Buy);
    const auto pb = prod.full_book(Side::Buy);
    ASSERT_EQ(rb.size(), pb.size());
    for (std::size_t i = 0; i < rb.size(); ++i) {
        EXPECT_EQ(rb[i].price,         pb[i].price);
        EXPECT_EQ(rb[i].aggregate_qty, pb[i].aggregate_qty);
    }
    const auto ra = ref.full_book(Side::Sell);
    const auto pa = prod.full_book(Side::Sell);
    ASSERT_EQ(ra.size(), pa.size());
    for (std::size_t i = 0; i < ra.size(); ++i) {
        EXPECT_EQ(ra[i].price,         pa[i].price);
        EXPECT_EQ(ra[i].aggregate_qty, pa[i].aggregate_qty);
    }

    const auto rs = ref.stats();
    const auto ps = prod.stats();
    EXPECT_EQ(rs.total_volume,      ps.total_volume);
    EXPECT_EQ(rs.total_trade_count, ps.total_trade_count);
    EXPECT_EQ(rs.last_trade_price,  ps.last_trade_price);
    EXPECT_EQ(rs.vwap,              ps.vwap);
}

}  // namespace
