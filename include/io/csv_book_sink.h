#ifndef CSV_BOOK_SINK_H
#define CSV_BOOK_SINK_H

#include "domain/book_events.h"
#include "domain/price_format.h"
#include "io/buffered_writer.h"
#include "io/csv_schema.h"

#include <string>

// Renders book events as trades.csv / quotes.csv rows.
//
// This is where the formatting, the sequence number, the symbol and the
// quote-change policy live -- all of which used to sit inside OrderBook.
//
// Lifetime: the writers are borrowed, not owned. They must outlive the sink,
// and the sink must outlive the book it is attached to. The engine owns all
// three and constructs them in that order.
class CsvBookSink : public BookEventSink {
public:
    CsvBookSink(std::string symbol, int64_t tickScale, size_t quotesDepth)
        : symbol_(std::move(symbol)), tickScale_(tickScale), decimals_(decimalsForTickScale(tickScale)),
          depth_(quotesDepth < 1 ? 1 : quotesDepth) {}

    void setTradesWriter(CsvWriter* w) { trades_ = w; }
    void setQuotesWriter(CsvWriter* w) { quotes_ = w; }

    // Emit a quote row on every event rather than only when top-of-book moves.
    void setQuoteOnEveryEvent(bool on) { quoteOnEveryEvent_ = on; }

    // The feed sequence number stamped onto subsequent rows.
    void setSeq(uint64_t seq) { seq_ = seq; }

    size_t depthWanted() const override { return depth_; }
    void onTrade(const TradeEvent& ev) override;
    void onQuote(const QuoteEvent& ev) override;

private:
    friend class Checkpoint;
    std::string symbol_;
    int64_t tickScale_{100};
    int decimals_{2};
    size_t depth_{1};
    uint64_t seq_{0};
    bool quoteOnEveryEvent_{false};

    CsvWriter* trades_{nullptr};
    CsvWriter* quotes_{nullptr};

    // Last emitted top of book, for change detection.
    bool hadBid_{false};
    bool hadAsk_{false};
    Price lastBid_{0};
    Price lastAsk_{0};
    int64_t lastBidQty_{0};
    int64_t lastAskQty_{0};

    std::string line_; // reused across rows
};

#endif // CSV_BOOK_SINK_H
