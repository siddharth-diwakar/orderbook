#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "orderbook/engine.hpp"
#include "orderbook/types.hpp"

// Synthetic workload generator — PRD §8.3.
//
// Produces a deterministic, seeded stream of InputMessages with stylized
// microstructure: prices drawn from N(mid, stddev), per-side coin flip,
// pool-balanced new-vs-cancel mix that yields ~95% cancel ratio in steady
// state (most resting orders get cancelled before they fill — matches the
// realistic mix the perf harness benchmarks against).
//
// Determinism: same params (including seed) ⇒ same message sequence, bit
// for bit, across runs and platforms (PRD §5.1). This is the property the
// replay tests and benchmarks rely on.

namespace orderbook {

struct WorkloadParams {
    // RNG seed. Two generators with the same seed and params produce the
    // exact same message sequence.
    std::uint64_t seed{0};

    // Total messages the generator will emit before next() returns nullopt.
    std::size_t   message_count{10'000};

    // Center of the price distribution (integer ticks).
    Price         mid_price{100};

    // Standard deviation of the price distribution (ticks). Wider stddev =
    // more rest-far-from-mid orders; narrower = more crosses near mid.
    double        price_stddev{2.0};

    // Mean of the exponential quantity distribution. Quantities are
    // floor()+1'd so the engine never sees qty=0.
    double        qty_mean{10.0};

    // Steady-state target for the recent-IDs pool. Cancel probability rises
    // linearly with pool occupancy so the pool stays near this size.
    std::size_t   target_live_orders{256};

    // Mix among NEW order types. Weights are normalized internally — they
    // don't have to sum to exactly 1. Defaults reflect "almost all Limit,
    // with a sprinkle of marketable types so the matching path is exercised."
    double        new_limit_weight{0.93};
    double        new_market_weight{0.02};
    double        new_ioc_weight{0.04};
    double        new_fok_weight{0.01};

    // Of the "remove an existing order" messages, this fraction become
    // MODIFY (changing price/qty) instead of CANCEL. Default mirrors real
    // markets where modify is a rare flavor of cancel-and-resubmit.
    double        modify_ratio{0.10};
};

class WorkloadGenerator {
public:
    explicit WorkloadGenerator(const WorkloadParams& params);
    ~WorkloadGenerator();

    WorkloadGenerator(const WorkloadGenerator&)            = delete;
    WorkloadGenerator& operator=(const WorkloadGenerator&) = delete;
    WorkloadGenerator(WorkloadGenerator&&)                 = delete;
    WorkloadGenerator& operator=(WorkloadGenerator&&)      = delete;

    // Pull-style. Returns nullopt once message_count messages have been
    // produced.
    [[nodiscard]] std::optional<InputMessage> next();

    // Push-style. Drives `cb` until exhausted; returns the count emitted.
    std::size_t stream(const std::function<void(const InputMessage&)>& cb);

    [[nodiscard]] std::size_t emitted()  const noexcept;
    [[nodiscard]] const WorkloadParams& params() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace orderbook
