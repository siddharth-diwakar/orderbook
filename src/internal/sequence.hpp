#pragma once

#include "orderbook/types.hpp"

namespace orderbook::internal {

// Monotonic counter used as the *sole* source of priority "time" on the
// matching path (PRD §6.3). Engine owns one per shard. Single-threaded:
// the matching path is single-writer per symbol (PRD §5.3).
//
// next() returns 1 on first call. The 0 sentinel is reserved to mean
// "no sequence assigned yet" — useful for default-constructed events
// and unit-test poisoning.
class SequenceGenerator {
public:
    SequenceGenerator() noexcept = default;

    SequenceGenerator(const SequenceGenerator&)            = delete;
    SequenceGenerator& operator=(const SequenceGenerator&) = delete;
    SequenceGenerator(SequenceGenerator&&)                 = delete;
    SequenceGenerator& operator=(SequenceGenerator&&)      = delete;

    [[nodiscard]] Sequence next() noexcept { return ++seq_; }
    [[nodiscard]] Sequence peek() const noexcept { return seq_; }

private:
    Sequence seq_{0};
};

}  // namespace orderbook::internal
