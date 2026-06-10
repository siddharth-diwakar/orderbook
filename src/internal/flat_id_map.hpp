#pragma once

#include <bit>
#include <cstdint>
#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

#include "orderbook/types.hpp"

// Open-addressed flat hash map keyed on OrderId — PRD §6.1.
//
// Why hand-rolled instead of std::unordered_map or absl::flat_hash_map:
//   * Zero heap allocations on the hot path (PRD §5.2 / §7). The map's
//     entire storage is allocated once in the constructor; insert / find /
//     erase never touch the allocator.
//   * Cache-friendly linear probing — each slot is a single (id, value)
//     pair, no node indirection.
//   * Predictable, audited hash function: splitmix64. Eliminates the
//     "adversarial-keys-degrade-the-map" risk PRD §11.1 R2 calls out for
//     library hash maps where the mixer is not in our control.
//
// Capacity is fixed at construction and is rounded up to the next power of
// two so the index reduction is `hash & (cap-1)` rather than a `%`. The
// caller is responsible for sizing the map; the engine wires this through
// EngineConfig.
//
// Deletion uses Knuth-style backshift: when a slot is freed, slots after
// it are shifted back if and only if that preserves their reachability
// from their home position. This keeps probe sequences short forever —
// no tombstone accumulation, no periodic rehash needed.
//
// Reserved OrderId values: the two highest possible OrderId values
// (UINT64_MAX and UINT64_MAX - 1) are reserved as the empty and "in-use"
// sentinels. Users may not insert them; the engine never produces them.

namespace orderbook::internal {

template <typename Value>
class FlatIdMap {
public:
    static constexpr OrderId kEmpty = static_cast<OrderId>(-1);

    explicit FlatIdMap(std::size_t max_entries) {
        // Round capacity up to a power of two and apply a load-factor headroom
        // so that probe sequences stay short. Aim for ~50% max occupancy.
        std::size_t cap = 1;
        while (cap < max_entries * 2) cap <<= 1;
        capacity_ = cap;
        mask_     = cap - 1;
        slots_    = static_cast<Slot*>(
            ::operator new[](cap * sizeof(Slot), std::align_val_t{alignof(Slot)}));
        for (std::size_t i = 0; i < cap; ++i) {
            slots_[i].id = kEmpty;
        }
    }

    FlatIdMap(const FlatIdMap&)            = delete;
    FlatIdMap& operator=(const FlatIdMap&) = delete;
    FlatIdMap(FlatIdMap&&)                 = delete;
    FlatIdMap& operator=(FlatIdMap&&)      = delete;

    ~FlatIdMap() {
        if (slots_) {
            ::operator delete[](slots_, std::align_val_t{alignof(Slot)});
        }
    }

    // Insert a fresh (id, value). Throws std::bad_alloc if the map has no
    // room. Behavior is undefined if `id` already exists — the engine does
    // duplicate-id checking upstream and so never calls this on a live id.
    void insert(OrderId id, Value value) {
        if (size_ >= capacity_) throw std::bad_alloc{};
        std::size_t pos = home(id);
        while (slots_[pos].id != kEmpty) {
            pos = (pos + 1) & mask_;
        }
        slots_[pos].id    = id;
        slots_[pos].value = value;
        ++size_;
    }

    [[nodiscard]] Value* find(OrderId id) noexcept {
        return const_cast<Value*>(static_cast<const FlatIdMap*>(this)->find(id));
    }

    [[nodiscard]] const Value* find(OrderId id) const noexcept {
        std::size_t pos = home(id);
        while (true) {
            const auto sid = slots_[pos].id;
            if (sid == kEmpty) return nullptr;
            if (sid == id)     return &slots_[pos].value;
            pos = (pos + 1) & mask_;
        }
    }

    [[nodiscard]] bool contains(OrderId id) const noexcept {
        return find(id) != nullptr;
    }

    // Removes `id` if present. Backshifts later slots so probe chains stay
    // tight (no tombstones).
    bool erase(OrderId id) noexcept {
        std::size_t i = home(id);
        while (true) {
            const auto sid = slots_[i].id;
            if (sid == kEmpty) return false;
            if (sid == id)     break;
            i = (i + 1) & mask_;
        }
        // i now points to the slot we're removing. Walk j forward looking
        // for entries that need to be shifted back to maintain
        // reachability of their home positions.
        std::size_t j = i;
        while (true) {
            j = (j + 1) & mask_;
            const auto jid = slots_[j].id;
            if (jid == kEmpty) break;
            const std::size_t k   = home(jid);
            const std::size_t d_i = (i - k) & mask_;
            const std::size_t d_j = (j - k) & mask_;
            if (d_i < d_j) {
                slots_[i] = slots_[j];
                i = j;
            }
        }
        slots_[i].id = kEmpty;
        --size_;
        return true;
    }

    [[nodiscard]] std::size_t size()     const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

private:
    struct Slot {
        OrderId id;     // kEmpty when free
        Value   value;
    };

    // splitmix64 — a fast, well-distributed integer mixer that gives us a
    // predictable hash across platforms. Critical for differential testing
    // since the engine relies on deterministic ordering.
    static constexpr std::uint64_t mix(std::uint64_t x) noexcept {
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return x;
    }

    [[nodiscard]] std::size_t home(OrderId id) const noexcept {
        return static_cast<std::size_t>(mix(id)) & mask_;
    }

    Slot*       slots_{nullptr};
    std::size_t capacity_{0};
    std::size_t mask_{0};
    std::size_t size_{0};
};

}  // namespace orderbook::internal
