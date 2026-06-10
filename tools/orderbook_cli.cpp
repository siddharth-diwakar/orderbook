// orderbook — CLI driver. Reads a stream of input messages (CSV or binary),
// feeds them through the matching engine, writes the resulting event stream
// (CSV or binary), and emits an end-of-run stats file. PRD §9.3.
//
// Usage:
//   orderbook --input <file> --output <file> --stats <file>
//            [--input-format csv|binary] [--output-format csv|binary]
//
// Format auto-detects from file extension (.csv / .bin) when --*-format is
// omitted; --*-format wins if both are provided.

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/io.hpp"
#include "orderbook/version.hpp"

namespace {

enum class Format { Csv, Binary };

struct CliArgs {
    std::string           input_path;
    std::string           output_path;
    std::string           stats_path;
    std::optional<Format> input_format;
    std::optional<Format> output_format;
};

void print_usage(std::ostream& os) {
    os << "orderbook " << orderbook::version_string() << "\n"
       << "Usage: orderbook --input <file> --output <file> --stats <file>\n"
       << "                 [--input-format csv|binary]\n"
       << "                 [--output-format csv|binary]\n";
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

CliArgs parse_args(int argc, char** argv) {
    CliArgs a;
    auto need_value = [&](int& i, const char* flag) -> std::string {
        if (i + 1 >= argc) {
            std::cerr << "orderbook: missing value for " << flag << "\n";
            print_usage(std::cerr);
            std::exit(EXIT_FAILURE);
        }
        return argv[++i];
    };
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if      (arg == "--input")          a.input_path  = need_value(i, "--input");
        else if (arg == "--output")         a.output_path = need_value(i, "--output");
        else if (arg == "--stats")          a.stats_path  = need_value(i, "--stats");
        else if (arg == "--input-format") {
            const auto v = need_value(i, "--input-format");
            a.input_format = parse_format(v);
            if (!a.input_format) {
                std::cerr << "orderbook: bad --input-format '" << v << "'\n";
                std::exit(EXIT_FAILURE);
            }
        }
        else if (arg == "--output-format") {
            const auto v = need_value(i, "--output-format");
            a.output_format = parse_format(v);
            if (!a.output_format) {
                std::cerr << "orderbook: bad --output-format '" << v << "'\n";
                std::exit(EXIT_FAILURE);
            }
        }
        else if (arg == "-h" || arg == "--help") {
            print_usage(std::cout);
            std::exit(EXIT_SUCCESS);
        }
        else {
            std::cerr << "orderbook: unknown argument '" << arg << "'\n";
            print_usage(std::cerr);
            std::exit(EXIT_FAILURE);
        }
    }

    if (a.input_path.empty() || a.output_path.empty() || a.stats_path.empty()) {
        print_usage(std::cerr);
        std::exit(EXIT_FAILURE);
    }
    if (!a.input_format)  a.input_format  = infer_format(a.input_path);
    if (!a.output_format) a.output_format = infer_format(a.output_path);
    if (!a.input_format) {
        std::cerr << "orderbook: cannot infer input format from '" << a.input_path
                  << "'; pass --input-format\n";
        std::exit(EXIT_FAILURE);
    }
    if (!a.output_format) {
        std::cerr << "orderbook: cannot infer output format from '" << a.output_path
                  << "'; pass --output-format\n";
        std::exit(EXIT_FAILURE);
    }
    return a;
}

}  // namespace

int main(int argc, char** argv) try {
    using namespace orderbook;

    const CliArgs args = parse_args(argc, argv);

    std::ifstream in(args.input_path,
                     *args.input_format == Format::Binary
                         ? std::ios::binary
                         : std::ios::openmode{});
    if (!in) {
        std::cerr << "orderbook: cannot open input file '" << args.input_path << "'\n";
        return EXIT_FAILURE;
    }
    std::ofstream out(args.output_path,
                      *args.output_format == Format::Binary
                          ? std::ios::binary
                          : std::ios::openmode{});
    if (!out) {
        std::cerr << "orderbook: cannot open output file '" << args.output_path << "'\n";
        return EXIT_FAILURE;
    }

    EventCounter                       counter;
    std::optional<CsvEventWriter>      csv_writer;
    std::optional<BinaryEventWriter>   bin_writer;
    if (*args.output_format == Format::Csv) csv_writer.emplace(out);
    else                                     bin_writer.emplace(out);

    MatchingEngine engine;
    engine.set_event_sink([&](const Event& e) {
        counter(e);
        if (csv_writer) (*csv_writer)(e);
        else            (*bin_writer)(e);
    });

    EndOfRunStats& stats = counter.snapshot();
    const auto t0 = std::chrono::steady_clock::now();

    auto submit = [&](const InputMessage& m) {
        dispatch(engine, m);
        ++stats.messages_processed;
    };

    if (*args.input_format == Format::Csv) stream_csv_messages(in, submit);
    else                                    stream_binary_messages(in, submit);

    const auto t1 = std::chrono::steady_clock::now();
    stats.wall_duration =
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0);
    stats.engine_stats = engine.stats();

    out.flush();

    std::ofstream stats_out(args.stats_path);
    if (!stats_out) {
        std::cerr << "orderbook: cannot open stats file '" << args.stats_path << "'\n";
        return EXIT_FAILURE;
    }
    write_stats(stats_out, stats);
    return EXIT_SUCCESS;

} catch (const std::exception& e) {
    std::cerr << "orderbook: " << e.what() << "\n";
    return EXIT_FAILURE;
}
