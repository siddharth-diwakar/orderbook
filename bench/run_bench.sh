#!/usr/bin/env bash
# Reproducible benchmark runner (PRD §7 / §8.5).
#
# What this script does:
#   1. Configures a Release build with aggressive optimization flags.
#   2. Builds the orderbook static lib and the bench tooling.
#   3. Runs the Google Benchmark microbenches.
#   4. Runs the end-to-end harness twice — a short sanity run and the
#      headline "≥1M msg/s sustained" run.
#
# Assumptions for the headline numbers (PRD §7 reference hardware):
#   * Linux x86_64, ≥ 3.5 GHz base clock, ≥ 32 KB L1d, ≥ 256 KB L2.
#   * CPU frequency scaling pinned (e.g. cpupower frequency-set -g performance).
#   * Hyperthreading disabled OR the bench pinned to a single core (taskset).
#   * No background workloads (Chrome, kernel builds, etc.).
#
# On macOS arm64 the numbers are informational only — PRD §5.4 calls macOS
# out as a "development convenience" target with no perf guarantees.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${REPO_ROOT}/build-bench"

# Compiler flags used for the bench build. Add -march=native locally if
# you intend the binary to stay on this host; omit it for portable
# distribution.
EXTRA_CXX_FLAGS="${EXTRA_CXX_FLAGS:--O3 -DNDEBUG -fno-omit-frame-pointer}"

echo "== bench/run_bench.sh =="
echo "  repo:     ${REPO_ROOT}"
echo "  build:    ${BUILD_DIR}"
echo "  CXX:      ${CXX:-(default)}"
echo "  flags:    ${EXTRA_CXX_FLAGS}"
echo

cmake -S "${REPO_ROOT}" -B "${BUILD_DIR}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS_RELEASE="${EXTRA_CXX_FLAGS}" \
    -DORDERBOOK_BUILD_TOOLS=ON \
    -DORDERBOOK_BUILD_BENCHMARKS=ON

cmake --build "${BUILD_DIR}" -j --target orderbook_microbench orderbook_bench

echo
echo "== microbenches =="
"${BUILD_DIR}/bench/orderbook_microbench" \
    --benchmark_min_time=1s

echo
echo "== end-to-end sanity (small) =="
"${BUILD_DIR}/tools/orderbook-bench" \
    --seed 1 --count 200000 --mid 1000 --stddev 4 --target-pool 1024

echo
echo "== end-to-end headline (2M messages) =="
# Bind to a single core for stable numbers if taskset is available.
if command -v taskset >/dev/null 2>&1; then
    PIN="taskset -c 1"
else
    PIN=""
fi
${PIN} "${BUILD_DIR}/tools/orderbook-bench" \
    --seed 42 --count 2000000 --mid 1000 --stddev 4 --target-pool 2048 \
    --warmup-frac 0.10
