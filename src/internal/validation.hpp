#pragma once

#include <optional>

#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/types.hpp"

namespace orderbook::internal {

// Returns std::nullopt if the message is *structurally* valid — i.e. the
// engine could in principle attempt to process it. State-dependent
// rejections (DuplicateOrderId, UnknownOrderId, FokInsufficientQty,
// MarketNoLiquidity) are decided later inside the engine and are NOT
// this layer's concern.
//
// Convention: for Market orders, price is ignored (it's the "any price"
// case). For Stop / StopLimit, price IS the stop trigger price and must
// be positive. StopLimit additionally requires limit_price > 0.
[[nodiscard]] inline std::optional<RejectReason> validate_new(const NewOrder& o) noexcept {
    if (o.qty == 0) {
        return RejectReason::InvalidQuantity;
    }
    switch (o.type) {
        case OrderType::Market:
            return std::nullopt;
        case OrderType::Limit:
        case OrderType::Ioc:
        case OrderType::Fok:
        case OrderType::Stop:
            if (o.price <= 0) return RejectReason::InvalidPrice;
            return std::nullopt;
        case OrderType::StopLimit:
            if (o.price <= 0 || o.limit_price <= 0) {
                return RejectReason::InvalidPrice;
            }
            return std::nullopt;
    }
    return RejectReason::Unsupported;
}

[[nodiscard]] inline std::optional<RejectReason> validate_modify(const ModifyRequest& r) noexcept {
    if (r.new_qty == 0)   return RejectReason::InvalidQuantity;
    if (r.new_price <= 0) return RejectReason::InvalidPrice;
    return std::nullopt;
}

}  // namespace orderbook::internal
