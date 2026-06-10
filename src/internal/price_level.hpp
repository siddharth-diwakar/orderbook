#pragma once

#include "internal/order.hpp"
#include "orderbook/types.hpp"

namespace orderbook::internal {

// A single price level — owns a FIFO of resting Orders linked via the
// Order::prev / Order::next intrusive list pointers. The aggregate qty
// is kept in sync as orders are pushed, consumed, or unlinked, so the
// engine can emit BookDelta values in O(1) instead of summing the list.
//
// The level carries its Side so the engine can emit BookDelta without
// re-deriving which book the level was found in.
struct PriceLevel {
    Price    price{0};
    Side     side{Side::Buy};
    Quantity aggregate_qty{0};
    Order*   head{nullptr};   // FIFO front — next to match
    Order*   tail{nullptr};   // FIFO back  — append point

    [[nodiscard]] bool empty() const noexcept { return head == nullptr; }

    void push_back(Order* o) noexcept {
        o->prev  = tail;
        o->next  = nullptr;
        o->level = this;
        if (tail) tail->next = o;
        else      head       = o;
        tail = o;
        aggregate_qty += o->qty_remaining;
    }

    // Remove an arbitrary order — used by cancel and by modify's cancel+new
    // path. Decrements aggregate_qty by the order's remaining qty.
    void unlink(Order* o) noexcept {
        if (o->prev) o->prev->next = o->next;
        else         head          = o->next;
        if (o->next) o->next->prev = o->prev;
        else         tail          = o->prev;
        aggregate_qty -= o->qty_remaining;
        o->prev  = nullptr;
        o->next  = nullptr;
        o->level = nullptr;
    }

    // Apply a fill against the current head. Decrements both the head's
    // remaining qty and the level's aggregate by fill_qty. If the head is
    // now empty, pops it from the list and returns it via out-param so the
    // caller can free it; otherwise sets out=nullptr.
    void consume_head(Quantity fill_qty, Order*& popped_out) noexcept {
        head->qty_remaining -= fill_qty;
        aggregate_qty       -= fill_qty;
        if (head->qty_remaining == 0) {
            Order* o = head;
            head = o->next;
            if (head) head->prev = nullptr;
            else      tail       = nullptr;
            o->prev  = nullptr;
            o->next  = nullptr;
            o->level = nullptr;
            popped_out = o;
        } else {
            popped_out = nullptr;
        }
    }
};

}  // namespace orderbook::internal
