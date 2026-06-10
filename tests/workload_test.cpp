// Synthetic workload generator tests — PRD §5.1 (determinism) and §8.3
// (realistic microstructure).
//
// What we check:
//   * Determinism: same seed ⇒ identical message sequence.
//   * Different seeds ⇒ different sequences (sanity, not a strong claim).
//   * message_count is honored exactly.
//   * Empirical price mean is within tolerance of params.mid_price.
//   * Empirical price stddev is within tolerance of params.price_stddev.
//   * Cancel-vs-new ratio is in the realistic band PRD §7 calls for (most
//     "remove" messages are cancels, dominating the steady-state mix).
//   * Generated NEW orders have unique, monotonically increasing IDs.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstddef>
#include <unordered_set>
#include <variant>
#include <vector>

#include "orderbook/engine.hpp"
#include "orderbook/types.hpp"
#include "orderbook/workload.hpp"

namespace {

using namespace orderbook;

WorkloadParams base_params(std::uint64_t seed = 1, std::size_t n = 5000) {
    WorkloadParams p;
    p.seed               = seed;
    p.message_count      = n;
    p.mid_price          = 100;
    p.price_stddev       = 3.0;
    p.qty_mean           = 10.0;
    p.target_live_orders = 128;
    return p;
}

std::vector<InputMessage> drain(WorkloadGenerator& g) {
    std::vector<InputMessage> out;
    while (auto m = g.next()) out.push_back(*m);
    return out;
}

// Type-aware structural equality on InputMessage.
bool same_msg(const InputMessage& a, const InputMessage& b) {
    if (a.index() != b.index()) return false;
    return std::visit([&](const auto& av) -> bool {
        using T = std::decay_t<decltype(av)>;
        const auto& bv = std::get<T>(b);
        if constexpr (std::is_same_v<T, NewOrder>) {
            return av.order_id == bv.order_id && av.side == bv.side
                && av.type == bv.type && av.price == bv.price
                && av.limit_price == bv.limit_price && av.qty == bv.qty;
        } else if constexpr (std::is_same_v<T, CancelRequest>) {
            return av.order_id == bv.order_id;
        } else {  // ModifyRequest
            return av.order_id == bv.order_id
                && av.new_price == bv.new_price
                && av.new_qty   == bv.new_qty;
        }
    }, a);
}

// ----- Determinism ----------------------------------------------------------

TEST(WorkloadGen, SameSeedSameSequence) {
    WorkloadGenerator a(base_params());
    WorkloadGenerator b(base_params());
    const auto va = drain(a);
    const auto vb = drain(b);
    ASSERT_EQ(va.size(), vb.size());
    for (std::size_t i = 0; i < va.size(); ++i) {
        EXPECT_TRUE(same_msg(va[i], vb[i])) << "diverged at i=" << i;
    }
}

TEST(WorkloadGen, DifferentSeedsDifferentSequence) {
    auto p1 = base_params(1, 200);
    auto p2 = base_params(2, 200);
    WorkloadGenerator a(p1);
    WorkloadGenerator b(p2);
    const auto va = drain(a);
    const auto vb = drain(b);
    // We don't claim every message differs — just that the sequences aren't
    // bit-identical. (If they were, seeding would be broken.)
    bool any_diff = false;
    for (std::size_t i = 0; i < va.size(); ++i) {
        if (!same_msg(va[i], vb[i])) { any_diff = true; break; }
    }
    EXPECT_TRUE(any_diff);
}

TEST(WorkloadGen, EmitsExactlyMessageCount) {
    auto p = base_params(7, 1234);
    WorkloadGenerator g(p);
    const auto v = drain(g);
    EXPECT_EQ(v.size(), 1234u);
    EXPECT_EQ(g.emitted(), 1234u);
    // Past exhaustion next() stays nullopt.
    EXPECT_FALSE(g.next().has_value());
}

// ----- Distributions --------------------------------------------------------

TEST(WorkloadGen, PriceMeanAndStddevWithinTolerance) {
    auto p = base_params(42, 20000);
    p.mid_price    = 500;
    p.price_stddev = 4.0;
    WorkloadGenerator g(p);

    // Sample prices from NewOrder (Limit) — those are where price is
    // drawn from the configured distribution.
    double sum = 0;
    std::size_t n = 0;
    std::vector<double> prices;
    while (auto m = g.next()) {
        if (auto* nw = std::get_if<NewOrder>(&*m)) {
            if (nw->type == OrderType::Limit) {
                prices.push_back(static_cast<double>(nw->price));
                sum += static_cast<double>(nw->price);
                ++n;
            }
        }
    }
    ASSERT_GT(n, 1000u);
    const double mean = sum / static_cast<double>(n);
    double var = 0;
    for (double x : prices) var += (x - mean) * (x - mean);
    const double stddev = std::sqrt(var / static_cast<double>(n - 1));

    // 1% / 5% tolerances are loose enough that this won't flake but tight
    // enough that a regression to the wrong distribution shape is caught.
    EXPECT_NEAR(mean,   static_cast<double>(p.mid_price), 0.2);  // ticks
    EXPECT_NEAR(stddev, p.price_stddev, 0.3);
}

// ----- Mix ------------------------------------------------------------------

TEST(WorkloadGen, CancelHeavyMixInSteadyState) {
    auto p = base_params(123, 20000);
    p.target_live_orders = 200;
    WorkloadGenerator g(p);

    std::size_t news = 0, cancels = 0, modifies = 0;
    while (auto m = g.next()) {
        std::visit([&](const auto& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, NewOrder>)            ++news;
            else if constexpr (std::is_same_v<T, CancelRequest>)  ++cancels;
            else if constexpr (std::is_same_v<T, ModifyRequest>)  ++modifies;
        }, *m);
    }
    // We're targeting ~95% cancel ratio overall (PRD §7). At steady state
    // pool size ≈ target, so cancel-or-modify probability per step ≈ 0.5
    // and NEW ≈ 0.5. Combined with the modify_ratio defaulting to 0.10
    // of removals, expect CANCEL near 45% and MODIFY near 5%.
    const double new_frac    = static_cast<double>(news)    / 20000.0;
    const double cancel_frac = static_cast<double>(cancels) / 20000.0;
    const double mod_frac    = static_cast<double>(modifies) / 20000.0;
    EXPECT_NEAR(new_frac,    0.50, 0.10);
    EXPECT_NEAR(cancel_frac, 0.45, 0.10);
    EXPECT_NEAR(mod_frac,    0.05, 0.03);
}

TEST(WorkloadGen, NewOrderIdsAreUnique) {
    auto p = base_params(99, 10000);
    WorkloadGenerator g(p);
    std::unordered_set<OrderId> seen;
    OrderId max_seen = 0;
    while (auto m = g.next()) {
        if (auto* n = std::get_if<NewOrder>(&*m)) {
            EXPECT_TRUE(seen.insert(n->order_id).second) << "dup id " << n->order_id;
            EXPECT_GT(n->order_id, max_seen);
            max_seen = n->order_id;
        }
    }
}

}  // namespace
