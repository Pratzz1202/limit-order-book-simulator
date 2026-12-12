#ifndef CSV_SCHEMA_H
#define CSV_SCHEMA_H

#include <cstddef>
#include <string>

// CSV headers shared by the single-threaded and sharded runners.

namespace csv_schema {

// Rows written by CsvBookSink::onTrade().
inline constexpr const char* kTrades = "seq,symbol,timestamp,price,qty,buy_id,sell_id";

// Rows written by MatchingEngine::processEvent(). Every branch must emit
// exactly this many fields -- see kEventsColumns.
inline constexpr const char* kEvents =
    "seq,timestamp,symbol,event,status,reason,order_id,side,price,qty,new_price,new_qty";
inline constexpr size_t kEventsColumns = 12;

// Rows written by the latency probe in main().
inline constexpr const char* kLatency = "seq,ns";

// Rows written by CsvBookSink::onQuote(). Level 1 lives in the
// best_bid/best_ask columns; levels 2..depth are appended in
// (bid_px, bid_qty, ask_px, ask_qty) order.
inline std::string quotes(size_t depth) {
    std::string header = "seq,symbol,timestamp,best_bid,bid_qty,best_ask,ask_qty,spread,mid";
    for (size_t i = 2; i <= depth; ++i) {
        const std::string n = std::to_string(i);
        header += ",bid" + n + ",bid" + n + "_qty,ask" + n + ",ask" + n + "_qty";
    }
    return header;
}

} // namespace csv_schema

#endif // CSV_SCHEMA_H
