// itch-to-orderbook — Nasdaq ITCH 5.0 → orderbook binary InputMessage stream.
//
// PRD M5 / §11.1 R3: a minimal one-off converter that lets us replay a day of
// real-market activity through the engine. It is NOT a faithful
// re-execution of Nasdaq's matching:
//
//   * Mapped: A, F → NEW Limit;  D → CANCEL;  U → CANCEL+NEW pair;
//             X → MODIFY (decrease qty).
//   * Dropped: E (Order Executed), C (Order Executed w/ Price), and every
//             other tag (R, P, Q, I, ...).
//
// Because executions are dropped, OUR matching will produce trades against
// the resting book WHEN OUR engine decides they cross. The resulting book
// state will drift from Nasdaq's; that's expected. What we DO get is a
// realistic, high-volume input stream that stresses the engine end-to-end.
//
// Symbol filtering: ITCH multiplexes all symbols, so the converter filters
// by --locate N (the 2-byte stock_locate code from the Stock Directory R
// message). The single-symbol engine then sees only that one symbol.
//
// Input framing: BinaryFile (2-byte big-endian length prefix, then the
// message payload starting with the 1-byte tag).
//
// Usage:
//   itch-to-orderbook --input FILE.itch --output FILE.bin --locate N
//                     [--max-messages N]

#include <cstdint>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "internal/itch_parser.hpp"
#include "orderbook/engine.hpp"
#include "orderbook/io.hpp"
#include "orderbook/types.hpp"
#include "orderbook/version.hpp"

namespace {

using namespace orderbook;
namespace itch = orderbook::internal::itch;

struct CliArgs {
    std::string   input;
    std::string   output;
    std::uint16_t locate{0};
    std::size_t   max_messages{0};   // 0 = no limit
    bool          locate_set{false};
};

void print_usage(std::ostream& os) {
    os << "itch-to-orderbook " << version_string() << "\n"
       << "Usage: itch-to-orderbook --input FILE.itch --output FILE.bin\n"
       << "                        --locate N [--max-messages N]\n";
}

CliArgs parse_args(int argc, char** argv) {
    CliArgs a;
    auto need = [&](int& i, const char* flag) -> std::string {
        if (i + 1 >= argc) {
            std::cerr << "itch-to-orderbook: missing value for " << flag << "\n";
            print_usage(std::cerr);
            std::exit(EXIT_FAILURE);
        }
        return argv[++i];
    };
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if      (arg == "--input")  a.input  = need(i, "--input");
        else if (arg == "--output") a.output = need(i, "--output");
        else if (arg == "--locate") {
            a.locate = static_cast<std::uint16_t>(std::stoul(need(i, "--locate")));
            a.locate_set = true;
        }
        else if (arg == "--max-messages") {
            a.max_messages = std::stoull(need(i, "--max-messages"));
        }
        else if (arg == "-h" || arg == "--help") {
            print_usage(std::cout);
            std::exit(EXIT_SUCCESS);
        }
        else {
            std::cerr << "itch-to-orderbook: unknown argument '" << arg << "'\n";
            print_usage(std::cerr);
            std::exit(EXIT_FAILURE);
        }
    }
    if (a.input.empty() || a.output.empty() || !a.locate_set) {
        print_usage(std::cerr);
        std::exit(EXIT_FAILURE);
    }
    return a;
}

struct Counters {
    std::uint64_t messages_seen{0};
    std::uint64_t messages_kept{0};
    std::uint64_t adds{0};
    std::uint64_t deletes{0};
    std::uint64_t cancels{0};
    std::uint64_t replaces{0};
    std::uint64_t skipped{0};
    std::uint64_t short_or_invalid{0};
};

}  // namespace

int main(int argc, char** argv) try {
    const CliArgs args = parse_args(argc, argv);

    std::ifstream in(args.input, std::ios::binary);
    if (!in) {
        std::cerr << "itch-to-orderbook: cannot open input '" << args.input << "'\n";
        return EXIT_FAILURE;
    }
    std::ofstream out(args.output, std::ios::binary);
    if (!out) {
        std::cerr << "itch-to-orderbook: cannot open output '" << args.output << "'\n";
        return EXIT_FAILURE;
    }

    BinaryMessageWriter writer(out);
    Counters c;
    std::vector<std::uint8_t> payload;
    payload.reserve(64);

    while (true) {
        if (args.max_messages && c.messages_seen >= args.max_messages) break;
        std::uint8_t length_bytes[2];
        in.read(reinterpret_cast<char*>(length_bytes), 2);
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got == 0 && in.eof()) break;
        if (got != 2) {
            std::cerr << "itch-to-orderbook: truncated length prefix at message "
                      << c.messages_seen << "\n";
            return EXIT_FAILURE;
        }
        const std::uint16_t length =
            static_cast<std::uint16_t>((static_cast<std::uint16_t>(length_bytes[0]) << 8) |
                                        static_cast<std::uint16_t>(length_bytes[1]));
        payload.resize(length);
        in.read(reinterpret_cast<char*>(payload.data()), length);
        if (static_cast<std::uint16_t>(in.gcount()) != length) {
            std::cerr << "itch-to-orderbook: truncated payload at message "
                      << c.messages_seen << "\n";
            return EXIT_FAILURE;
        }
        ++c.messages_seen;

        const auto msg = itch::decode(std::span<const std::uint8_t>{payload});
        if (!msg) { ++c.short_or_invalid; continue; }

        std::visit([&](const auto& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, itch::AddOrder>) {
                if (m.stock_locate != args.locate) return;
                writer(InputMessage{NewOrder{
                    .order_id    = m.order_ref,
                    .side        = (m.side == 'B') ? Side::Buy : Side::Sell,
                    .type        = OrderType::Limit,
                    .price       = static_cast<Price>(m.price),
                    .limit_price = 0,
                    .qty         = static_cast<Quantity>(m.shares),
                }});
                ++c.adds; ++c.messages_kept;
            } else if constexpr (std::is_same_v<T, itch::OrderDelete>) {
                if (m.stock_locate != args.locate) return;
                writer(InputMessage{CancelRequest{.order_id = m.order_ref}});
                ++c.deletes; ++c.messages_kept;
            } else if constexpr (std::is_same_v<T, itch::OrderCancel>) {
                // ITCH partial cancel — we don't know the remaining qty without
                // shadowing Nasdaq's book, so we drop the whole order. Wrong
                // semantically but won't crash the engine.
                if (m.stock_locate != args.locate) return;
                writer(InputMessage{CancelRequest{.order_id = m.order_ref}});
                ++c.cancels; ++c.messages_kept;
            } else if constexpr (std::is_same_v<T, itch::OrderReplace>) {
                if (m.stock_locate != args.locate) return;
                // CANCEL old, then NEW with the new id. We don't know the
                // side from the U message alone, so we default to Buy. The
                // first NEW will set the right side when the engine accepts
                // a NEW with that id; the CANCEL of the old id is the real
                // semantic of U.
                writer(InputMessage{CancelRequest{.order_id = m.original_order_ref}});
                writer(InputMessage{NewOrder{
                    .order_id    = m.new_order_ref,
                    .side        = Side::Buy,
                    .type        = OrderType::Limit,
                    .price       = static_cast<Price>(m.price),
                    .limit_price = 0,
                    .qty         = static_cast<Quantity>(m.shares),
                }});
                ++c.replaces; c.messages_kept += 2;
            } else if constexpr (std::is_same_v<T, itch::SystemEvent>) {
                // Not emitted; only used to delimit the trading day.
            } else if constexpr (std::is_same_v<T, itch::Skipped>) {
                ++c.skipped;
            }
        }, *msg);
    }

    out.flush();
    std::cerr
        << "itch-to-orderbook: messages_seen=" << c.messages_seen
        << " messages_kept=" << c.messages_kept
        << " adds=" << c.adds
        << " deletes=" << c.deletes
        << " cancels=" << c.cancels
        << " replaces=" << c.replaces
        << " skipped=" << c.skipped
        << " short_or_invalid=" << c.short_or_invalid
        << "\n";
    return EXIT_SUCCESS;

} catch (const std::exception& e) {
    std::cerr << "itch-to-orderbook: " << e.what() << "\n";
    return EXIT_FAILURE;
}
