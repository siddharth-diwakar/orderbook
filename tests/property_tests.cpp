// Property-based tests for PRD §8.2 invariants.
//
//   I1 — book is never crossed (best bid >= best ask)
//        nor locked (best bid == best ask).
//   I5 — emitted event sequence numbers are strictly monotonic.
//
// I3 (FIFO within level) and I4 (Trade has a maker) ride on the differential
// test in differential_test.cpp: the reference engine's FIFO is obvious by
// inspection (std::deque::front), so production matching the reference event
// stream is the proof of I3/I4.

#include <gtest/gtest.h>
#include <rapidcheck/gtest.h>

#include <variant>
#include <vector>

#include "internal/reference_engine.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/types.hpp"
#include "randomized_helpers.hpp"

namespace {

using namespace orderbook;
using orderbook::internal::reference::ReferenceMatchingEngine;
using orderbook::testing::dispatch;
using orderbook::testing::gen_stream;
using orderbook::testing::Message;

// I1: never crossed/locked. After every accepted message, if both sides
// have a level, best_bid must be strictly less than best_ask.
template <typename Engine>
void check_never_crossed(const std::vector<Message>& msgs) {
    Engine eng;
    eng.set_event_sink([](const Event&) {});
    for (const auto& m : msgs) {
        dispatch(eng, m);
        const auto bid = eng.best_bid();
        const auto ask = eng.best_ask();
        if (bid && ask) {
            RC_ASSERT(*bid < *ask);
        }
    }
}

// I5: every emitted event's seq is strictly greater than the previous.
template <typename Engine>
void check_seq_strictly_monotonic(const std::vector<Message>& msgs) {
    Engine eng;
    Sequence prev = 0;
    bool     ok   = true;
    eng.set_event_sink([&](const Event& e) {
        const Sequence s = std::visit(
            [](const auto& ev) { return ev.seq; }, e);
        if (s <= prev) ok = false;
        prev = s;
    });
    for (const auto& m : msgs) dispatch(eng, m);
    RC_ASSERT(ok);
}

RC_GTEST_PROP(InvariantsRef, BookNeverCrossedOrLocked, ()) {
    const auto stream = *gen_stream();
    check_never_crossed<ReferenceMatchingEngine>(stream);
}

RC_GTEST_PROP(InvariantsProd, BookNeverCrossedOrLocked, ()) {
    const auto stream = *gen_stream();
    check_never_crossed<MatchingEngine>(stream);
}

RC_GTEST_PROP(InvariantsRef, SequenceStrictlyMonotonic, ()) {
    const auto stream = *gen_stream();
    check_seq_strictly_monotonic<ReferenceMatchingEngine>(stream);
}

RC_GTEST_PROP(InvariantsProd, SequenceStrictlyMonotonic, ()) {
    const auto stream = *gen_stream();
    check_seq_strictly_monotonic<MatchingEngine>(stream);
}

}  // namespace
