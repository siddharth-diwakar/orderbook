#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "internal/sequence.hpp"
#include "internal/stats_accumulator.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/snapshot.hpp"
#include "orderbook/types.hpp"

namespace orderbook::internal::reference {

// Reference matching engine — the deliberately-slow oracle used for
// differential testing (PRD §8.4).
//
// Design rules:
//   * Correct by inspection. No clever data structures, no allocators,
//     no flat hash maps. If a reader can't trust this engine from one
//     pass, it has failed its purpose.
//   * Same public surface as MatchingEngine (submit / cancel / modify /
//     event sink / snapshot queries) so the diff harness can swap
//     engines via a template parameter.
//   * Same event order as production so per-event diff is meaningful.
class ReferenceMatchingEngine {
public:
    ReferenceMatchingEngine() = default;

    ReferenceMatchingEngine(const ReferenceMatchingEngine&)            = delete;
    ReferenceMatchingEngine& operator=(const ReferenceMatchingEngine&) = delete;
    ReferenceMatchingEngine(ReferenceMatchingEngine&&)                 = delete;
    ReferenceMatchingEngine& operator=(ReferenceMatchingEngine&&)      = delete;

    void set_event_sink(EventSink sink) { sink_ = std::move(sink); }

    void submit(const NewOrder& order);
    void cancel(const CancelRequest& req);
    void modify(const ModifyRequest& req);

    [[nodiscard]] std::optional<Price>    best_bid() const noexcept;
    [[nodiscard]] std::optional<Price>    best_ask() const noexcept;
    [[nodiscard]] std::optional<Quantity> best_bid_qty() const noexcept;
    [[nodiscard]] std::optional<Quantity> best_ask_qty() const noexcept;
    [[nodiscard]] std::optional<Quantity> qty_at(Side side, Price price) const noexcept;

    [[nodiscard]] std::vector<LevelView> depth(Side side, std::size_t max_levels) const;
    [[nodiscard]] std::vector<LevelView> full_book(Side side) const;

    [[nodiscard]] Stats stats() const noexcept;

private:
    struct RestingOrder {
        OrderId  id;
        Sequence seq;
        Quantity qty_remaining;
    };

    using Level = std::deque<RestingOrder>;
    using Bids  = std::map<Price, Level, std::greater<>>;
    using Asks  = std::map<Price, Level, std::less<>>;

    struct Locator {
        Side  side;
        Price price;
    };

    struct PendingStopRec {
        OrderId   id;
        Side      side;
        OrderType type;        // Stop or StopLimit
        Price     stop_price;
        Price     limit_price; // 0 for Stop
        Quantity  qty;
    };

    using BuyStops  = std::multimap<Price, PendingStopRec, std::less<>>;
    using SellStops = std::multimap<Price, PendingStopRec, std::greater<>>;

    struct PendingStopHandle {
        Side  side;
        Price stop_price;
    };

    // --- Emission helpers ---
    void emit(const Event& e);
    void emit_ack(OrderId id);
    void emit_reject(OrderId id, RejectReason reason);
    void emit_cancel_ack(OrderId id);
    void emit_trade(OrderId maker, OrderId taker, Price p, Quantity q, Side aggressor);
    void emit_book_delta(Side s, Price p, Quantity aggregate);

    // --- Per-order-type handlers ---
    void submit_limit(const NewOrder& order);
    void submit_market(const NewOrder& order);
    void submit_ioc(const NewOrder& order);
    void submit_fok(const NewOrder& order);
    void submit_stop_or_stoplimit(const NewOrder& order);

    // --- Triggered-stop processing ---
    void process_triggered(const PendingStopRec& s);
    void check_and_queue_triggered();
    void drain_triggered_queue();

    // --- Matching core ---
    template <typename Book>
    void match_against(Side taker_side, Price taker_price,
                       Quantity& remaining, OrderId taker_id, Book& opposite);

    [[nodiscard]] Quantity available_qty_at_or_better(Side taker_side,
                                                      Price taker_price) const noexcept;

    void rest_order(Side side, Price price, OrderId id, Quantity qty);
    bool cancel_resting(OrderId id, bool emit_cancel_ack_event);
    bool cancel_pending_stop(OrderId id, bool emit_cancel_ack_event);

    [[nodiscard]] Quantity aggregate_qty(const Level& level) const noexcept;
    [[nodiscard]] Timestamp now() const noexcept;

    // --- State ---
    Bids bids_;
    Asks asks_;
    BuyStops  buy_stops_;
    SellStops sell_stops_;
    std::unordered_map<OrderId, Locator>           ids_;
    std::unordered_map<OrderId, PendingStopHandle> pending_stops_idx_;
    SequenceGenerator                              seq_;
    EventSink                                      sink_;
    std::optional<Price>                           last_trade_price_;
    std::deque<PendingStopRec>                     triggered_queue_;

    // Running per-symbol stats (PRD §4.5). See engine.cpp for rationale.
    Quantity                                       total_volume_{0};
    std::uint64_t                                  total_trade_count_{0};
    Notional                                       notional_sum_{0};
};

}  // namespace orderbook::internal::reference
