#pragma once

#include <cstdint>
#include <variant>

#include "orderbook/types.hpp"

namespace orderbook {

enum class RejectReason : std::uint8_t {
    InvalidPrice         = 0,
    InvalidQuantity      = 1,
    UnknownOrderId       = 2,
    DuplicateOrderId     = 3,
    FokInsufficientQty   = 4,
    MarketNoLiquidity    = 5,
    Unsupported          = 255,
};

struct Ack {
    Sequence  seq;
    Timestamp ts;
    OrderId   order_id;
};

struct Reject {
    Sequence     seq;
    Timestamp    ts;
    OrderId      order_id;
    RejectReason reason;
};

struct Trade {
    Sequence  seq;
    Timestamp ts;
    OrderId   maker_order_id;
    OrderId   taker_order_id;
    Price     price;
    Quantity  qty;
    Side      aggressor;
};

struct BookDelta {
    Sequence  seq;
    Timestamp ts;
    Side      side;
    Price     price;
    Quantity  aggregate_qty;  // 0 means level cleared
};

struct CancelAck {
    Sequence  seq;
    Timestamp ts;
    OrderId   order_id;
};

using Event = std::variant<Ack, Reject, Trade, BookDelta, CancelAck>;

}  // namespace orderbook
