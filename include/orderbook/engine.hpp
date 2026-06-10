#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <type_traits>
#include <variant>
#include <vector>

#include "orderbook/events.hpp"
#include "orderbook/snapshot.hpp"
#include "orderbook/types.hpp"

namespace orderbook {

struct NewOrder {
    OrderId   order_id;
    Side      side;
    OrderType type;
    Price     price;       // ignored for Market; stop price for Stop / StopLimit
    Price     limit_price; // used only by StopLimit
    Quantity  qty;
};

struct CancelRequest {
    OrderId order_id;
};

struct ModifyRequest {
    OrderId  order_id;
    Price    new_price;
    Quantity new_qty;
};

// EventSink: matching path calls this for every emitted event. Must not
// throw, must not allocate. SPSC ring buffer is the intended production impl.
using EventSink = std::function<void(const Event&)>;

// Capacities for the engine's internal slab pools (PRD §5.2). Sized at
// construction; the engine throws std::bad_alloc if either pool is
// exhausted. Defaults are large enough to absorb realistic workloads
// without being wasteful in typical use.
struct EngineConfig {
    std::size_t order_pool_capacity{65'536};
    std::size_t level_pool_capacity{4'096};
    // FlatIdMap rounds these up internally to the next power of two and
    // applies a 50% load-factor headroom — see flat_id_map.hpp. Sizes given
    // here are upper bounds on the number of live entries.
    std::size_t id_map_max_entries{65'536};
    std::size_t pending_stops_max_entries{1'024};
};

// Read-only view of the engine's pool state. Useful for tests and operational
// monitoring (capacity headroom, peak working-set).
struct PoolStats {
    std::size_t order_in_use{0};
    std::size_t order_peak{0};
    std::size_t order_capacity{0};
    std::size_t level_in_use{0};
    std::size_t level_peak{0};
    std::size_t level_capacity{0};
};

// Tagged union over every input message the engine accepts. The CSV and
// binary I/O layers produce these; tests and the CLI driver consume them
// via apply() below.
using InputMessage = std::variant<NewOrder, CancelRequest, ModifyRequest>;

// Dispatch an InputMessage to the engine's matching method. Templated so it
// works equally well against MatchingEngine and the differential-test oracle.
// Named `dispatch` rather than `apply` to avoid an ADL collision with
// std::apply when the second argument is std::variant<...> (a real footgun
// for callers, since std::apply's signature is too generic to lose to ours
// under partial ordering when the variant is bound by non-const lvalue).
template <typename Engine>
inline void dispatch(Engine& eng, const InputMessage& m) {
    std::visit([&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, NewOrder>)            eng.submit(v);
        else if constexpr (std::is_same_v<T, CancelRequest>)  eng.cancel(v);
        else if constexpr (std::is_same_v<T, ModifyRequest>)  eng.modify(v);
    }, m);
}

// Single-symbol matching engine. v1 is single-writer; concurrency is
// the caller's responsibility (see PRD §5.3).
class MatchingEngine {
public:
    MatchingEngine();
    explicit MatchingEngine(const EngineConfig& cfg);
    ~MatchingEngine();

    MatchingEngine(const MatchingEngine&)            = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;
    MatchingEngine(MatchingEngine&&)                 = delete;
    MatchingEngine& operator=(MatchingEngine&&)      = delete;

    void set_event_sink(EventSink sink);

    void submit(const NewOrder& order);
    void cancel(const CancelRequest& req);
    void modify(const ModifyRequest& req);

    // Snapshot queries (PRD §4.5).
    [[nodiscard]] std::optional<Price>    best_bid() const noexcept;
    [[nodiscard]] std::optional<Price>    best_ask() const noexcept;
    [[nodiscard]] std::optional<Quantity> best_bid_qty() const noexcept;
    [[nodiscard]] std::optional<Quantity> best_ask_qty() const noexcept;
    [[nodiscard]] std::optional<Quantity> qty_at(Side side, Price price) const noexcept;

    // L2 depth, best-first. Empty vector if the side is empty. `max_levels`
    // == 0 returns an empty vector. The full book is depth(side, SIZE_MAX).
    [[nodiscard]] std::vector<LevelView> depth(Side side, std::size_t max_levels) const;
    [[nodiscard]] std::vector<LevelView> full_book(Side side) const;

    [[nodiscard]] Stats stats() const noexcept;

    [[nodiscard]] PoolStats pool_stats() const noexcept;

private:
    class Impl;
    Impl* impl_;
};

}  // namespace orderbook
