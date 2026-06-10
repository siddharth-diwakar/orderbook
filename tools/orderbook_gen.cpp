// orderbook-gen — synthetic workload generator CLI (PRD §8.3).
//
// Emits a deterministic, seeded stream of InputMessages with realistic
// microstructure (normal price distribution around a mid, pool-balanced
// new/cancel mix). The output file is consumable by the `orderbook` CLI.
//
// Usage:
//   orderbook-gen --seed N --count N --mid PRICE [--stddev N] [--target-pool N]
//                 --output FILE [--format csv|binary]

#include <cstdint>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include "orderbook/io.hpp"
#include "orderbook/types.hpp"
#include "orderbook/version.hpp"
#include "orderbook/workload.hpp"

namespace {

enum class Format { Csv, Binary };

void print_usage(std::ostream& os) {
    os << "orderbook-gen " << orderbook::version_string() << "\n"
       << "Usage: orderbook-gen --output FILE\n"
       << "         [--seed N] [--count N] [--mid PRICE]\n"
       << "         [--stddev N] [--target-pool N]\n"
       << "         [--format csv|binary]\n";
}

std::optional<Format> parse_format(std::string_view s) {
    if (s == "csv")    return Format::Csv;
    if (s == "binary") return Format::Binary;
    return std::nullopt;
}

std::optional<Format> infer_format(std::string_view path) {
    if (path.size() >= 4 && path.substr(path.size() - 4) == ".csv") return Format::Csv;
    if (path.size() >= 4 && path.substr(path.size() - 4) == ".bin") return Format::Binary;
    return std::nullopt;
}

}  // namespace

int main(int argc, char** argv) try {
    using namespace orderbook;

    WorkloadParams p;
    p.message_count = 10'000;  // friendlier default than the header's 10k
    std::string output_path;
    std::optional<Format> format;

    auto need = [&](int& i, const char* flag) -> std::string {
        if (i + 1 >= argc) {
            std::cerr << "orderbook-gen: missing value for " << flag << "\n";
            print_usage(std::cerr);
            std::exit(EXIT_FAILURE);
        }
        return argv[++i];
    };

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if      (arg == "--seed")         p.seed               = std::stoull(need(i, "--seed"));
        else if (arg == "--count")        p.message_count      = std::stoull(need(i, "--count"));
        else if (arg == "--mid")          p.mid_price          = std::stoll (need(i, "--mid"));
        else if (arg == "--stddev")       p.price_stddev       = std::stod  (need(i, "--stddev"));
        else if (arg == "--target-pool")  p.target_live_orders = std::stoull(need(i, "--target-pool"));
        else if (arg == "--qty-mean")     p.qty_mean           = std::stod  (need(i, "--qty-mean"));
        else if (arg == "--output")       output_path          = need(i, "--output");
        else if (arg == "--format") {
            const auto v = need(i, "--format");
            format = parse_format(v);
            if (!format) {
                std::cerr << "orderbook-gen: bad --format '" << v << "'\n";
                return EXIT_FAILURE;
            }
        }
        else if (arg == "-h" || arg == "--help") {
            print_usage(std::cout);
            return EXIT_SUCCESS;
        }
        else {
            std::cerr << "orderbook-gen: unknown argument '" << arg << "'\n";
            print_usage(std::cerr);
            return EXIT_FAILURE;
        }
    }

    if (output_path.empty()) {
        print_usage(std::cerr);
        return EXIT_FAILURE;
    }
    if (!format) format = infer_format(output_path);
    if (!format) {
        std::cerr << "orderbook-gen: cannot infer format from '" << output_path
                  << "'; pass --format\n";
        return EXIT_FAILURE;
    }

    std::ofstream out(output_path,
                      *format == Format::Binary ? std::ios::binary
                                                : std::ios::openmode{});
    if (!out) {
        std::cerr << "orderbook-gen: cannot open output '" << output_path << "'\n";
        return EXIT_FAILURE;
    }

    WorkloadGenerator gen(p);
    if (*format == Format::Csv) {
        CsvMessageWriter w(out);
        gen.stream([&](const InputMessage& m) { w(m); });
    } else {
        BinaryMessageWriter w(out);
        gen.stream([&](const InputMessage& m) { w(m); });
    }
    out.flush();

    std::cerr << "orderbook-gen: wrote " << gen.emitted()
              << " messages to " << output_path << "\n";
    return EXIT_SUCCESS;

} catch (const std::exception& e) {
    std::cerr << "orderbook-gen: " << e.what() << "\n";
    return EXIT_FAILURE;
}
