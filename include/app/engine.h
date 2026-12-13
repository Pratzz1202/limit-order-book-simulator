#ifndef ENGINE_H
#define ENGINE_H

#include "app/risk_engine.h"
#include "domain/engine_types.h"
#include "domain/orderbook.h"
#include "domain/price_format.h"
#include "feed/parser.h"
#include "io/async_writer.h"
#include "io/buffered_writer.h"
#include "io/csv_book_sink.h"
#include "io/csv_schema.h"
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

struct EngineConfig {
    int64_t tickScale{100};
    std::string sessionEnd{"16:00:00"};
    std::string defaultSymbol{"DEFAULT"};
    size_t invariantCheckEvery{0};
    size_t quotesDepth{1};
    BookBackend backend{BookBackend::MAP};
    Price ladderMinTicks{0};
    Price ladderMaxTicks{0};
    std::unordered_map<std::string, std::pair<Price, Price>> ladderRanges;
    size_t orderPoolBytes{0};
    size_t orderPoolOrders{0};
    bool asyncTradesQuotes{false};
    size_t asyncIoCapacity{1 << 16};
};

struct EngineStats {
    uint64_t totalEvents{0};
    uint64_t parseRejects{0};
    uint64_t addAck{0};
    uint64_t addReject{0};
    uint64_t cancelAck{0};
    uint64_t cancelReject{0};
    uint64_t modifyAck{0};
    uint64_t modifyReject{0};
    uint64_t expiries{0};
    uint64_t selfTradeRejects{0};
    uint64_t riskRejects{0};
    uint64_t otrOwnerRejects{0};
    uint64_t canceledUnfilled{0}; // accepted, then killed for want of liquidity
};

class MatchingEngine {
public:
    explicit MatchingEngine(const EngineConfig& config, const RiskConfig& risk);

    EventResult processLine(const std::string& line);
    EventResult processEvent(const EngineEvent& ev);
    void recordParseReject(uint64_t seq, RejectReason reason);

    void setEventsCsvPath(const std::string& path);
    void setTradesCsvPath(const std::string& path);
    void setQuotesCsvPath(const std::string& path);
    void setEventsCsvWriter(CsvWriter* writer);
    void setTradesCsvWriter(CsvWriter* writer);
    void setQuotesCsvWriter(CsvWriter* writer);
    void setSnapshotCadence(size_t everyN, const std::string& dir);
    void setKeepTrades(bool keep);
    void setQuoteOnEveryEvent(bool on);

    const EngineStats& stats() const { return stats_; }
    OrderBook* findBook(const std::string& symbol);

    // Number of distinct symbols this engine has seen (one book per symbol).
    size_t symbolCount() const { return books_.size(); }

private:
    friend class Checkpoint;
    EngineConfig config_;
    RiskEngine risk_;
    EventParser parser_;
    uint64_t nextSeq_{0};
    int64_t sessionEndSeconds_{-1};

    // Fans one book's output out to everything that cares: the CSV writer, and
    // the risk engine, which needs to see fills to maintain order-to-trade
    // ratios. Adding another consumer (a market-data encoder, a PnL tracker) is
    // another member here, not a change to the book.
    class BookSink final : public BookEventSink {
    public:
        BookSink(std::string symbol, int64_t tickScale, size_t depth, RiskEngine& risk)
            : csv_(std::move(symbol), tickScale, depth), risk_(&risk) {}

        CsvBookSink& csv() { return csv_; }

        size_t depthWanted() const override { return csv_.depthWanted(); }
        void onQuote(const QuoteEvent& ev) override { csv_.onQuote(ev); }
        void onTrade(const TradeEvent& ev) override {
            risk_->noteTrades(std::string(ev.buyOwner), std::string(ev.sellOwner));
            csv_.onTrade(ev);
        }

    private:
        CsvBookSink csv_;
        RiskEngine* risk_;
    };

    // The book borrows its sink. Declare the sink first so it outlives the book.
    struct SymbolBook {
        std::unique_ptr<BookSink> sink;
        std::unique_ptr<OrderBook> book;
    };
    std::unordered_map<std::string, SymbolBook> books_;

    BufferedCsvWriter eventsCsv_;
    CsvWriter* eventsWriter_{nullptr};
    std::string tradesCsvPath_;
    std::string quotesCsvPath_;
    std::string snapshotDir_;
    size_t snapshotEvery_{0};
    bool keepTrades_{false};
    bool quoteOnEveryEvent_{false};
    BufferedCsvWriter tradesCsv_;
    BufferedCsvWriter quotesCsv_;
    std::unique_ptr<AsyncCsvWriter> tradesAsync_;
    std::unique_ptr<AsyncCsvWriter> quotesAsync_;
    CsvWriter* tradesWriter_{nullptr};
    CsvWriter* quotesWriter_{nullptr};

    EngineStats stats_;
    int priceDecimals_{2};

    SymbolBook& bookFor(const std::string& symbol);
    void maybeWriteSnapshot(const OrderBook& book, const std::string& symbol);
    CsvWriter* tradesWriter();
    CsvWriter* quotesWriter();

    // Locale-independent tick -> decimal string for CSV output.
    std::string price(Price ticks) const;
};

#endif // ENGINE_H
