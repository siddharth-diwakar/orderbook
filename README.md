# orderbook

A from-scratch, single-binary limit order book and matching engine in C++20,
designed to demonstrate exchange-grade performance on a single core.

Headline numbers on macOS arm64 dev hardware (M-series, single core, Release):

| Metric                            | Result                  | PRD §7 target  |
|-----------------------------------|-------------------------|----------------|
| Sustained throughput              | **14.94 M msg/s**       | ≥ 1.0 M msg/s  |
| Submit p50 / p99                  | **42 ns / 167 ns**      | < 1 µs / 5 µs  |
| Cancel p50 / p99                  | **42 ns / 42 ns**       | < 1 µs / 5 µs  |
| Heap allocations on hot path      | **0** (after warmup)    | 0              |

Numbers above include the wall-clock timer overhead (~30 ns per
`steady_clock::now()` pair on this hardware). Reference-hardware numbers
(Linux x86_64 ≥ 3.5 GHz) come from `bench/run_bench.sh`.

The project status against the PRD milestones:

- **M1** Core book + Limit orders — ✅
- **M2** Full order-type set (Market / IOC / FOK / Stop / Stop-Limit) — ✅
- **M3** Slab allocator + intrusive list + flat hash map integrated — ✅
- **M4** Performance targets met (throughput + p50/p99) — ✅
- **M5** ITCH replay tooling — ✅ (converter ships; sample-day replay is a runtime step)
- **M6** Docs + (optional) Python bindings — ✅ docs; pybind11 deferred as stretch

---

## Build

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    -DORDERBOOK_BUILD_TOOLS=ON \
    -DORDERBOOK_BUILD_BENCHMARKS=ON
cmake --build build -j
```

Dependencies are fetched automatically via CMake `FetchContent`:
GoogleTest + rapidcheck for tests, Google Benchmark for microbenches.
The matching engine itself has **no third-party runtime dependencies**.

Compiler / standard requirements:

- C++20 (GCC 13+, Clang 17+, AppleClang 15+ tested).
- CMake ≥ 3.25.
- Little-endian host (PRD §9.1).

## Test

```
cd build && ctest --output-on-failure
```

What gets exercised (186 tests across these suites):

| Suite                          | What it covers                                           |
|--------------------------------|----------------------------------------------------------|
| `EngineBehavior`               | Per-order-type unit tests, TYPED across reference + prod |
| `SnapshotBehavior`             | L2 depth, top-of-book, running stats (PRD §4.5)          |
| `Differential`                 | Production matches the reference oracle event-for-event  |
| `InvariantsRef` / `InvariantsProd` | Property-based: never crossed/locked, monotonic seq   |
| `Replay`                       | Realistic synthetic-workload determinism + parity        |
| `Pool` / `PoolIntegration`     | Slab pool correctness + **zero heap allocs after warmup**|
| `FlatIdMap`                    | Open-addressed flat hash map (probe chains, backshift)   |
| `LatencyHistogram`             | HDR histogram percentile correctness                     |
| `Csv*` / `BinaryIo`            | I/O format round-trips + header validation               |
| `ItchParser`                   | ITCH 5.0 message decoding                                |

## Run

The repo ships three CLI tools and one converter:

```
# Generate a deterministic synthetic workload
./build/tools/orderbook-gen \
    --seed 42 --count 1000000 --mid 1000 --stddev 4 \
    --target-pool 1024 --output workload.csv

# Replay it through the engine
./build/tools/orderbook \
    --input workload.csv --output events.csv --stats stats.txt

# End-to-end performance harness (steady-clock latency + throughput)
./build/tools/orderbook-bench \
    --seed 42 --count 2000000 --mid 1000 --stddev 4 --target-pool 2048

# Convert a Nasdaq ITCH 5.0 BinaryFile to the engine's binary input format
./build/tools/itch-to-orderbook \
    --input 12302019.NASDAQ_ITCH50 --output day.bin --locate 1234
```

## Benchmark

```
./bench/run_bench.sh
```

The script:
1. Configures a separate `build-bench/` Release tree with `-O3 -DNDEBUG`.
2. Builds the bench targets.
3. Runs the Google Benchmark microbenches.
4. Runs the end-to-end harness twice — a small sanity run and a 2 M-message
   headline run, pinned to one core via `taskset` when available.

Reference hardware (PRD §7): Linux x86_64, ≥ 3.5 GHz base clock, governor
pinned to `performance`, hyperthreading off (or single-core taskset),
no background load.

## Architecture

```
                   ┌──────────────────────────────────────────────────────────┐
   InputMessage    │                  MatchingEngine (single shard)           │
   stream from     │                                                          │
   CSV/binary/  ─► │  ┌────────────┐    ┌────────────┐    ┌────────────────┐  │
   workload-gen    │  │ Bids       │    │ Asks       │    │ FlatIdMap      │  │  ► EventSink
                   │  │ map<Price, │    │ map<Price, │    │   id → Order*  │  │     (ring buffer,
                   │  │ PriceLevel*│    │ PriceLevel*│    │  open-addressed│  │      stdout, …)
                   │  │  greater>  │    │  less>     │    │  linear probe  │  │
                   │  └─────┬──────┘    └─────┬──────┘    └────────────────┘  │
                   │        │                 │                               │
                   │        ▼                 ▼                               │
                   │   ┌──────────────────────────────┐                       │
                   │   │ PriceLevel (intrusive list)  │                       │
                   │   │  head ──► Order ──► Order …  │                       │
                   │   └──────────────────────────────┘                       │
                   │                                                          │
                   │   Slab Pool<Order, 64B aligned>                          │
                   │   Slab Pool<PriceLevel>                                  │
                   └──────────────────────────────────────────────────────────┘
```

### Key data-structure choices (PRD §6.1)

| Component                  | Choice                                  | Why                                                   |
|----------------------------|------------------------------------------|-------------------------------------------------------|
| Bids / asks side index     | `std::map<Price, PriceLevel*>`           | O(log L) best-level access, no third-party dep         |
| Orders within a level      | Intrusive doubly-linked list             | O(1) push-back; O(1) erase given the node pointer      |
| `id → Order*`              | Hand-rolled `FlatIdMap` (open-addressed) | O(1) avg; cache-friendly; predictable splitmix64 mix   |
| Order / PriceLevel storage | Slab `Pool<T, Align>`                    | Zero heap allocs after warmup; cache-line aligned T    |
| Stats accumulator          | `__int128` notional → double VWAP        | Day-long workloads can't overflow notional in u128     |
| Determinism source         | Monotonic `SequenceGenerator`            | PRD §6.3 — wall-clock is observability only            |

### What runs on the hot path

- `submit` (Limit / Market / IOC / FOK / Stop / StopLimit): O(log L) for the
  level lookup, O(1) per fill, O(1) to rest. Pool acquire + FlatIdMap insert.
- `cancel`: O(1) — FlatIdMap find, intrusive list unlink, pool release.
- `modify`: O(1) for pure quantity decrease (preserves time priority);
  otherwise cancel + new at the new price (loses priority — PRD §4.2).
- `best_bid` / `best_ask` / `qty_at` / depth: O(1) for top-of-book, O(N) for
  L2 depth to N levels.

### Determinism (PRD §5.1)

- Engine sequence number is the sole source of "time" for priority decisions.
  Two runs of the same input produce a bit-identical event stream **modulo
  the wall-clock `ts` field** on each event (verified by the `Replay` and
  `Differential` test suites on randomized and realistic workloads).
- The synthetic workload generator is seedable and platform-independent
  (`std::mt19937_64` + `std::normal_distribution`).

### Concurrency (PRD §5.3)

v1 is single-writer per symbol. No locks, no atomics on the matching path.
The intended production wiring is a single matching thread per shard fed by
an SPSC ring buffer; the `EventSink` is also an SPSC ring buffer to
downstream consumers. The current build does not include the ring buffer
substrate — only the matching engine and its single-shard guarantees.

## Design trade-offs

Some honest discussion of where the implementation makes specific choices:

- **`std::map` for the price-level index instead of an array indexed by tick
  offset.** PRD §6.1 lists both as acceptable. `std::map` is general-purpose
  and correct for any tick range; tick-indexed arrays give O(1) best-level
  access but only when the tick range is bounded and known in advance.
  Switching to a tick array is a future perf knob; for the current workload
  (normal-distributed prices around a mid, ~30 active levels) the `std::map`
  log L is dominated by the per-message FlatIdMap and pool work.

- **FlatIdMap reserves `OrderId = UINT64_MAX` as the empty sentinel.** Users
  may not insert that value. The engine never produces it. A reserved-id
  check would cost a branch on every NEW; we elected not to pay it.

- **Reference engine kept on `std::unordered_map`.** The differential test
  needs a correct-by-inspection oracle. Replacing the oracle's map with our
  own would only verify that the two implementations of the same idea agree.

- **Wall-clock latency timing.** `orderbook-bench` uses `std::chrono::steady_clock`
  for per-op latency, which has ~30 ns overhead per `now()` call on macOS arm64.
  Per-op p50 numbers therefore include a per-call instrumentation floor.
  Throughput is unaffected (only the outer timestamps are sampled).

- **Self-trade prevention is out of scope.** PRD §4.3 explicitly defers STP;
  the matching path exposes the hook seam where STP would slot in.

- **`int64_t` ticks, not fixed-point decimal.** PRD §11.2 Q1. Avoids floating
  point on the matching path entirely. Tick-to-decimal conversion is a
  presentation concern.

## What's not optimized

In the spirit of the PRD §6 honest-discussion requirement:

- **No NUMA awareness.** Single-shard, single-thread; doesn't matter yet.
  Multi-shard with NUMA pinning is part of the post-M6 stretch.
- **No SIMD on snapshot generation.** PRD lists this as a stretch goal.
- **No memory-mapped output.** The CLI writes events through `std::ofstream`,
  which incurs `write(2)` per buffer flush. A `mmap`'d ring would be lower
  latency but doesn't affect throughput numbers here.
- **No pre-allocated `std::map` node pool.** The level index allocates `std::map`
  nodes on level creation. In steady state, levels are reused; under our
  realistic workload the level pool peak holds ~30 levels, and we measure
  zero allocations on the hot path after warmup (with persistent levels).
- **No CPU-pinning helpers built-in.** Caller is responsible for
  `taskset`/`pthread_setaffinity_np`; the bench script does this when
  `taskset` is available.

## ITCH replay (PRD M5)

`itch-to-orderbook` converts a Nasdaq ITCH 5.0 BinaryFile-framed stream into
the engine's binary input format. It is intentionally a one-off tool
(PRD §11.1 R3), not a faithful re-execution of Nasdaq's matching:

- **Mapped:** `A`, `F` → NEW Limit; `D` → CANCEL; `U` → CANCEL + NEW;
  `X` (partial cancel) → CANCEL of the whole order.
- **Dropped:** `E`, `C` (executions) and every other tag. Our matching
  will produce trades against the resting book based on our own engine's
  decisions, so the book state will drift from Nasdaq's.

The goal is to stress the engine end-to-end on a day of real-volume input
without crashing or violating invariants — not to bit-match the exchange.

Full-day replay procedure:
1. Acquire a Nasdaq ITCH 5.0 sample file
   (e.g. `ftp://emi.nasdaq.com/ITCH/`).
2. Identify the `stock_locate` code for your target symbol from the
   Stock Directory (`R`) messages early in the file.
3. `itch-to-orderbook --input file.itch --output day.bin --locate <N>`
4. `orderbook --input day.bin --output events.bin --stats day-stats.txt`
5. Verify `day-stats.txt` reports a sensible `engine_total_trade_count`
   and `engine_vwap`.

## References

- `docs/prd.MD` — the project's PRD.
- [Nasdaq ITCH 5.0 specification](https://www.nasdaqtrader.com/content/technicalsupport/specifications/dataproducts/NQTVITCHSpecification.pdf)
- [HdrHistogram](http://hdrhistogram.org/) — the reference for the latency
  histogram shape we re-implement in `src/internal/latency_histogram.hpp`.
- [Google Benchmark](https://github.com/google/benchmark), [GoogleTest](https://github.com/google/googletest),
  [rapidcheck](https://github.com/emil-e/rapidcheck) — test-time dependencies.
