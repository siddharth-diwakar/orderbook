#include "orderbook/io.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <istream>
#include <optional>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

#include "internal/io_binary.hpp"

namespace orderbook {

namespace {

using internal::io::BinaryEventRecord;
using internal::io::BinaryHeader;
using internal::io::BinaryMessage;
using internal::io::kFormatVersion;
using internal::io::kKindAck;
using internal::io::kKindBookDelta;
using internal::io::kKindCancelAck;
using internal::io::kKindReject;
using internal::io::kKindTrade;
using internal::io::kMagicEvents;
using internal::io::kMagicMessages;
using internal::io::kOpCancel;
using internal::io::kOpModify;
using internal::io::kOpNew;

[[noreturn]] void parse_error(std::size_t line, std::string_view msg) {
    std::ostringstream out;
    out << "orderbook CSV parse error at line " << line << ": " << msg;
    throw std::runtime_error(out.str());
}

[[noreturn]] void binary_error(std::string_view msg) {
    throw std::runtime_error("orderbook binary I/O error: " + std::string(msg));
}

// Trim ASCII whitespace from both ends.
constexpr std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' ||
                           s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' ||
                           s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return s;
}

// Split on ',' preserving empty trailing fields. We bound to a small array to
// keep the parser allocation-light per row.
std::size_t split_csv(std::string_view row, std::string_view (&out)[16]) noexcept {
    std::size_t count = 0;
    std::size_t pos   = 0;
    while (count < 16) {
        const auto comma = row.find(',', pos);
        if (comma == std::string_view::npos) {
            out[count++] = trim(row.substr(pos));
            return count;
        }
        out[count++] = trim(row.substr(pos, comma - pos));
        pos = comma + 1;
    }
    return count;
}

template <typename T>
T parse_int(std::string_view s, std::size_t line, std::string_view field) {
    T value{};
    const auto* first = s.data();
    const auto* last  = s.data() + s.size();
    auto [ptr, ec]    = std::from_chars(first, last, value);
    if (ec != std::errc{} || ptr != last) {
        parse_error(line,
            "invalid integer for field '" + std::string(field) + "': '" + std::string(s) + "'");
    }
    return value;
}

// Field decoders. Case-insensitive on enum-like tokens; we lowercase manually
// rather than depending on locale.
std::string lowercase(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

enum class CsvOp { New, Cancel, Modify };

CsvOp parse_op(std::string_view s, std::size_t line) {
    const auto t = lowercase(s);
    if (t == "new")    return CsvOp::New;
    if (t == "cancel") return CsvOp::Cancel;
    if (t == "modify") return CsvOp::Modify;
    parse_error(line, "unknown op '" + std::string(s) + "'");
}

std::optional<Side> parse_side(std::string_view s, std::size_t line) {
    const auto t = lowercase(s);
    if (t == "-" || t.empty()) return std::nullopt;
    if (t == "buy")  return Side::Buy;
    if (t == "sell") return Side::Sell;
    parse_error(line, "unknown side '" + std::string(s) + "'");
}

std::optional<OrderType> parse_type(std::string_view s, std::size_t line) {
    const auto t = lowercase(s);
    if (t == "-" || t.empty()) return std::nullopt;
    if (t == "limit")      return OrderType::Limit;
    if (t == "market")     return OrderType::Market;
    if (t == "ioc")        return OrderType::Ioc;
    if (t == "fok")        return OrderType::Fok;
    if (t == "stop")       return OrderType::Stop;
    if (t == "stop_limit" || t == "stoplimit") return OrderType::StopLimit;
    parse_error(line, "unknown type '" + std::string(s) + "'");
}

// A CSV row's first non-comment line may be either data or a header. We only
// recognize a header when its `op` column is literally "op" — a looser check
// would silently swallow a malformed first row (e.g. a typo'd op token) as a
// header and produce zero parse errors on bad input.
bool looks_like_header(std::string_view op_field) noexcept {
    return lowercase(op_field) == "op";
}

InputMessage parse_csv_row(std::string_view (&f)[16], std::size_t n_fields,
                            std::size_t line) {
    if (n_fields < 9) {
        parse_error(line, "expected 9 comma-separated fields, got "
                          + std::to_string(n_fields));
    }
    // Field 0 (ts) and 1 (symbol) are accepted but ignored — see io.hpp.
    const auto op          = parse_op(f[2], line);
    const auto side_opt    = parse_side(f[3], line);
    const auto type_opt    = parse_type(f[4], line);
    const auto price       = parse_int<Price>(f[5], line, "price");
    const auto limit_price = parse_int<Price>(f[6], line, "limit_price");
    const auto qty         = parse_int<Quantity>(f[7], line, "qty");
    const auto order_id    = parse_int<OrderId>(f[8], line, "order_id");

    switch (op) {
        case CsvOp::New: {
            if (!side_opt) parse_error(line, "NEW requires side");
            if (!type_opt) parse_error(line, "NEW requires type");
            return NewOrder{
                .order_id    = order_id,
                .side        = *side_opt,
                .type        = *type_opt,
                .price       = price,
                .limit_price = limit_price,
                .qty         = qty,
            };
        }
        case CsvOp::Cancel:
            return CancelRequest{.order_id = order_id};
        case CsvOp::Modify:
            return ModifyRequest{
                .order_id  = order_id,
                .new_price = price,
                .new_qty   = qty,
            };
    }
    parse_error(line, "unreachable");
}

}  // namespace

// ===========================================================================
// CSV — input
// ===========================================================================

void stream_csv_messages(std::istream& is,
                          const std::function<void(const InputMessage&)>& cb) {
    std::string row;
    std::size_t line = 0;
    bool header_check_pending = true;
    while (std::getline(is, row)) {
        ++line;
        const auto trimmed = trim(std::string_view{row});
        if (trimmed.empty() || trimmed.front() == '#') continue;

        std::string_view fields[16]{};
        const auto n = split_csv(trimmed, fields);

        if (header_check_pending) {
            header_check_pending = false;
            if (n >= 3 && looks_like_header(fields[2])) {
                // First non-comment row was a header — skip it.
                continue;
            }
        }
        cb(parse_csv_row(fields, n, line));
    }
}

std::vector<InputMessage> read_csv_messages(std::istream& is) {
    std::vector<InputMessage> out;
    stream_csv_messages(is, [&](const InputMessage& m) { out.push_back(m); });
    return out;
}

// ===========================================================================
// CSV — output
// ===========================================================================

namespace {

constexpr std::string_view side_to_csv(Side s) noexcept {
    return s == Side::Buy ? "BUY" : "SELL";
}

constexpr std::string_view reject_reason_to_csv(RejectReason r) noexcept {
    switch (r) {
        case RejectReason::InvalidPrice:        return "InvalidPrice";
        case RejectReason::InvalidQuantity:     return "InvalidQuantity";
        case RejectReason::UnknownOrderId:      return "UnknownOrderId";
        case RejectReason::DuplicateOrderId:    return "DuplicateOrderId";
        case RejectReason::FokInsufficientQty:  return "FokInsufficientQty";
        case RejectReason::MarketNoLiquidity:   return "MarketNoLiquidity";
        case RejectReason::Unsupported:         return "Unsupported";
    }
    return "Unknown";
}

}  // namespace

CsvEventWriter::CsvEventWriter(std::ostream& os, bool emit_header)
    : os_(os), header_pending_(emit_header) {}

void CsvEventWriter::operator()(const Event& e) {
    if (header_pending_) {
        os_ << "seq,ts,kind,order_id,maker_order_id,price,qty,side,reason\n";
        header_pending_ = false;
    }
    std::visit([&](const auto& ev) {
        using T = std::decay_t<decltype(ev)>;
        if constexpr (std::is_same_v<T, Ack>) {
            os_ << ev.seq << ',' << ev.ts << ",ACK," << ev.order_id
                << ",0,0,0,-,-\n";
        } else if constexpr (std::is_same_v<T, Reject>) {
            os_ << ev.seq << ',' << ev.ts << ",REJECT," << ev.order_id
                << ",0,0,0,-," << reject_reason_to_csv(ev.reason) << '\n';
        } else if constexpr (std::is_same_v<T, Trade>) {
            os_ << ev.seq << ',' << ev.ts << ",TRADE," << ev.taker_order_id
                << ',' << ev.maker_order_id << ',' << ev.price << ',' << ev.qty
                << ',' << side_to_csv(ev.aggressor) << ",-\n";
        } else if constexpr (std::is_same_v<T, BookDelta>) {
            os_ << ev.seq << ',' << ev.ts << ",BOOK_DELTA,0,0,"
                << ev.price << ',' << ev.aggregate_qty << ','
                << side_to_csv(ev.side) << ",-\n";
        } else if constexpr (std::is_same_v<T, CancelAck>) {
            os_ << ev.seq << ',' << ev.ts << ",CANCEL_ACK," << ev.order_id
                << ",0,0,0,-,-\n";
        }
    }, e);
}

namespace {

constexpr std::string_view order_type_to_csv(OrderType t) noexcept {
    switch (t) {
        case OrderType::Limit:     return "LIMIT";
        case OrderType::Market:    return "MARKET";
        case OrderType::Ioc:       return "IOC";
        case OrderType::Fok:       return "FOK";
        case OrderType::Stop:      return "STOP";
        case OrderType::StopLimit: return "STOP_LIMIT";
    }
    return "LIMIT";
}

}  // namespace

CsvMessageWriter::CsvMessageWriter(std::ostream& os, bool emit_header)
    : os_(os), header_pending_(emit_header) {}

void CsvMessageWriter::operator()(const InputMessage& m) {
    if (header_pending_) {
        os_ << "ts,symbol,op,side,type,price,limit_price,qty,order_id\n";
        header_pending_ = false;
    }
    std::visit([&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, NewOrder>) {
            os_ << "0,-," << "NEW," << side_to_csv(v.side) << ','
                << order_type_to_csv(v.type) << ',' << v.price << ','
                << v.limit_price << ',' << v.qty << ',' << v.order_id << '\n';
        } else if constexpr (std::is_same_v<T, CancelRequest>) {
            os_ << "0,-,CANCEL,-,-,0,0,0," << v.order_id << '\n';
        } else if constexpr (std::is_same_v<T, ModifyRequest>) {
            os_ << "0,-,MODIFY,-,-," << v.new_price << ",0,"
                << v.new_qty << ',' << v.order_id << '\n';
        }
    }, m);
}

// ===========================================================================
// Binary — input
// ===========================================================================

namespace {

template <typename T>
bool read_pod(std::istream& is, T& out) {
    static_assert(std::is_trivially_copyable_v<T>);
    is.read(reinterpret_cast<char*>(&out), sizeof(T));
    return static_cast<std::size_t>(is.gcount()) == sizeof(T);
}

template <typename T>
void write_pod(std::ostream& os, const T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    os.write(reinterpret_cast<const char*>(&v), sizeof(T));
}

void read_and_check_header(std::istream& is, std::uint32_t expected_magic) {
    BinaryHeader h{};
    if (!read_pod(is, h)) binary_error("truncated header");
    if (h.magic != expected_magic) binary_error("bad magic");
    if (h.version != kFormatVersion) {
        binary_error("unsupported version " + std::to_string(h.version));
    }
}

InputMessage decode_binary_message(const BinaryMessage& m) {
    switch (m.op) {
        case kOpNew:
            return NewOrder{
                .order_id    = m.order_id,
                .side        = static_cast<Side>(m.side),
                .type        = static_cast<OrderType>(m.type),
                .price       = m.price,
                .limit_price = m.limit_price,
                .qty         = m.qty,
            };
        case kOpCancel:
            return CancelRequest{.order_id = m.order_id};
        case kOpModify:
            return ModifyRequest{
                .order_id  = m.order_id,
                .new_price = m.price,
                .new_qty   = m.qty,
            };
    }
    binary_error("unknown op tag " + std::to_string(m.op));
}

}  // namespace

void stream_binary_messages(std::istream& is,
                             const std::function<void(const InputMessage&)>& cb) {
    read_and_check_header(is, kMagicMessages);
    BinaryMessage m{};
    while (true) {
        is.read(reinterpret_cast<char*>(&m), sizeof(m));
        const auto n = static_cast<std::size_t>(is.gcount());
        if (n == 0 && is.eof()) return;
        if (n != sizeof(m)) binary_error("truncated message record");
        cb(decode_binary_message(m));
    }
}

std::vector<InputMessage> read_binary_messages(std::istream& is) {
    std::vector<InputMessage> out;
    stream_binary_messages(is, [&](const InputMessage& m) { out.push_back(m); });
    return out;
}

// ===========================================================================
// Binary — output
// ===========================================================================

BinaryEventWriter::BinaryEventWriter(std::ostream& os) : os_(os) {
    const BinaryHeader h{.magic = kMagicEvents, .version = kFormatVersion};
    write_pod(os_, h);
}

void BinaryEventWriter::operator()(const Event& e) {
    BinaryEventRecord r{};
    std::visit([&](const auto& ev) {
        using T = std::decay_t<decltype(ev)>;
        r.seq = ev.seq;
        r.ts  = ev.ts;
        if constexpr (std::is_same_v<T, Ack>) {
            r.kind     = kKindAck;
            r.order_id = ev.order_id;
        } else if constexpr (std::is_same_v<T, Reject>) {
            r.kind     = kKindReject;
            r.order_id = ev.order_id;
            r.reason   = static_cast<std::uint8_t>(ev.reason);
        } else if constexpr (std::is_same_v<T, Trade>) {
            r.kind           = kKindTrade;
            r.order_id       = ev.taker_order_id;
            r.maker_order_id = ev.maker_order_id;
            r.price          = ev.price;
            r.qty            = ev.qty;
            r.side           = static_cast<std::uint8_t>(ev.aggressor);
        } else if constexpr (std::is_same_v<T, BookDelta>) {
            r.kind  = kKindBookDelta;
            r.price = ev.price;
            r.qty   = ev.aggregate_qty;
            r.side  = static_cast<std::uint8_t>(ev.side);
        } else if constexpr (std::is_same_v<T, CancelAck>) {
            r.kind     = kKindCancelAck;
            r.order_id = ev.order_id;
        }
    }, e);
    write_pod(os_, r);
}

BinaryMessageWriter::BinaryMessageWriter(std::ostream& os) : os_(os) {
    const BinaryHeader h{.magic = kMagicMessages, .version = kFormatVersion};
    write_pod(os_, h);
}

void BinaryMessageWriter::operator()(const InputMessage& m) {
    BinaryMessage r{};
    std::visit([&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, NewOrder>) {
            r.op          = kOpNew;
            r.side        = static_cast<std::uint8_t>(v.side);
            r.type        = static_cast<std::uint8_t>(v.type);
            r.order_id    = v.order_id;
            r.price       = v.price;
            r.limit_price = v.limit_price;
            r.qty         = v.qty;
        } else if constexpr (std::is_same_v<T, CancelRequest>) {
            r.op       = kOpCancel;
            r.order_id = v.order_id;
        } else if constexpr (std::is_same_v<T, ModifyRequest>) {
            r.op       = kOpModify;
            r.order_id = v.order_id;
            r.price    = v.new_price;
            r.qty      = v.new_qty;
        }
    }, m);
    write_pod(os_, r);
}

// ===========================================================================
// End-of-run stats
// ===========================================================================

void EventCounter::operator()(const Event& e) noexcept {
    switch (e.index()) {
        case 0: ++s_.event_count_ack;        break;  // Ack
        case 1: ++s_.event_count_reject;     break;  // Reject
        case 2: ++s_.event_count_trade;      break;  // Trade
        case 3: ++s_.event_count_book_delta; break;  // BookDelta
        case 4: ++s_.event_count_cancel_ack; break;  // CancelAck
        default: break;
    }
}

void write_stats(std::ostream& os, const EndOfRunStats& s) {
    // Sorted keys so diffs across runs are stable.
    os << "engine_last_trade_price=";
    if (s.engine_stats.last_trade_price) os << *s.engine_stats.last_trade_price;
    else                                  os << "-";
    os << '\n';
    os << "engine_total_trade_count=" << s.engine_stats.total_trade_count << '\n';
    os << "engine_total_volume="      << s.engine_stats.total_volume      << '\n';
    os << "engine_vwap=";
    if (s.engine_stats.vwap) os << *s.engine_stats.vwap;
    else                      os << "-";
    os << '\n';
    os << "event_count_ack="          << s.event_count_ack        << '\n';
    os << "event_count_book_delta="   << s.event_count_book_delta << '\n';
    os << "event_count_cancel_ack="   << s.event_count_cancel_ack << '\n';
    os << "event_count_reject="       << s.event_count_reject     << '\n';
    os << "event_count_trade="        << s.event_count_trade      << '\n';
    os << "messages_processed="       << s.messages_processed     << '\n';

    const auto ns = static_cast<double>(s.wall_duration.count());
    os << "wall_duration_ns="         << s.wall_duration.count()  << '\n';
    if (s.wall_duration.count() > 0) {
        const auto throughput =
            static_cast<double>(s.messages_processed) * 1e9 / ns;
        os << "throughput_msgs_per_sec=" << throughput << '\n';
    } else {
        os << "throughput_msgs_per_sec=-\n";
    }
}

}  // namespace orderbook
