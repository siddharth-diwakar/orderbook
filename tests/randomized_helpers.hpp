#pragma once

#include <cstddef>
#include <type_traits>
#include <variant>

#include <rapidcheck.h>

#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/types.hpp"

namespace orderbook::testing {

// Test alias for the public InputMessage type. Kept as a typedef so existing
// test code reads naturally; the dispatch helper now lives in engine.hpp.
using Message = orderbook::InputMessage;
using orderbook::dispatch;

// Compare events ignoring `ts` (system clock can drift between calls; we
// don't care for correctness, only for ordering and content).
inline bool same_event_modulo_ts(const Event& a, const Event& b) {
    if (a.index() != b.index()) return false;
    return std::visit([&](const auto& av) -> bool {
        using T = std::decay_t<decltype(av)>;
        const auto& bv = std::get<T>(b);
        if constexpr (std::is_same_v<T, Ack>) {
            return av.seq == bv.seq && av.order_id == bv.order_id;
        } else if constexpr (std::is_same_v<T, Reject>) {
            return av.seq == bv.seq && av.order_id == bv.order_id
                && av.reason == bv.reason;
        } else if constexpr (std::is_same_v<T, Trade>) {
            return av.seq == bv.seq
                && av.maker_order_id == bv.maker_order_id
                && av.taker_order_id == bv.taker_order_id
                && av.price == bv.price && av.qty == bv.qty
                && av.aggressor == bv.aggressor;
        } else if constexpr (std::is_same_v<T, BookDelta>) {
            return av.seq == bv.seq && av.side == bv.side
                && av.price == bv.price
                && av.aggregate_qty == bv.aggregate_qty;
        } else if constexpr (std::is_same_v<T, CancelAck>) {
            return av.seq == bv.seq && av.order_id == bv.order_id;
        }
    }, a);
}

// ---------------------------------------------------------------------------
// rapidcheck generators
//
// Design notes:
//   * Small ID pool (1..30) so cancels and modifies have a meaningful chance
//     of hitting a live order — otherwise nearly every cancel becomes a
//     UnknownOrderId reject and we never exercise the real cancel path.
//   * Tight price band (80..120) so crosses happen often. Crossing is where
//     the interesting matching code lives.
//   * Only Limit order types. Other types are Chunk 6.
// ---------------------------------------------------------------------------

inline rc::Gen<NewOrder> gen_new_order() {
    return rc::gen::map(
        rc::gen::tuple(
            rc::gen::cast<OrderId>(rc::gen::inRange<int>(1, 31)),
            rc::gen::element(Side::Buy, Side::Sell),
            // OrderType distribution: heavy on Limit since it produces the
            // book state the other types interact with. Stop / StopLimit
            // need a non-empty book and at least one prior trade to fire,
            // so they're rarer.
            rc::gen::element(
                OrderType::Limit, OrderType::Limit, OrderType::Limit,
                OrderType::Limit, OrderType::Limit,
                OrderType::Market, OrderType::Ioc, OrderType::Fok,
                OrderType::Stop,  OrderType::StopLimit),
            rc::gen::cast<Price>(rc::gen::inRange<int>(80, 121)),
            rc::gen::cast<Price>(rc::gen::inRange<int>(80, 121)),
            rc::gen::cast<Quantity>(rc::gen::inRange<int>(1, 21))),
        [](auto t) {
            return NewOrder{
                .order_id    = std::get<0>(t),
                .side        = std::get<1>(t),
                .type        = std::get<2>(t),
                .price       = std::get<3>(t),
                .limit_price = std::get<4>(t),
                .qty         = std::get<5>(t),
            };
        });
}

inline rc::Gen<CancelRequest> gen_cancel() {
    return rc::gen::map(
        rc::gen::cast<OrderId>(rc::gen::inRange<int>(1, 31)),
        [](OrderId id) { return CancelRequest{.order_id = id}; });
}

inline rc::Gen<ModifyRequest> gen_modify() {
    return rc::gen::map(
        rc::gen::tuple(
            rc::gen::cast<OrderId>(rc::gen::inRange<int>(1, 31)),
            rc::gen::cast<Price>(rc::gen::inRange<int>(80, 121)),
            rc::gen::cast<Quantity>(rc::gen::inRange<int>(1, 21))),
        [](auto t) {
            return ModifyRequest{
                .order_id  = std::get<0>(t),
                .new_price = std::get<1>(t),
                .new_qty   = std::get<2>(t),
            };
        });
}

inline rc::Gen<Message> gen_message() {
    return rc::gen::oneOf(
        rc::gen::cast<Message>(gen_new_order()),
        rc::gen::cast<Message>(gen_cancel()),
        rc::gen::cast<Message>(gen_modify()));
}

inline rc::Gen<std::vector<Message>> gen_stream() {
    return rc::gen::container<std::vector<Message>>(gen_message());
}

}  // namespace orderbook::testing
