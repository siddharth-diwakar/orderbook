# Product Requirements Document: Limit Order Book & Matching Engine

**Status:** Draft v1.0
**Owner:** Siddharth Diwakar
**Last updated:** 2026-06-06
**Target language/standard:** C++20 (C++23 where compiler-supported)

---

## 1. Summary

A from-scratch, single-binary limit order book (LOB) and matching engine implementing strict price-time priority, designed to demonstrate exchange-grade performance on commodity x86 hardware. The system ingests a stream of order messages (new / cancel / modify), maintains a consistent two-sided book per symbol, and emits a deterministic stream of match events.

Performance targets are **≥1,000,000 orders/second sustained on a single core** with **p50 < 1µs** and **p99 < 5µs** for add/cancel operations.

The deliverable is a C++ library plus a CLI driver, a benchmark harness, and a test suite. Optional Python bindings (pybind11) are provided for analysis and integration.

---

## 2. Goals & Non-Goals

### 2.1 Goals

- **G1.** Correctness: bit-identical, deterministic output for any given input sequence; never produce a crossed or locked book; preserve strict price-time priority within each price level.
- **G2.** Performance: meet the throughput and latency targets in Section 7 on a single modern x86 core, with reproducible benchmarks.
- **G3.** Robustness: pass adversarial and randomized property-based tests; handle a full day of replayed real-market data (Nasdaq ITCH) without crashes or invariant violations.
- **G4.** Clarity: code, architecture, and trade-offs documented well enough for a quant-dev reviewer to evaluate design choices from the README alone.
- **G5.** Extensibility: clean seams for future feed-handler, risk-check, and multi-symbol sharding work without rewriting the core.

### 2.2 Non-Goals

- **NG1.** Network protocol layer (FIX, ITCH, OUCH parsing/encoding) — handled by a separate feed-handler if extended.
- **NG2.** Multi-venue or smart order routing.
- **NG3.** Pre-trade risk checks or compliance (a hook point will exist; the implementation will not).
- **NG4.** Persistence, journaling, or crash recovery (in-memory only for v1).
- **NG5.** Cross-symbol or cross-asset matching (e.g., spread orders, basket trades).
- **NG6.** Distributed operation across multiple machines.

---

## 3. Users & Use Cases

This is a portfolio / learning project, not a product with external users. The "users" are:

| User | Use Case |
|------|----------|
| **Project author** | Demonstrate systems-level C++ and low-latency design competence for quant-dev / HFT-adjacent hiring. |
| **Technical reviewer** | Read the code and benchmarks to evaluate design quality and performance honesty. |
| **Researcher / future self** | Drive the engine with replayed market data to study microstructure or test downstream tooling. |

---

## 4. Functional Requirements

### 4.1 Order Types

| Type | Behavior |
|------|----------|
| **Limit** | Rest on the book at the specified price if not immediately marketable; otherwise match and rest the remainder. |
| **Market** | Match against the opposing side at successive price levels until filled; reject the unfilled remainder (no resting). |
| **Immediate-or-Cancel (IOC)** | Match what is immediately available at the limit price or better; cancel any unfilled remainder. |
| **Fill-or-Kill (FOK)** | Fill the entire quantity at the limit price or better in a single atomic action, or reject the entire order without partial fills. |
| **Stop** | Triggered when last-trade price reaches the stop price; becomes a market order on trigger. |
| **Stop-Limit** | Triggered like Stop; becomes a limit order at the configured limit price on trigger. |

### 4.2 Operations

- **NEW**: insert a new order with a client-assigned (or engine-assigned) order ID.
- **CANCEL**: remove a resting order by ID in O(1) given the ID.
- **MODIFY**: change price and/or quantity. A price change OR a quantity increase loses time priority (cancel + new). A quantity decrease preserves time priority.

### 4.3 Matching

- Strict **price-time priority** (FIFO within each price level).
- A taker order walks opposing price levels from best to worst until filled, IOC-cancelled, or exhausted.
- Self-trade prevention (STP) is **out of scope for v1** but the matching path must expose a hook where it can be inserted without refactoring the core data structures.

### 4.4 Event Emission

For every input message, the engine emits one or more of:

- **ACK** — order accepted, with engine-assigned timestamp and sequence number.
- **REJECT** — with a reason code (invalid price, unknown order ID, FOK insufficient liquidity, etc.).
- **TRADE** — one per fill, with maker order ID, taker order ID, price, quantity, and aggressor side.
- **BOOK_DELTA** — incremental level update (price, side, new aggregate qty) for any level whose state changed.
- **CANCEL_ACK** — for successful cancels.

All events are stamped with a monotonically increasing engine sequence number.

### 4.5 State Queries

- **Top-of-book** (best bid, best ask, sizes) — O(1).
- **L2 depth snapshot** to N levels per side — O(N).
- **Full book snapshot** — O(total levels).
- **Per-symbol statistics**: total volume, total trade count, last trade price, VWAP since open.

---

## 5. Non-Functional Requirements

### 5.1 Determinism

- Identical input sequence MUST produce a bit-identical output event stream.
- No reliance on wall-clock time, RNG without a seeded source, or thread scheduling for ordering decisions on the matching path.
- Replay testing is the primary correctness signal — see Section 8.

### 5.2 Memory

- Zero heap allocations on the hot path (new order / cancel / modify) after warmup.
- Bounded working-set: order pool and price-level pool sized at startup or grown only via explicit, off-hot-path expansion.
- Cache-line awareness: hot fields of the `Order` and `PriceLevel` structs fit within a single 64-byte cache line where feasible.

### 5.3 Concurrency

- v1 ships with **single-writer per symbol** on the matching path; no locks in steady state.
- Feed-in queue is a single-producer / single-consumer ring buffer (SPSC) between the input thread and the matching thread.
- Multi-symbol parallelism (stretch goal): one matching thread per shard, with symbols statically mapped to shards.

### 5.4 Portability

- Primary target: Linux x86_64 with GCC 13+ and Clang 17+.
- Secondary target: macOS arm64 for development convenience (no perf guarantees on this target).
- Build: CMake ≥ 3.25.

---

## 6. Architecture & Key Design Decisions

### 6.1 Data Structures

| Component | Choice | Rationale |
|-----------|--------|-----------|
| **Price levels per side** | `std::map<Price, PriceLevel*>` for general case; `std::vector<PriceLevel*>` indexed by tick offset for tick-bounded instruments | `map` gives O(log L) best-level access with predictable behavior; vector indexing collapses that to O(1) when tick range is known and small. |
| **Orders within a price level** | Intrusive doubly-linked list | O(1) push-back for new orders (preserves time priority); O(1) erase given a node pointer (for cancel). |
| **Order ID → order node** | Open-addressed flat hash map (e.g., `absl::flat_hash_map` or hand-rolled) | O(1) average cancel/modify lookup with cache-friendly probing. |
| **Order allocation** | Custom slab/pool allocator | Avoids malloc on hot path; orders are POD-friendly and densely packed. |

### 6.2 Concurrency Model

- **Hot path:** single matching thread per symbol shard. No locks, no atomics on the matching logic itself.
- **Ingress:** SPSC ring buffer (cache-line padded head/tail) from the feed thread.
- **Egress:** SPSC ring buffer from matching thread to event consumers.
- **Cross-shard:** none in v1. Stretch goal adds a lock-free dispatch queue keyed by symbol → shard.

### 6.3 Determinism Mechanisms

- Engine sequence number is the sole source of "time" for priority decisions.
- Wall-clock timestamps are recorded on events but never used for ordering.
- Floating point is avoided on the matching path; prices are integer ticks.

### 6.4 Extension Points (Hooks, Not Implementations)

- Pre-trade risk check hook called before matching begins for a new order.
- Self-trade prevention hook called per potential maker/taker pair.
- Post-trade callback for downstream consumers (market data publisher, journal, etc.).

---

## 7. Performance Targets

| Metric | Target | Measurement |
|--------|--------|-------------|
| Sustained throughput, single core | ≥ 1,000,000 orders/sec | End-to-end harness, 60-second sustained run, realistic mix (95% cancel ratio, normal price distribution around mid). |
| Add latency, p50 | < 1 µs | rdtsc-based timing, HdrHistogram, warm cache. |
| Add latency, p99 | < 5 µs | Same harness. |
| Cancel latency, p50 | < 1 µs | Same harness. |
| Cancel latency, p99 | < 5 µs | Same harness. |
| Heap allocations on hot path | 0 after warmup | Verified via `jemalloc` stats or a custom allocator counter. |

**Reference hardware:** modern x86_64 with ≥3.5 GHz base clock, L1d ≥ 32 KB, L2 ≥ 256 KB. macOS arm64 results are reported but not held to these numbers.

---

## 8. Testing Strategy

### 8.1 Unit Tests (GoogleTest)

- One file per order type covering happy path and edge cases: partial fill, price improvement, marketable limit, IOC with no liquidity, FOK with partial-available liquidity, stop trigger boundary, etc.
- Cancel/modify edge cases: cancel of unknown ID, cancel after fill, modify across price levels.

### 8.2 Property-Based Tests (rapidcheck)

Asserted invariants on randomly generated message sequences:

- **I1.** Book is never crossed (best bid < best ask) nor locked (best bid == best ask).
- **I2.** Σ(resting qty) == Σ(new qty) − Σ(filled qty) − Σ(cancelled qty) at all times.
- **I3.** Within a price level, fill order matches arrival order (time priority).
- **I4.** Every TRADE event has a matching maker resting at that price prior to the event.
- **I5.** Sequence numbers on emitted events are strictly monotonic.

### 8.3 Replay Tests

- Generated streams with realistic microstructure (normal price distribution around mid, configurable arrival rate, ~95% cancel ratio).
- Replay of at least one full day of real Nasdaq ITCH data — engine runs to completion without crash, invariant violation, or output divergence between two runs of the same input.

### 8.4 Differential Testing

- A deliberately slow, obviously-correct reference matching engine (e.g., `std::multiset` per side, no allocator tricks) used as an oracle.
- Random message streams fed to both engines; outputs compared event-by-event.

### 8.5 Benchmarks

- Google Benchmark micro-benchmarks for hot operations (add, cancel, modify, top-of-book query).
- Custom harness for end-to-end throughput and latency histograms.
- Benchmark scripts and exact hardware/compiler flags committed to the repo for reproducibility.

---

## 9. Inputs & Outputs

### 9.1 Input Format

- **Binary** (preferred): packed C structs with little-endian fields. Schema versioned via a 4-byte magic + version header.
- **CSV** (for ergonomics): `timestamp,symbol,op,side,price,qty,order_id`.

Both formats accepted by the CLI driver.

### 9.2 Output Format

- Event stream in the same binary format (versioned), optionally with a CSV pretty-printer.
- End-of-run statistics: total throughput, latency histogram (HdrHistogram-encoded), fill ratios, event counts by type.

### 9.3 Interfaces

- **Primary:** C++ public API (header-only or static library) — `MatchingEngine` class with `submit()`, `cancel()`, `modify()`, snapshot/query methods.
- **CLI driver:** `orderbook --input <file> --output <file> --stats <file>`.
- **Optional:** pybind11 bindings exposing the same surface for Python analysis notebooks.

---

## 10. Milestones

| # | Milestone | Exit Criteria |
|---|-----------|---------------|
| **M1** | Core book + Limit orders | Limit add/cancel/modify working; unit tests green; invariants I1–I3 hold under property tests. |
| **M2** | Full order type set | Market, IOC, FOK, Stop, Stop-Limit implemented and unit-tested. |
| **M3** | Performance pass | Slab allocator, intrusive list, flat hash map integrated. Throughput ≥ 500k/sec. |
| **M4** | Performance targets met | ≥1M/sec sustained, p50<1µs, p99<5µs on reference hardware. Benchmark scripts checked in. |
| **M5** | ITCH replay | One full day of Nasdaq ITCH replayed end-to-end without invariant violation. |
| **M6** | Docs & polish | README with architecture diagrams, benchmark methodology, honest trade-off discussion. Python bindings (optional). |

### Stretch (post-M6)

- Multi-threaded multi-symbol sharded engine.
- Snapshot + incremental recovery.
- SIMD-accelerated bulk snapshot generation.
- Comparative benchmark vs. LiquiBook or similar OSS reference.

---

## 11. Risks & Open Questions

### 11.1 Risks

- **R1. Determinism under multi-threading.** The single-writer-per-symbol model preserves determinism per shard, but cross-shard event ordering is undefined. If a consumer expects global ordering, this is a footgun. *Mitigation:* document the per-shard determinism guarantee explicitly; v1 ships single-shard.
- **R2. Hash map quality.** Flat hash maps degrade badly under adversarial key distributions. *Mitigation:* benchmark with realistic ID distributions; consider a hand-rolled open-addressing table with a known hash function.
- **R3. ITCH parsing scope creep.** "Replay a day of ITCH" technically requires a parser, which is NG1. *Mitigation:* ship a minimal one-off ITCH→internal-format converter as a separate tool; not part of the core engine.
- **R4. Benchmark dishonesty.** It is easy to publish numbers that don't reflect realistic workloads (e.g., all-add no-cancel). *Mitigation:* the headline number must be the realistic mix (95% cancels, normal price dist); other numbers reported with explicit workload disclosure.

### 11.2 Open Questions

- **Q1.** Should price be `int64_t` ticks or a fixed-point decimal type? (Leaning `int64_t` ticks for performance; needs decision before M1.)
- **Q2.** Do we need a deterministic priority-queue for triggered stop orders, or is per-symbol arrival order sufficient?
- **Q3.** Is `absl::flat_hash_map` an acceptable dependency, or do we want zero third-party runtime deps? (Leaning toward `absl` for v1 with a clear "swap-out point" if it becomes a problem.)
- **Q4.** What does the modify semantics look like across a price change that crosses the spread? (Treat as cancel + new IOC against opposing side? Reject?)

---

## 12. Success Criteria

The project is considered successful when **all** of the following hold:

1. The full test suite (unit + property + differential + replay) passes with no invariant violations.
2. Performance targets in Section 7 are met on reference hardware, with reproducible benchmark scripts committed.
3. The README clearly explains architecture, design trade-offs, and benchmark methodology — including honest discussion of what is *not* optimized and why.
4. A full day of real Nasdaq ITCH data replays end-to-end without crash or book inconsistency.
5. A reviewer unfamiliar with the project can build, run, and benchmark the engine using only the documented steps.
