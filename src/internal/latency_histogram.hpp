#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

// HDR-style latency histogram (PRD §7 / §8.5).
//
// Storage:
//   * 32 magnitude buckets covering values up to 2^37 ns (~137 s).
//   * 32 linear subbuckets within each magnitude — fixed-point resolution
//     of ~3% within any magnitude.
//
// Implementation is header-only, allocation-free at use time, and small
// enough to live on the stack. Designed to be record()'d at hot-path
// frequencies without timer overhead — the per-record cost is one
// __builtin_clzll plus two shifts plus an increment.

namespace orderbook::internal {

class LatencyHistogram {
public:
    static constexpr std::size_t kNumMagnitudes = 32;
    static constexpr std::size_t kSubBuckets    = 32;          // 5 bits
    static constexpr std::uint64_t kBelowMax    = kSubBuckets; // values [0, 32)

    void record(std::uint64_t value_ns) noexcept {
        ++total_;
        if (value_ns >= max_recorded_) max_recorded_ = value_ns;
        if (value_ns < kBelowMax) {
            ++below_[value_ns];
            return;
        }
        // Compute magnitude m = floor(log2(value)) - 5. Each magnitude
        // covers values in [2^(m+5), 2^(m+6)) divided into 32 subbuckets
        // of width 2^m each.
        const auto leading_zero = static_cast<std::size_t>(__builtin_clzll(value_ns));
        const std::size_t hi    = 63 - leading_zero;          // floor(log2(v))
        const std::size_t mag   = hi - 5;
        if (mag >= kNumMagnitudes) {
            // Clamp into the top magnitude bucket — we'd rather under-resolve
            // the absurdly large tail than crash.
            buckets_[kNumMagnitudes - 1][kSubBuckets - 1] += 1;
            return;
        }
        const std::size_t sub = (value_ns >> mag) - kSubBuckets;
        ++buckets_[mag][sub];
    }

    [[nodiscard]] std::uint64_t total_count()  const noexcept { return total_; }
    [[nodiscard]] std::uint64_t max_recorded() const noexcept { return max_recorded_; }

    // pct in [0, 100]. Returns the smallest value v such that
    // (count of samples <= v) / total >= pct/100.
    [[nodiscard]] std::uint64_t percentile(double pct) const noexcept {
        if (total_ == 0) return 0;
        const auto target = static_cast<std::uint64_t>(
            (static_cast<double>(total_) * pct / 100.0) + 0.5);
        const std::uint64_t needed = std::max<std::uint64_t>(1, target);

        std::uint64_t cum = 0;
        // Below threshold buckets (linear, one count per ns).
        for (std::size_t i = 0; i < kBelowMax; ++i) {
            cum += below_[i];
            if (cum >= needed) return i;
        }
        // Magnitude × subbucket walk.
        for (std::size_t m = 0; m < kNumMagnitudes; ++m) {
            for (std::size_t s = 0; s < kSubBuckets; ++s) {
                cum += buckets_[m][s];
                if (cum >= needed) {
                    // Upper bound of this bucket: subbucket s spans
                    // [(32 + s) * 2^m, (33 + s) * 2^m).
                    return (static_cast<std::uint64_t>(kSubBuckets) + s + 1)
                           * (std::uint64_t{1} << m) - 1;
                }
            }
        }
        return max_recorded_;
    }

    void merge(const LatencyHistogram& other) noexcept {
        total_ += other.total_;
        if (other.max_recorded_ > max_recorded_) max_recorded_ = other.max_recorded_;
        for (std::size_t i = 0; i < kBelowMax; ++i) below_[i] += other.below_[i];
        for (std::size_t m = 0; m < kNumMagnitudes; ++m) {
            for (std::size_t s = 0; s < kSubBuckets; ++s) {
                buckets_[m][s] += other.buckets_[m][s];
            }
        }
    }

    void reset() noexcept {
        total_ = 0;
        max_recorded_ = 0;
        below_.fill(0);
        for (auto& row : buckets_) row.fill(0);
    }

private:
    std::array<std::uint64_t, kBelowMax>                                        below_{};
    std::array<std::array<std::uint64_t, kSubBuckets>, kNumMagnitudes>          buckets_{};
    std::uint64_t                                                               total_{0};
    std::uint64_t                                                               max_recorded_{0};
};

}  // namespace orderbook::internal
