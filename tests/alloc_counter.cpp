#include "alloc_counter.hpp"

#include <atomic>
#include <cstdlib>
#include <new>

// Override the global new/delete forms for the entire test binary. The
// overrides delegate to std::malloc/std::free unconditionally and bump the
// counter only when counting is enabled, so the overhead off the hot path
// is one relaxed atomic load plus a branch.
//
// We override the common signatures (plain + sized + aligned, single + array)
// because the engine's slab pool uses aligned operator new in its constructor
// and STL containers (id_map_, etc.) use the plain forms.

namespace {

std::atomic<bool>        g_counting{false};
std::atomic<std::size_t> g_count{0};

inline void note_alloc() noexcept {
    if (g_counting.load(std::memory_order_relaxed)) {
        g_count.fetch_add(1, std::memory_order_relaxed);
    }
}

}  // namespace

// ----- plain ---------------------------------------------------------------

void* operator new(std::size_t n) {
    note_alloc();
    if (auto* p = std::malloc(n == 0 ? 1 : n)) return p;
    throw std::bad_alloc{};
}

void* operator new[](std::size_t n) {
    note_alloc();
    if (auto* p = std::malloc(n == 0 ? 1 : n)) return p;
    throw std::bad_alloc{};
}

void operator delete(void* p) noexcept                  { std::free(p); }
void operator delete[](void* p) noexcept                { std::free(p); }
void operator delete(void* p, std::size_t) noexcept     { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept   { std::free(p); }

// ----- aligned (C++17) -----------------------------------------------------

void* operator new(std::size_t n, std::align_val_t a) {
    note_alloc();
    void* p = nullptr;
    const std::size_t align = static_cast<std::size_t>(a);
    const std::size_t size  = (n + align - 1) & ~(align - 1);  // round up
    if (::posix_memalign(&p, align, size == 0 ? align : size) != 0) {
        throw std::bad_alloc{};
    }
    return p;
}

void* operator new[](std::size_t n, std::align_val_t a) {
    return operator new(n, a);
}

void operator delete(void* p, std::align_val_t) noexcept                 { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept               { std::free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept    { std::free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept  { std::free(p); }

// ----- public counter API --------------------------------------------------

namespace orderbook::testing {

void enable_alloc_counter() noexcept {
    g_counting.store(true, std::memory_order_relaxed);
}
void disable_alloc_counter() noexcept {
    g_counting.store(false, std::memory_order_relaxed);
}
void reset_alloc_counter() noexcept {
    g_count.store(0, std::memory_order_relaxed);
}
std::size_t alloc_count() noexcept {
    return g_count.load(std::memory_order_relaxed);
}

}  // namespace orderbook::testing
