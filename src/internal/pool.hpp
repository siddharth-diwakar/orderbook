#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

// Fixed-capacity slab pool (PRD §5.2 / §6.1).
//
// Each Pool owns a single contiguous, aligned storage array of `capacity`
// slots. Each slot is large enough to hold one `T` AND a free-list index
// (which lives in the slot's storage when the slot is free — the classic
// intrusive freelist trick). On acquire() the head of the freelist is
// popped and the slot is value-constructed in place. On release() the
// slot is destroyed and pushed back onto the freelist.
//
// Invariants:
//   * acquire() does zero heap allocations (the whole pool was allocated
//     once in the constructor).
//   * release() does zero heap allocations.
//   * Order of acquire() values is LIFO — the most recently released slot
//     is the next one returned — which keeps hot slots warm in cache.
//
// Currently `T` must be trivially destructible (Order and PriceLevel both
// satisfy this). Lifting the restriction is straightforward but unnecessary
// for v1: the engine's only pooled types are POD-shaped.

namespace orderbook::internal {

template <typename T, std::size_t Align = alignof(T)>
class Pool {
public:
    static_assert(std::is_trivially_destructible_v<T>,
                  "Pool<T>: T must be trivially destructible for v1");
    static_assert(sizeof(T) >= sizeof(std::size_t),
                  "Pool<T>: T must be at least sizeof(size_t) so the "
                  "free-list index can live in the slot's storage");
    static_assert(Align >= alignof(T), "Align must satisfy alignof(T)");

    static constexpr std::size_t kNil = ~std::size_t{0};

    explicit Pool(std::size_t capacity)
        : storage_(capacity == 0
                       ? nullptr
                       : static_cast<Slot*>(::operator new[](
                             capacity * sizeof(Slot),
                             std::align_val_t{Align}))),
          capacity_(capacity) {
        // Thread the freelist 0 → 1 → 2 → ... → N-1 → kNil so the first
        // acquire() returns slot 0 (locality-friendly for the common
        // ramp-up case).
        for (std::size_t i = 0; i + 1 < capacity_; ++i) {
            write_index(storage_[i], i + 1);
        }
        if (capacity_ > 0) write_index(storage_[capacity_ - 1], kNil);
        free_head_ = capacity_ > 0 ? std::size_t{0} : kNil;
    }

    Pool(const Pool&)            = delete;
    Pool& operator=(const Pool&) = delete;
    Pool(Pool&&)                 = delete;
    Pool& operator=(Pool&&)      = delete;

    ~Pool() {
        // T is required to be trivially destructible, so we don't need
        // to walk live slots calling destructors — just free the storage.
        if (storage_) {
            ::operator delete[](storage_, std::align_val_t{Align});
        }
    }

    [[nodiscard]] T* acquire() {
        if (free_head_ == kNil) throw std::bad_alloc{};
        const std::size_t idx = free_head_;
        free_head_ = read_index(storage_[idx]);
        T* p = std::construct_at(reinterpret_cast<T*>(&storage_[idx]));
        ++in_use_;
        if (in_use_ > peak_in_use_) peak_in_use_ = in_use_;
        return p;
    }

    void release(T* p) noexcept {
        std::destroy_at(p);
        const std::size_t idx = index_of(p);
        write_index(storage_[idx], free_head_);
        free_head_ = idx;
        --in_use_;
    }

    [[nodiscard]] std::size_t capacity()    const noexcept { return capacity_; }
    [[nodiscard]] std::size_t in_use()      const noexcept { return in_use_; }
    [[nodiscard]] std::size_t peak_in_use() const noexcept { return peak_in_use_; }

    [[nodiscard]] bool owns(const T* p) const noexcept {
        if (!p || !storage_) return false;
        const auto* base = reinterpret_cast<const std::byte*>(storage_);
        const auto* q    = reinterpret_cast<const std::byte*>(p);
        return q >= base && q < base + capacity_ * sizeof(Slot);
    }

private:
    struct alignas(Align) Slot {
        std::byte bytes[sizeof(T)];
    };

    static void write_index(Slot& s, std::size_t idx) noexcept {
        std::memcpy(&s.bytes, &idx, sizeof(idx));
    }
    [[nodiscard]] static std::size_t read_index(const Slot& s) noexcept {
        std::size_t idx{};
        std::memcpy(&idx, &s.bytes, sizeof(idx));
        return idx;
    }
    [[nodiscard]] std::size_t index_of(const T* p) const noexcept {
        const auto* q = reinterpret_cast<const Slot*>(p);
        return static_cast<std::size_t>(q - storage_);
    }

    Slot*        storage_;
    std::size_t  capacity_;
    std::size_t  free_head_{kNil};
    std::size_t  in_use_{0};
    std::size_t  peak_in_use_{0};
};

}  // namespace orderbook::internal
