#include "orderbook/engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "internal/flat_id_map.hpp"
#include "internal/order.hpp"
#include "internal/pool.hpp"
#include "internal/price_level.hpp"
#include "internal/sequence.hpp"
#include "internal/stats_accumulator.hpp"
#include "internal/validation.hpp"

namespace orderbook {

namespace {

using internal::Order;
using internal::PriceLevel;
using internal::SequenceGenerator;

[[nodiscard]] bool crosses(Side taker_side, Price taker_price, Price maker_price) noexcept {
    return taker_side == Side::Buy
               ? taker_price >= maker_price
               : taker_price <= maker_price;
}

// Sentinels used by Market orders so the existing crossing check always
// succeeds without needing a dedicated "no-limit" code path.
constexpr Price kAnyBuyPrice  = std::numeric_limits<Price>::max();
constexpr Price kAnySellPrice = std::numeric_limits<Price>::min();

}  // namespace

class MatchingEngine::Impl {
public:
    explicit Impl(const EngineConfig& cfg)
        : id_map_(cfg.id_map_max_entries),
          pending_stops_idx_(cfg.pending_stops_max_entries),
          order_pool_(cfg.order_pool_capacity),
          level_pool_(cfg.level_pool_capacity) {}
    ~Impl() = default;

    Impl(const Impl&)            = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&)                 = delete;
    Impl& operator=(Impl&&)      = delete;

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

    [[nodiscard]] PoolStats pool_stats() const noexcept;

private:
    using Bids = std::map<Price, PriceLevel*, std::greater<>>;
    using Asks = std::map<Price, PriceLevel*, std::less<>>;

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

    // Pending-stop index entry. We don't store iterators because the two
    // multimap iterator types are spelled differently only by comparator
    // and resolve to the same C++ type — std::variant can't disambiguate.
    // {side, stop_price} + a small equal_range scan on cancel is fine
    // because the number of stops sharing a single stop_price is tiny.
    struct PendingStopHandle {
        Side  side;
        Price stop_price;
    };

    // Order-type dispatch ---------------------------------------------------
    void submit_limit(const NewOrder& order);
    void submit_market(const NewOrder& order);
    void submit_ioc(const NewOrder& order);
    void submit_fok(const NewOrder& order);
    void submit_stop_or_stoplimit(const NewOrder& order);

    // Triggered-stop processing (no Ack — already emitted at original submit).
    void process_triggered(const PendingStopRec& s);

    // Stop-trigger maintenance.
    void check_and_queue_triggered();
    void drain_triggered_queue();

    // Matching core ---------------------------------------------------------
    template <typename Book>
    void match_against(Side taker_side, Price taker_price,
                       Quantity& remaining, OrderId taker_id, Book& opposite);

    [[nodiscard]] Quantity available_qty_at_or_better(Side taker_side,
                                                      Price taker_price) const noexcept;

    void rest_order(Side side, Price price, OrderId id, Quantity qty);

    // Cancellation ----------------------------------------------------------
    bool cancel_resting(OrderId id, bool emit_cancel_ack_event);
    bool cancel_pending_stop(OrderId id, bool emit_cancel_ack_event);

    // Emission --------------------------------------------------------------
    [[nodiscard]] Timestamp now() const noexcept;
    void emit(const Event& e);
    void emit_ack(OrderId id);
    void emit_reject(OrderId id, RejectReason reason);
    void emit_cancel_ack(OrderId id);
    void emit_trade(OrderId maker, OrderId taker, Price p, Quantity q, Side aggressor);
    void emit_book_delta(Side s, Price p, Quantity aggregate);

    // State -----------------------------------------------------------------
    Bids bids_;
    Asks asks_;
    BuyStops  buy_stops_;
    SellStops sell_stops_;

    internal::FlatIdMap<Order*>            id_map_;
    internal::FlatIdMap<PendingStopHandle> pending_stops_idx_;

    SequenceGenerator           seq_;
    EventSink                   sink_;
    std::optional<Price>        last_trade_price_;
    std::deque<PendingStopRec>  triggered_queue_;

    // Running per-symbol stats (PRD §4.5). Updated on every Trade emission.
    Quantity                    total_volume_{0};
    std::uint64_t               total_trade_count_{0};
    internal::Notional          notional_sum_{0};

    // Slab pools (PRD §6.1). Order is aligned to 64B so each resting order
    // sits on its own cache line; PriceLevel uses natural alignment since
    // levels are smaller and accessed less frequently than orders.
    internal::Pool<Order, 64>   order_pool_;
    internal::Pool<PriceLevel>  level_pool_;
};

// ----- Construction / teardown ---------------------------------------------

MatchingEngine::MatchingEngine() : impl_(new Impl(EngineConfig{})) {}

MatchingEngine::MatchingEngine(const EngineConfig& cfg) : impl_(new Impl(cfg)) {}

MatchingEngine::~MatchingEngine() { delete impl_; }

// Impl destructor is defaulted. We don't need to walk the books releasing
// Order / PriceLevel back to their pools — the pool destructors free their
// slab storage in one shot, and both types are trivially destructible.

// ----- Public-facing pimpl forwarders --------------------------------------

void MatchingEngine::set_event_sink(EventSink sink) { impl_->set_event_sink(std::move(sink)); }
void MatchingEngine::submit(const NewOrder& order)    { impl_->submit(order); }
void MatchingEngine::cancel(const CancelRequest& req) { impl_->cancel(req); }
void MatchingEngine::modify(const ModifyRequest& req) { impl_->modify(req); }

std::optional<Price>    MatchingEngine::best_bid() const noexcept { return impl_->best_bid(); }
std::optional<Price>    MatchingEngine::best_ask() const noexcept { return impl_->best_ask(); }
std::optional<Quantity> MatchingEngine::best_bid_qty() const noexcept { return impl_->best_bid_qty(); }
std::optional<Quantity> MatchingEngine::best_ask_qty() const noexcept { return impl_->best_ask_qty(); }
std::optional<Quantity> MatchingEngine::qty_at(Side side, Price price) const noexcept {
    return impl_->qty_at(side, price);
}
std::vector<LevelView> MatchingEngine::depth(Side side, std::size_t max_levels) const {
    return impl_->depth(side, max_levels);
}
std::vector<LevelView> MatchingEngine::full_book(Side side) const {
    return impl_->full_book(side);
}
Stats     MatchingEngine::stats()      const noexcept { return impl_->stats(); }
PoolStats MatchingEngine::pool_stats() const noexcept { return impl_->pool_stats(); }

// ----- Emission helpers -----------------------------------------------------

Timestamp MatchingEngine::Impl::now() const noexcept {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(
               system_clock::now().time_since_epoch()).count();
}

void MatchingEngine::Impl::emit(const Event& e) { if (sink_) sink_(e); }

void MatchingEngine::Impl::emit_ack(OrderId id) {
    emit(Ack{.seq = seq_.next(), .ts = now(), .order_id = id});
}

void MatchingEngine::Impl::emit_reject(OrderId id, RejectReason reason) {
    emit(Reject{.seq = seq_.next(), .ts = now(), .order_id = id, .reason = reason});
}

void MatchingEngine::Impl::emit_cancel_ack(OrderId id) {
    emit(CancelAck{.seq = seq_.next(), .ts = now(), .order_id = id});
}

void MatchingEngine::Impl::emit_trade(OrderId maker, OrderId taker, Price p,
                                      Quantity q, Side aggressor) {
    emit(Trade{
        .seq            = seq_.next(),
        .ts             = now(),
        .maker_order_id = maker,
        .taker_order_id = taker,
        .price          = p,
        .qty            = q,
        .aggressor      = aggressor,
    });
    last_trade_price_ = p;
    total_volume_       += q;
    total_trade_count_  += 1;
    notional_sum_       += internal::notional_of(p, q);
    check_and_queue_triggered();
}

void MatchingEngine::Impl::emit_book_delta(Side s, Price p, Quantity aggregate) {
    emit(BookDelta{
        .seq           = seq_.next(),
        .ts            = now(),
        .side          = s,
        .price         = p,
        .aggregate_qty = aggregate,
    });
}

// ----- Public API -----------------------------------------------------------

void MatchingEngine::Impl::submit(const NewOrder& order) {
    if (auto reject = internal::validate_new(order); reject.has_value()) {
        emit_reject(order.order_id, *reject);
        return;
    }

    // Duplicate-id check applies only to order types that occupy an id slot
    // (resting Limit, pending Stop/StopLimit). Market/IOC/FOK never rest, so
    // their ids are transient.
    const bool needs_dup_check =
        order.type == OrderType::Limit ||
        order.type == OrderType::Stop  ||
        order.type == OrderType::StopLimit;
    if (needs_dup_check &&
        (id_map_.contains(order.order_id) ||
         pending_stops_idx_.contains(order.order_id))) {
        emit_reject(order.order_id, RejectReason::DuplicateOrderId);
        return;
    }

    switch (order.type) {
        case OrderType::Limit:     submit_limit(order);     break;
        case OrderType::Market:    submit_market(order);    break;
        case OrderType::Ioc:       submit_ioc(order);       break;
        case OrderType::Fok:       submit_fok(order);       break;
        case OrderType::Stop:
        case OrderType::StopLimit: submit_stop_or_stoplimit(order); break;
    }

    drain_triggered_queue();
}

void MatchingEngine::Impl::cancel(const CancelRequest& req) {
    if (cancel_resting(req.order_id, /*emit_cancel_ack_event=*/true))      return;
    if (cancel_pending_stop(req.order_id, /*emit_cancel_ack_event=*/true)) return;
    emit_reject(req.order_id, RejectReason::UnknownOrderId);
}

void MatchingEngine::Impl::modify(const ModifyRequest& req) {
    if (auto reject = internal::validate_modify(req); reject.has_value()) {
        emit_reject(req.order_id, *reject);
        return;
    }
    if (pending_stops_idx_.contains(req.order_id)) {
        // v1 doesn't support modifying pending stops.
        emit_reject(req.order_id, RejectReason::Unsupported);
        return;
    }
    Order** const found = id_map_.find(req.order_id);
    if (!found) {
        emit_reject(req.order_id, RejectReason::UnknownOrderId);
        return;
    }

    Order*      const order   = *found;
    PriceLevel* const level   = order->level;
    const Side        side    = level->side;
    const Price       cur_pr  = level->price;
    const Quantity    cur_qty = order->qty_remaining;

    const bool price_changes = req.new_price != cur_pr;
    const bool qty_increases = req.new_qty   >  cur_qty;

    if (!price_changes && !qty_increases) {
        // Pure quantity decrease — preserve time priority.
        const Quantity delta = cur_qty - req.new_qty;
        order->qty_remaining = req.new_qty;
        level->aggregate_qty -= delta;
        emit_book_delta(side, cur_pr, level->aggregate_qty);
        emit_ack(req.order_id);
        return;
    }

    // Lost time priority — cancel + new at the new price.
    cancel_resting(req.order_id, /*emit_cancel_ack_event=*/true);
    submit_limit(NewOrder{
        .order_id    = req.order_id,
        .side        = side,
        .type        = OrderType::Limit,
        .price       = req.new_price,
        .limit_price = 0,
        .qty         = req.new_qty,
    });
    drain_triggered_queue();
}

std::optional<Price> MatchingEngine::Impl::best_bid() const noexcept {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> MatchingEngine::Impl::best_ask() const noexcept {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

std::optional<Quantity>
MatchingEngine::Impl::qty_at(Side side, Price price) const noexcept {
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        if (it == bids_.end()) return std::nullopt;
        return it->second->aggregate_qty;
    }
    auto it = asks_.find(price);
    if (it == asks_.end()) return std::nullopt;
    return it->second->aggregate_qty;
}

std::optional<Quantity> MatchingEngine::Impl::best_bid_qty() const noexcept {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->second->aggregate_qty;
}

std::optional<Quantity> MatchingEngine::Impl::best_ask_qty() const noexcept {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->second->aggregate_qty;
}

std::vector<LevelView>
MatchingEngine::Impl::depth(Side side, std::size_t max_levels) const {
    std::vector<LevelView> out;
    if (max_levels == 0) return out;
    auto take = [&](const auto& book) {
        out.reserve(std::min(max_levels, book.size()));
        std::size_t n = 0;
        for (const auto& kv : book) {
            if (n == max_levels) break;
            out.push_back(LevelView{
                .price         = kv.first,
                .aggregate_qty = kv.second->aggregate_qty,
            });
            ++n;
        }
    };
    if (side == Side::Buy) take(bids_);
    else                   take(asks_);
    return out;
}

std::vector<LevelView> MatchingEngine::Impl::full_book(Side side) const {
    return depth(side, std::numeric_limits<std::size_t>::max());
}

Stats MatchingEngine::Impl::stats() const noexcept {
    Stats s;
    s.total_volume      = total_volume_;
    s.total_trade_count = total_trade_count_;
    s.last_trade_price  = last_trade_price_;
    if (total_volume_ > 0) {
        s.vwap = internal::to_double(notional_sum_)
               / static_cast<double>(total_volume_);
    }
    return s;
}

PoolStats MatchingEngine::Impl::pool_stats() const noexcept {
    return PoolStats{
        .order_in_use   = order_pool_.in_use(),
        .order_peak     = order_pool_.peak_in_use(),
        .order_capacity = order_pool_.capacity(),
        .level_in_use   = level_pool_.in_use(),
        .level_peak     = level_pool_.peak_in_use(),
        .level_capacity = level_pool_.capacity(),
    };
}

// ----- Per-order-type handlers ----------------------------------------------

void MatchingEngine::Impl::submit_limit(const NewOrder& order) {
    emit_ack(order.order_id);
    Quantity remaining = order.qty;

    if (order.side == Side::Buy) {
        match_against(Side::Buy, order.price, remaining, order.order_id, asks_);
    } else {
        match_against(Side::Sell, order.price, remaining, order.order_id, bids_);
    }

    if (remaining > 0) {
        rest_order(order.side, order.price, order.order_id, remaining);
    }
}

void MatchingEngine::Impl::submit_market(const NewOrder& order) {
    const bool any_opposing =
        order.side == Side::Buy ? !asks_.empty() : !bids_.empty();
    if (!any_opposing) {
        emit_reject(order.order_id, RejectReason::MarketNoLiquidity);
        return;
    }
    emit_ack(order.order_id);
    Quantity remaining = order.qty;
    if (order.side == Side::Buy) {
        match_against(Side::Buy, kAnyBuyPrice, remaining, order.order_id, asks_);
    } else {
        match_against(Side::Sell, kAnySellPrice, remaining, order.order_id, bids_);
    }
    if (remaining > 0) emit_cancel_ack(order.order_id);
}

void MatchingEngine::Impl::submit_ioc(const NewOrder& order) {
    emit_ack(order.order_id);
    Quantity remaining = order.qty;
    if (order.side == Side::Buy) {
        match_against(Side::Buy, order.price, remaining, order.order_id, asks_);
    } else {
        match_against(Side::Sell, order.price, remaining, order.order_id, bids_);
    }
    if (remaining > 0) emit_cancel_ack(order.order_id);
}

void MatchingEngine::Impl::submit_fok(const NewOrder& order) {
    const Quantity available =
        available_qty_at_or_better(order.side, order.price);
    if (available < order.qty) {
        emit_reject(order.order_id, RejectReason::FokInsufficientQty);
        return;
    }
    emit_ack(order.order_id);
    Quantity remaining = order.qty;
    if (order.side == Side::Buy) {
        match_against(Side::Buy, order.price, remaining, order.order_id, asks_);
    } else {
        match_against(Side::Sell, order.price, remaining, order.order_id, bids_);
    }
    // Pre-check guarantees full fill in a single-threaded engine.
}

void MatchingEngine::Impl::submit_stop_or_stoplimit(const NewOrder& order) {
    emit_ack(order.order_id);
    const PendingStopRec rec{
        .id          = order.order_id,
        .side        = order.side,
        .type        = order.type,
        .stop_price  = order.price,
        .limit_price = order.type == OrderType::StopLimit ? order.limit_price : 0,
        .qty         = order.qty,
    };
    if (order.side == Side::Buy) {
        buy_stops_.emplace(rec.stop_price, rec);
    } else {
        sell_stops_.emplace(rec.stop_price, rec);
    }
    pending_stops_idx_.insert(
        order.order_id,
        PendingStopHandle{.side = order.side, .stop_price = order.price});
    // Newly-added stop might already be eligible at last_trade_price_.
    check_and_queue_triggered();
}

// ----- Triggered-stop processing -------------------------------------------

void MatchingEngine::Impl::process_triggered(const PendingStopRec& s) {
    Quantity remaining = s.qty;
    if (s.type == OrderType::Stop) {
        // Becomes Market — match any price, no Ack (already emitted).
        if (s.side == Side::Buy) {
            match_against(Side::Buy, kAnyBuyPrice, remaining, s.id, asks_);
        } else {
            match_against(Side::Sell, kAnySellPrice, remaining, s.id, bids_);
        }
        if (remaining > 0) emit_cancel_ack(s.id);
    } else {
        // StopLimit — becomes Limit at s.limit_price.
        if (s.side == Side::Buy) {
            match_against(Side::Buy, s.limit_price, remaining, s.id, asks_);
        } else {
            match_against(Side::Sell, s.limit_price, remaining, s.id, bids_);
        }
        if (remaining > 0) {
            rest_order(s.side, s.limit_price, s.id, remaining);
        }
    }
}

void MatchingEngine::Impl::check_and_queue_triggered() {
    if (!last_trade_price_) return;
    const Price p = *last_trade_price_;
    while (!buy_stops_.empty() && buy_stops_.begin()->first <= p) {
        auto it = buy_stops_.begin();
        triggered_queue_.push_back(it->second);
        pending_stops_idx_.erase(it->second.id);
        buy_stops_.erase(it);
    }
    while (!sell_stops_.empty() && sell_stops_.begin()->first >= p) {
        auto it = sell_stops_.begin();
        triggered_queue_.push_back(it->second);
        pending_stops_idx_.erase(it->second.id);
        sell_stops_.erase(it);
    }
}

void MatchingEngine::Impl::drain_triggered_queue() {
    while (!triggered_queue_.empty()) {
        const PendingStopRec s = triggered_queue_.front();
        triggered_queue_.pop_front();
        process_triggered(s);
    }
}

// ----- Matching core --------------------------------------------------------

template <typename Book>
void MatchingEngine::Impl::match_against(Side taker_side, Price taker_price,
                                         Quantity& remaining, OrderId taker_id,
                                         Book& opposite) {
    while (remaining > 0 && !opposite.empty()) {
        auto level_it = opposite.begin();
        PriceLevel* const level = level_it->second;
        const Price level_price = level->price;
        if (!crosses(taker_side, taker_price, level_price)) break;

        while (remaining > 0 && !level->empty()) {
            Order* const maker = level->head;
            const Quantity fill_qty =
                remaining < maker->qty_remaining ? remaining : maker->qty_remaining;
            emit_trade(maker->id, taker_id, level_price, fill_qty, taker_side);

            Order* popped = nullptr;
            level->consume_head(fill_qty, popped);
            remaining -= fill_qty;
            if (popped) {
                id_map_.erase(popped->id);
                order_pool_.release(popped);
            }
        }

        emit_book_delta(orderbook::opposite(taker_side), level_price,
                        level->aggregate_qty);
        if (level->empty()) {
            level_pool_.release(level);
            opposite.erase(level_it);
        }
    }
}

Quantity MatchingEngine::Impl::available_qty_at_or_better(
    Side taker_side, Price taker_price) const noexcept {
    Quantity total = 0;
    if (taker_side == Side::Buy) {
        for (const auto& kv : asks_) {
            if (!crosses(Side::Buy, taker_price, kv.first)) break;
            total += kv.second->aggregate_qty;
        }
    } else {
        for (const auto& kv : bids_) {
            if (!crosses(Side::Sell, taker_price, kv.first)) break;
            total += kv.second->aggregate_qty;
        }
    }
    return total;
}

void MatchingEngine::Impl::rest_order(Side side, Price price, OrderId id,
                                      Quantity qty) {
    auto acquire_level = [&]() {
        PriceLevel* lvl = level_pool_.acquire();
        lvl->price = price;
        lvl->side  = side;
        return lvl;
    };

    PriceLevel* level = nullptr;
    if (side == Side::Buy) {
        auto [it, inserted] = bids_.try_emplace(price, nullptr);
        if (inserted) it->second = acquire_level();
        level = it->second;
    } else {
        auto [it, inserted] = asks_.try_emplace(price, nullptr);
        if (inserted) it->second = acquire_level();
        level = it->second;
    }

    Order* o = order_pool_.acquire();
    o->id            = id;
    o->seq           = seq_.peek();
    o->price         = price;
    o->qty_remaining = qty;
    o->side          = side;
    o->type          = OrderType::Limit;
    o->flags         = 0;
    level->push_back(o);

    id_map_.insert(id, o);
    emit_book_delta(side, price, level->aggregate_qty);
}

// ----- Cancellation --------------------------------------------------------

bool MatchingEngine::Impl::cancel_resting(OrderId id,
                                          bool emit_cancel_ack_event) {
    Order** const found = id_map_.find(id);
    if (!found) return false;

    Order*      const order = *found;
    PriceLevel* const level = order->level;
    const Side        side  = level->side;
    const Price       price = level->price;

    level->unlink(order);
    id_map_.erase(id);
    order_pool_.release(order);

    emit_book_delta(side, price, level->aggregate_qty);

    if (level->empty()) {
        if (side == Side::Buy) bids_.erase(price);
        else                   asks_.erase(price);
        level_pool_.release(level);
    }

    if (emit_cancel_ack_event) emit_cancel_ack(id);
    return true;
}

bool MatchingEngine::Impl::cancel_pending_stop(OrderId id,
                                                bool emit_cancel_ack_event) {
    PendingStopHandle* const found = pending_stops_idx_.find(id);
    if (!found) return false;
    const PendingStopHandle h = *found;

    auto erase_from = [&](auto& book) {
        auto range = book.equal_range(h.stop_price);
        for (auto i = range.first; i != range.second; ++i) {
            if (i->second.id == id) { book.erase(i); return; }
        }
    };
    if (h.side == Side::Buy) erase_from(buy_stops_);
    else                     erase_from(sell_stops_);
    pending_stops_idx_.erase(id);

    if (emit_cancel_ack_event) emit_cancel_ack(id);
    return true;
}

}  // namespace orderbook
