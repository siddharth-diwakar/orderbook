#include "internal/reference_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <limits>

#include "internal/stats_accumulator.hpp"
#include "internal/validation.hpp"

namespace orderbook::internal::reference {

namespace {

[[nodiscard]] bool crosses(Side taker_side, Price taker_price, Price maker_price) noexcept {
    return taker_side == Side::Buy
               ? taker_price >= maker_price
               : taker_price <= maker_price;
}

constexpr Price kAnyBuyPrice  = std::numeric_limits<Price>::max();
constexpr Price kAnySellPrice = std::numeric_limits<Price>::min();

}  // namespace

// ----- Emission helpers -----------------------------------------------------

Timestamp ReferenceMatchingEngine::now() const noexcept {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(
               system_clock::now().time_since_epoch()).count();
}

void ReferenceMatchingEngine::emit(const Event& e) {
    if (sink_) sink_(e);
}

void ReferenceMatchingEngine::emit_ack(OrderId id) {
    emit(Ack{.seq = seq_.next(), .ts = now(), .order_id = id});
}

void ReferenceMatchingEngine::emit_reject(OrderId id, RejectReason reason) {
    emit(Reject{.seq = seq_.next(), .ts = now(), .order_id = id, .reason = reason});
}

void ReferenceMatchingEngine::emit_cancel_ack(OrderId id) {
    emit(CancelAck{.seq = seq_.next(), .ts = now(), .order_id = id});
}

void ReferenceMatchingEngine::emit_trade(OrderId maker, OrderId taker, Price p,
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
    total_volume_      += q;
    total_trade_count_ += 1;
    notional_sum_      += notional_of(p, q);
    check_and_queue_triggered();
}

void ReferenceMatchingEngine::emit_book_delta(Side s, Price p, Quantity aggregate) {
    emit(BookDelta{
        .seq           = seq_.next(),
        .ts            = now(),
        .side          = s,
        .price         = p,
        .aggregate_qty = aggregate,
    });
}

Quantity ReferenceMatchingEngine::aggregate_qty(const Level& level) const noexcept {
    Quantity total = 0;
    for (const auto& o : level) total += o.qty_remaining;
    return total;
}

// ----- Public API -----------------------------------------------------------

void ReferenceMatchingEngine::submit(const NewOrder& order) {
    if (auto reject = validate_new(order); reject.has_value()) {
        emit_reject(order.order_id, *reject);
        return;
    }
    const bool needs_dup_check =
        order.type == OrderType::Limit ||
        order.type == OrderType::Stop  ||
        order.type == OrderType::StopLimit;
    if (needs_dup_check &&
        (ids_.contains(order.order_id) ||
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

void ReferenceMatchingEngine::cancel(const CancelRequest& req) {
    if (cancel_resting(req.order_id, /*emit_cancel_ack_event=*/true))      return;
    if (cancel_pending_stop(req.order_id, /*emit_cancel_ack_event=*/true)) return;
    emit_reject(req.order_id, RejectReason::UnknownOrderId);
}

void ReferenceMatchingEngine::modify(const ModifyRequest& req) {
    if (auto reject = validate_modify(req); reject.has_value()) {
        emit_reject(req.order_id, *reject);
        return;
    }
    if (pending_stops_idx_.contains(req.order_id)) {
        emit_reject(req.order_id, RejectReason::Unsupported);
        return;
    }
    auto it = ids_.find(req.order_id);
    if (it == ids_.end()) {
        emit_reject(req.order_id, RejectReason::UnknownOrderId);
        return;
    }

    const Locator loc = it->second;

    Quantity current_qty = 0;
    if (loc.side == Side::Buy) {
        for (const auto& o : bids_.at(loc.price)) {
            if (o.id == req.order_id) { current_qty = o.qty_remaining; break; }
        }
    } else {
        for (const auto& o : asks_.at(loc.price)) {
            if (o.id == req.order_id) { current_qty = o.qty_remaining; break; }
        }
    }

    const bool price_changes = req.new_price != loc.price;
    const bool qty_increases = req.new_qty   >  current_qty;

    if (!price_changes && !qty_increases) {
        if (loc.side == Side::Buy) {
            auto& level = bids_.at(loc.price);
            for (auto& o : level) {
                if (o.id == req.order_id) { o.qty_remaining = req.new_qty; break; }
            }
            emit_book_delta(Side::Buy, loc.price, aggregate_qty(level));
        } else {
            auto& level = asks_.at(loc.price);
            for (auto& o : level) {
                if (o.id == req.order_id) { o.qty_remaining = req.new_qty; break; }
            }
            emit_book_delta(Side::Sell, loc.price, aggregate_qty(level));
        }
        emit_ack(req.order_id);
        return;
    }

    const Side side = loc.side;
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

std::optional<Price> ReferenceMatchingEngine::best_bid() const noexcept {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> ReferenceMatchingEngine::best_ask() const noexcept {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

std::optional<Quantity>
ReferenceMatchingEngine::qty_at(Side side, Price price) const noexcept {
    if (side == Side::Buy) {
        auto it = bids_.find(price);
        if (it == bids_.end()) return std::nullopt;
        return aggregate_qty(it->second);
    }
    auto it = asks_.find(price);
    if (it == asks_.end()) return std::nullopt;
    return aggregate_qty(it->second);
}

std::optional<Quantity> ReferenceMatchingEngine::best_bid_qty() const noexcept {
    if (bids_.empty()) return std::nullopt;
    return aggregate_qty(bids_.begin()->second);
}

std::optional<Quantity> ReferenceMatchingEngine::best_ask_qty() const noexcept {
    if (asks_.empty()) return std::nullopt;
    return aggregate_qty(asks_.begin()->second);
}

std::vector<LevelView>
ReferenceMatchingEngine::depth(Side side, std::size_t max_levels) const {
    std::vector<LevelView> out;
    if (max_levels == 0) return out;
    auto take = [&](const auto& book) {
        out.reserve(std::min(max_levels, book.size()));
        std::size_t n = 0;
        for (const auto& kv : book) {
            if (n == max_levels) break;
            out.push_back(LevelView{
                .price         = kv.first,
                .aggregate_qty = aggregate_qty(kv.second),
            });
            ++n;
        }
    };
    if (side == Side::Buy) take(bids_);
    else                   take(asks_);
    return out;
}

std::vector<LevelView> ReferenceMatchingEngine::full_book(Side side) const {
    return depth(side, std::numeric_limits<std::size_t>::max());
}

Stats ReferenceMatchingEngine::stats() const noexcept {
    Stats s;
    s.total_volume      = total_volume_;
    s.total_trade_count = total_trade_count_;
    s.last_trade_price  = last_trade_price_;
    if (total_volume_ > 0) {
        s.vwap = to_double(notional_sum_)
               / static_cast<double>(total_volume_);
    }
    return s;
}

// ----- Per-order-type handlers ----------------------------------------------

void ReferenceMatchingEngine::submit_limit(const NewOrder& order) {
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

void ReferenceMatchingEngine::submit_market(const NewOrder& order) {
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

void ReferenceMatchingEngine::submit_ioc(const NewOrder& order) {
    emit_ack(order.order_id);
    Quantity remaining = order.qty;
    if (order.side == Side::Buy) {
        match_against(Side::Buy, order.price, remaining, order.order_id, asks_);
    } else {
        match_against(Side::Sell, order.price, remaining, order.order_id, bids_);
    }
    if (remaining > 0) emit_cancel_ack(order.order_id);
}

void ReferenceMatchingEngine::submit_fok(const NewOrder& order) {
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
}

void ReferenceMatchingEngine::submit_stop_or_stoplimit(const NewOrder& order) {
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
    pending_stops_idx_.emplace(
        order.order_id,
        PendingStopHandle{.side = order.side, .stop_price = order.price});
    check_and_queue_triggered();
}

// ----- Triggered-stop processing -------------------------------------------

void ReferenceMatchingEngine::process_triggered(const PendingStopRec& s) {
    Quantity remaining = s.qty;
    if (s.type == OrderType::Stop) {
        if (s.side == Side::Buy) {
            match_against(Side::Buy, kAnyBuyPrice, remaining, s.id, asks_);
        } else {
            match_against(Side::Sell, kAnySellPrice, remaining, s.id, bids_);
        }
        if (remaining > 0) emit_cancel_ack(s.id);
    } else {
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

void ReferenceMatchingEngine::check_and_queue_triggered() {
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

void ReferenceMatchingEngine::drain_triggered_queue() {
    while (!triggered_queue_.empty()) {
        const PendingStopRec s = triggered_queue_.front();
        triggered_queue_.pop_front();
        process_triggered(s);
    }
}

// ----- Matching core --------------------------------------------------------

template <typename Book>
void ReferenceMatchingEngine::match_against(Side taker_side, Price taker_price,
                                            Quantity& remaining, OrderId taker_id,
                                            Book& opposite) {
    while (remaining > 0 && !opposite.empty()) {
        auto level_it = opposite.begin();
        const Price level_price = level_it->first;
        if (!crosses(taker_side, taker_price, level_price)) break;

        auto& level = level_it->second;
        while (remaining > 0 && !level.empty()) {
            auto& maker = level.front();
            const Quantity fill_qty = std::min(remaining, maker.qty_remaining);
            emit_trade(maker.id, taker_id, level_price, fill_qty, taker_side);
            maker.qty_remaining -= fill_qty;
            remaining           -= fill_qty;
            if (maker.qty_remaining == 0) {
                ids_.erase(maker.id);
                level.pop_front();
            }
        }

        emit_book_delta(orderbook::opposite(taker_side), level_price,
                        aggregate_qty(level));
        if (level.empty()) {
            opposite.erase(level_it);
        }
    }
}

Quantity ReferenceMatchingEngine::available_qty_at_or_better(
    Side taker_side, Price taker_price) const noexcept {
    Quantity total = 0;
    if (taker_side == Side::Buy) {
        for (const auto& kv : asks_) {
            if (!crosses(Side::Buy, taker_price, kv.first)) break;
            total += aggregate_qty(kv.second);
        }
    } else {
        for (const auto& kv : bids_) {
            if (!crosses(Side::Sell, taker_price, kv.first)) break;
            total += aggregate_qty(kv.second);
        }
    }
    return total;
}

void ReferenceMatchingEngine::rest_order(Side side, Price price, OrderId id,
                                         Quantity qty) {
    const Sequence seq = seq_.peek();
    if (side == Side::Buy) {
        auto& level = bids_[price];
        level.push_back(RestingOrder{.id = id, .seq = seq, .qty_remaining = qty});
        ids_[id] = Locator{.side = Side::Buy, .price = price};
        emit_book_delta(Side::Buy, price, aggregate_qty(level));
    } else {
        auto& level = asks_[price];
        level.push_back(RestingOrder{.id = id, .seq = seq, .qty_remaining = qty});
        ids_[id] = Locator{.side = Side::Sell, .price = price};
        emit_book_delta(Side::Sell, price, aggregate_qty(level));
    }
}

bool ReferenceMatchingEngine::cancel_resting(OrderId id,
                                              bool emit_cancel_ack_event) {
    auto it = ids_.find(id);
    if (it == ids_.end()) return false;

    const Locator loc = it->second;
    ids_.erase(it);

    if (loc.side == Side::Buy) {
        auto level_it = bids_.find(loc.price);
        auto& level = level_it->second;
        level.erase(std::remove_if(level.begin(), level.end(),
                                   [id](const RestingOrder& o) { return o.id == id; }),
                    level.end());
        emit_book_delta(Side::Buy, loc.price, aggregate_qty(level));
        if (level.empty()) bids_.erase(level_it);
    } else {
        auto level_it = asks_.find(loc.price);
        auto& level = level_it->second;
        level.erase(std::remove_if(level.begin(), level.end(),
                                   [id](const RestingOrder& o) { return o.id == id; }),
                    level.end());
        emit_book_delta(Side::Sell, loc.price, aggregate_qty(level));
        if (level.empty()) asks_.erase(level_it);
    }

    if (emit_cancel_ack_event) emit_cancel_ack(id);
    return true;
}

bool ReferenceMatchingEngine::cancel_pending_stop(OrderId id,
                                                   bool emit_cancel_ack_event) {
    auto it = pending_stops_idx_.find(id);
    if (it == pending_stops_idx_.end()) return false;
    const PendingStopHandle h = it->second;

    auto erase_from = [&](auto& book) {
        auto range = book.equal_range(h.stop_price);
        for (auto i = range.first; i != range.second; ++i) {
            if (i->second.id == id) { book.erase(i); return; }
        }
    };
    if (h.side == Side::Buy) erase_from(buy_stops_);
    else                     erase_from(sell_stops_);
    pending_stops_idx_.erase(it);

    if (emit_cancel_ack_event) emit_cancel_ack(id);
    return true;
}

}  // namespace orderbook::internal::reference
