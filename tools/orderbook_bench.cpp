// orderbook-bench — end-to-end perf harness (PRD §7 / §8.5).
//
// Generates a deterministic synthetic workload via WorkloadGenerator, replays
// it through MatchingEngine while timing each operation, and reports:
//
//   * Throughput (orders/sec) measured end-to-end
//   * Per-op latency: p50, p90, p99, p99.9, max
//   * Engine pool occupancy (for headroom diagnosis)
//   * Comparison against the PRD §7 targets
//
// Usage:
//
//   orderbook-bench [--seed N] [--count N] [--mid X] [--stddev X]
//                   [--target-pool N] [--warmup-frac F]
//
// Notes:
//   * The event sink is a no-op — we're measuring core matching cost. The
//     IO layer's costs are a separate concern (CLI driver throughput numbers
//     reflect those).
//   * Wall-clock comes from std::chrono::steady_clock. On macOS arm64 the
//     overhead is ~30 ns per now() call, which sets the floor for per-op
//     latency measurements. On Linux x86_64 (reference hardware) the overhead
//     is lower.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "internal/latency_histogram.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/version.hpp"
#include "orderbook/workload.hpp"

namespace {

using namespace orderbook;
using internal::LatencyHistogram;

constexpr auto noop_sink = [](const Event&) noexcept {};

struct BenchArgs {
    std::uint64_t seed{0};
    std::size_t   count{2'000'000};
    Price         mid{1000};
    double        stddev{4.0};
    std::size_t   target_pool{1024};
    double        warmup_frac{0.10};
};

void print_usage(std::ostream& os) {
    os << "orderbook-bench " << version_string() << "\n"
       << "Usage: orderbook-bench [--seed N] [--count N] [--mid PRICE]\n"
       << "                       [--stddev X] [--target-pool N]\n"
       << "                       [--warmup-frac F]\n";
}

BenchArgs parse(int argc, char** argv) {
    BenchArgs a;
    auto need = [&](int& i, const char* flag) -> std::string {
        if (i + 1 >= argc) {
            std::cerr << "orderbook-bench: missing value for " << flag << "\n";
            print_usage(std::cerr);
            std::exit(EXIT_FAILURE);
        }
        return argv[++i];
    };
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if      (arg == "--seed")        a.seed        = std::stoull(need(i, "--seed"));
        else if (arg == "--count")       a.count       = std::stoull(need(i, "--count"));
        else if (arg == "--mid")         a.mid         = std::stoll (need(i, "--mid"));
        else if (arg == "--stddev")      a.stddev      = std::stod  (need(i, "--stddev"));
        else if (arg == "--target-pool") a.target_pool = std::stoull(need(i, "--target-pool"));
        else if (arg == "--warmup-frac") a.warmup_frac = std::stod  (need(i, "--warmup-frac"));
        else if (arg == "-h" || arg == "--help") { print_usage(std::cout); std::exit(EXIT_SUCCESS); }
        else {
            std::cerr << "orderbook-bench: unknown argument '" << arg << "'\n";
            print_usage(std::cerr);
            std::exit(EXIT_FAILURE);
        }
    }
    return a;
}

void print_hist(const char* label, const LatencyHistogram& h) {
    if (h.total_count() == 0) {
        std::cout << "  " << label << "  (no samples)\n";
        return;
    }
    std::cout << "  " << label
              << "  count=" << h.total_count()
              << "  p50="   << h.percentile(50)
              << "ns p90="  << h.percentile(90)
              << "ns p99="  << h.percentile(99)
              << "ns p99.9="<< h.percentile(99.9)
              << "ns max="  << h.max_recorded() << "ns\n";
}

}  // namespace

int main(int argc, char** argv) try {
    const BenchArgs args = parse(argc, argv);

    // Workload generation up front so timed loop has zero allocation pressure.
    WorkloadParams wp;
    wp.seed               = args.seed;
    wp.message_count      = args.count;
    wp.mid_price          = args.mid;
    wp.price_stddev       = args.stddev;
    wp.target_live_orders = args.target_pool;

    std::vector<InputMessage> stream;
    stream.reserve(wp.message_count);
    WorkloadGenerator gen(wp);
    while (auto m = gen.next()) stream.push_back(*m);

    EngineConfig ecfg;
    // Wider pools / id-maps than defaults since we cycle up to args.count
    // messages and the steady-state live-set is bounded by target_pool, but
    // the id-space monotonically grows.
    ecfg.order_pool_capacity  = std::max<std::size_t>(65'536, args.target_pool * 4);
    ecfg.id_map_max_entries   = std::max<std::size_t>(65'536, args.target_pool * 4);
    MatchingEngine engine(ecfg);
    engine.set_event_sink(noop_sink);

    // Warmup phase — untimed.
    const std::size_t warmup_n = static_cast<std::size_t>(
        static_cast<double>(stream.size()) * args.warmup_frac);
    for (std::size_t i = 0; i < warmup_n; ++i) dispatch(engine, stream[i]);

    LatencyHistogram h_submit, h_cancel, h_modify;

    const auto t0 = std::chrono::steady_clock::now();
    for (std::size_t i = warmup_n; i < stream.size(); ++i) {
        const auto& m = stream[i];
        const auto t_op0 = std::chrono::steady_clock::now();
        dispatch(engine, m);
        const auto t_op1 = std::chrono::steady_clock::now();
        const auto ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t_op1 - t_op0).count());
        switch (m.index()) {
            case 0: h_submit.record(ns); break;
            case 1: h_cancel.record(ns); break;
            case 2: h_modify.record(ns); break;
            default: break;
        }
    }
    const auto t1 = std::chrono::steady_clock::now();

    const auto measured = stream.size() - warmup_n;
    const auto dur_ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    const double throughput = static_cast<double>(measured) * 1e9 / dur_ns;

    const auto ps = engine.pool_stats();
    const auto es = engine.stats();

    std::cout << "orderbook-bench " << version_string() << " (PRD §7 target perf)\n"
              << "  seed="     << args.seed
              << "  count="    << args.count
              << "  mid="      << args.mid
              << "  stddev="   << args.stddev
              << "  target_pool=" << args.target_pool
              << "  warmup="   << warmup_n << '\n'
              << "\nthroughput\n"
              << "  measured_msgs=" << measured
              << "  wall_ns="       << static_cast<std::uint64_t>(dur_ns)
              << "  throughput="    << std::fixed << std::setprecision(0)
              << throughput << " msg/s ("
              << std::setprecision(2) << throughput / 1e6 << " M/s)\n"
              << "\nper-op latency (steady-clock ns, includes timer overhead)\n";
    print_hist("submit  ", h_submit);
    print_hist("cancel  ", h_cancel);
    print_hist("modify  ", h_modify);

    std::cout << "\nengine state\n"
              << "  order_pool: in_use=" << ps.order_in_use
              << " peak="                << ps.order_peak
              << " cap="                 << ps.order_capacity << '\n'
              << "  level_pool: in_use=" << ps.level_in_use
              << " peak="                << ps.level_peak
              << " cap="                 << ps.level_capacity << '\n'
              << "  trade_count=" << es.total_trade_count
              << " volume="       << es.total_volume
              << " last_price=";
    if (es.last_trade_price) std::cout << *es.last_trade_price;
    else                      std::cout << '-';
    std::cout << "  vwap=";
    if (es.vwap) std::cout << *es.vwap; else std::cout << '-';
    std::cout << '\n'
              << "\nPRD §7 targets: throughput ≥1e6 msg/s, p50 <1000ns, p99 <5000ns (ref hw)\n";
    return EXIT_SUCCESS;

} catch (const std::exception& e) {
    std::cerr << "orderbook-bench: " << e.what() << '\n';
    return EXIT_FAILURE;
}
