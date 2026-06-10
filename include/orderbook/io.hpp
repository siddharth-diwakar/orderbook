#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <vector>

#include "orderbook/engine.hpp"
#include "orderbook/events.hpp"
#include "orderbook/snapshot.hpp"

// PRD §9 — input/output formats.
//
// Both formats are versioned. Binary is the production wire format (packed,
// little-endian, fixed-size records); CSV is the ergonomic format for hand-
// authored fixtures, replay analysis, and the CLI driver.
//
// CSV row schema (one row per input message):
//
//     ts,symbol,op,side,type,price,limit_price,qty,order_id
//
//   * ts        — int64 ns since epoch. Accepted, IGNORED for ordering (PRD §6.3).
//   * symbol    — string. v1 is single-symbol; ignored but parsed.
//   * op        — NEW | CANCEL | MODIFY
//   * side      — BUY | SELL | "-"  ("-" for CANCEL/MODIFY)
//   * type      — LIMIT | MARKET | IOC | FOK | STOP | STOP_LIMIT | "-"
//   * price     — int64 ticks (0 if not applicable)
//   * limit_price — int64 ticks (only meaningful for STOP_LIMIT)
//   * qty       — uint64 (0 for CANCEL)
//   * order_id  — uint64
//
// Comments (#) and blank lines are skipped. The first non-comment row may be
// either a header (any field starts with a letter) or a data row. Header rows
// are detected and skipped automatically.

namespace orderbook {

// ---------------------------------------------------------------------------
// CSV — input
// ---------------------------------------------------------------------------

// Streaming reader: invokes `cb` once per parsed message. Throws std::runtime_error
// with line number on the first malformed row.
void stream_csv_messages(std::istream& is,
                         const std::function<void(const InputMessage&)>& cb);

// Convenience: fully materialize the input file into a vector.
[[nodiscard]] std::vector<InputMessage> read_csv_messages(std::istream& is);

// ---------------------------------------------------------------------------
// CSV — output
// ---------------------------------------------------------------------------

// Writes events as one CSV row each. Use as an EventSink directly:
//     CsvEventWriter writer(file);
//     engine.set_event_sink([&writer](const Event& e) { writer(e); });
//
// Output columns:
//     seq,ts,kind,order_id,maker_order_id,price,qty,side,reason
//
// kind   ∈ ACK,REJECT,TRADE,BOOK_DELTA,CANCEL_ACK
// side   ∈ BUY,SELL,- (set for TRADE.aggressor and BOOK_DELTA.side; "-" otherwise)
// reason ∈ the RejectReason enum names, or "-"
//
// The header row is written on the first call by default.
class CsvEventWriter {
public:
    explicit CsvEventWriter(std::ostream& os, bool emit_header = true);

    CsvEventWriter(const CsvEventWriter&)            = delete;
    CsvEventWriter& operator=(const CsvEventWriter&) = delete;

    void operator()(const Event& e);

private:
    std::ostream& os_;
    bool          header_pending_;
};

// Writes input messages back out as CSV rows in the same schema the readers
// accept. Useful for the workload generator CLI (orderbook-gen) and for
// reformatting binary inputs to text.
class CsvMessageWriter {
public:
    explicit CsvMessageWriter(std::ostream& os, bool emit_header = true);

    CsvMessageWriter(const CsvMessageWriter&)            = delete;
    CsvMessageWriter& operator=(const CsvMessageWriter&) = delete;

    void operator()(const InputMessage& m);

private:
    std::ostream& os_;
    bool          header_pending_;
};

// ---------------------------------------------------------------------------
// Binary — input
// ---------------------------------------------------------------------------

// Reads the file header (magic + version) and validates it before streaming
// each fixed-size message record into `cb`. Throws on bad magic, unsupported
// version, or truncated record.
void stream_binary_messages(std::istream& is,
                            const std::function<void(const InputMessage&)>& cb);

[[nodiscard]] std::vector<InputMessage> read_binary_messages(std::istream& is);

// ---------------------------------------------------------------------------
// Binary — output
// ---------------------------------------------------------------------------

// Writes the file header in the constructor; subsequent operator() calls emit
// one fixed-size record per event.
class BinaryEventWriter {
public:
    explicit BinaryEventWriter(std::ostream& os);

    BinaryEventWriter(const BinaryEventWriter&)            = delete;
    BinaryEventWriter& operator=(const BinaryEventWriter&) = delete;

    void operator()(const Event& e);

private:
    std::ostream& os_;
};

// Writes input messages as fixed-size binary records preceded by the input
// file header (ORDB magic). Symmetric counterpart to stream_binary_messages.
class BinaryMessageWriter {
public:
    explicit BinaryMessageWriter(std::ostream& os);

    BinaryMessageWriter(const BinaryMessageWriter&)            = delete;
    BinaryMessageWriter& operator=(const BinaryMessageWriter&) = delete;

    void operator()(const InputMessage& m);

private:
    std::ostream& os_;
};

// ---------------------------------------------------------------------------
// End-of-run stats — PRD §9.2
// ---------------------------------------------------------------------------

// Aggregated summary the CLI driver writes to its --stats output. Includes
// engine state (Stats), event counts by type, message counts, and wall-clock
// elapsed time. Latency histograms are out of scope for chunk 8 — they live
// with the benchmark harness.
struct EndOfRunStats {
    Stats                    engine_stats{};
    std::uint64_t            messages_processed{0};
    std::uint64_t            event_count_ack{0};
    std::uint64_t            event_count_reject{0};
    std::uint64_t            event_count_trade{0};
    std::uint64_t            event_count_book_delta{0};
    std::uint64_t            event_count_cancel_ack{0};
    std::chrono::nanoseconds wall_duration{0};
};

// EventSink-callable that just counts events by variant index. Compose with
// a CsvEventWriter or BinaryEventWriter when you need both side effects.
class EventCounter {
public:
    void operator()(const Event& e) noexcept;

    [[nodiscard]] const EndOfRunStats& snapshot() const noexcept { return s_; }
    [[nodiscard]] EndOfRunStats&       snapshot()       noexcept { return s_; }

private:
    EndOfRunStats s_;
};

// Writes the summary as `key=value` lines, sorted for stable diffs.
void write_stats(std::ostream& os, const EndOfRunStats& s);

}  // namespace orderbook
