// HDR-style latency histogram unit tests (PRD §8.5).
//
// Histogram correctness is the foundation of the bench harness — if the
// percentiles report wrong numbers, the headline perf claims are unverifiable.

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <vector>

#include "internal/latency_histogram.hpp"

namespace {

using orderbook::internal::LatencyHistogram;

TEST(LatencyHistogram, EmptyHistogramReturnsZero) {
    LatencyHistogram h;
    EXPECT_EQ(h.total_count(),    0u);
    EXPECT_EQ(h.percentile(50),   0u);
    EXPECT_EQ(h.percentile(99),   0u);
    EXPECT_EQ(h.max_recorded(),   0u);
}

TEST(LatencyHistogram, SmallValuesExactRecall) {
    LatencyHistogram h;
    for (std::uint64_t v = 0; v < 32; ++v) h.record(v);
    EXPECT_EQ(h.total_count(), 32u);
    EXPECT_EQ(h.percentile(50),  15u);  // ceil(32 * 0.5) = 16 → idx 15
    EXPECT_EQ(h.percentile(100), 31u);
    EXPECT_EQ(h.max_recorded(),  31u);
}

TEST(LatencyHistogram, PercentilesAreMonotonic) {
    LatencyHistogram h;
    std::mt19937_64 rng(42);
    std::exponential_distribution<double> dist(1.0 / 500.0);
    for (int i = 0; i < 10'000; ++i) {
        h.record(static_cast<std::uint64_t>(dist(rng)));
    }
    const auto p50  = h.percentile(50);
    const auto p90  = h.percentile(90);
    const auto p99  = h.percentile(99);
    const auto p999 = h.percentile(99.9);
    EXPECT_LE(p50,  p90);
    EXPECT_LE(p90,  p99);
    EXPECT_LE(p99,  p999);
}

TEST(LatencyHistogram, MaxRecordedTracksHighWater) {
    LatencyHistogram h;
    h.record(100);
    h.record(50);
    h.record(1'000'000);
    h.record(200);
    EXPECT_EQ(h.max_recorded(), 1'000'000u);
}

TEST(LatencyHistogram, PercentileApproximatesUniformDist) {
    // Record values 0..9999. p50 should be ~5000 and p99 ~9900 within
    // the histogram's relative-resolution budget (~3% per magnitude,
    // ~1 ns per value below 32).
    LatencyHistogram h;
    for (std::uint64_t v = 0; v < 10'000; ++v) h.record(v);
    EXPECT_GE(h.percentile(50),  4'500u);
    EXPECT_LE(h.percentile(50),  5'500u);
    EXPECT_GE(h.percentile(99),  9'500u);
    EXPECT_LE(h.percentile(99), 10'500u);
}

TEST(LatencyHistogram, Merge) {
    LatencyHistogram a, b;
    for (int i = 0; i < 100; ++i) a.record(static_cast<std::uint64_t>(i));
    for (int i = 0; i < 100; ++i) b.record(static_cast<std::uint64_t>(i + 1000));
    a.merge(b);
    EXPECT_EQ(a.total_count(), 200u);
    EXPECT_EQ(a.max_recorded(), 1099u);
    EXPECT_LE(a.percentile(50),  150u);  // first 100 samples in [0,99]
    EXPECT_GE(a.percentile(75), 1000u);  // by 75% we're into the second pool
}

}  // namespace
