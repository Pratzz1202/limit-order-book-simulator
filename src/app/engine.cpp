#include "app/engine.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace {
const char* eventTypeToString(EventType t) {
    switch (t) {
    case EventType::ADD:
        return "ADD";
    case EventType::CANCEL:
        return "CANCEL";
    case EventType::MODIFY:
        return "MODIFY";
    case EventType::EXPIRE:
        return "EXPIRE";
    case EventType::AUCTION_OPEN:
        return "AUCTION_OPEN";
    case EventType::AUCTION_CLOSE:
        return "AUCTION_CLOSE";
    }
    return "UNKNOWN";
}

const char* statusToString(EventStatus s) {
    return (s == EventStatus::ACK) ? "ACK" : "REJECT";
}

// A fixed-width events.csv row. Fields default to empty, so a branch that only
// fills some columns still emits the full count and nothing shifts.
struct EventRow {
    std::string f[csv_schema::kEventsColumns];

    void set(size_t i, std::string v) { f[i] = std::move(v); }

    std::string str() const {
        std::string out;
        out.reserve(160);
        for (size_t i = 0; i < csv_schema::kEventsColumns; ++i) {
            if (i) out.push_back(',');
            out.append(f[i]);
        }
        return out;
    }
};
} // namespace

MatchingEngine::MatchingEngine(const EngineConfig& config, const RiskConfig& risk)
    : config_(config), risk_(risk, config.tickScale), parser_(config.tickScale) {
    auto maybe = EventParser::parseTimeSeconds(config_.sessionEnd);
    if (maybe) sessionEndSeconds_ = *maybe;
    priceDecimals_ = decimalsForTickScale(config_.tickScale);
}

std::string MatchingEngine::price(Price ticks) const {
    return formatPrice(ticks, config_.tickScale, priceDecimals_);
}

void MatchingEngine::setEventsCsvPath(const std::string& path) {
    if (!eventsWriter_ && !path.empty()) {
        eventsCsv_.open(path, csv_schema::kEvents);
    }
}

void MatchingEngine::setTradesCsvPath(const std::string& path) {
    tradesCsvPath_ = path;
    if (!tradesWriter_ && !path.empty()) {
        if (config_.asyncTradesQuotes) {
            if (!tradesAsync_)
                tradesAsync_ = std::make_unique<AsyncCsvWriter>(1 << 20, config_.asyncIoCapacity);
            tradesAsync_->open(path, csv_schema::kTrades);
        } else {
            tradesCsv_.open(path, csv_schema::kTrades);
        }
    }
    for (auto& [sym, sb] : books_)
        sb.sink->csv().setTradesWriter(tradesWriter());
}

CsvWriter* MatchingEngine::tradesWriter() {
    if (tradesWriter_) return tradesWriter_;
    if (tradesCsvPath_.empty()) return nullptr;
    return config_.asyncTradesQuotes ? static_cast<CsvWriter*>(tradesAsync_.get())
                                     : static_cast<CsvWriter*>(&tradesCsv_);
}

CsvWriter* MatchingEngine::quotesWriter() {
    if (quotesWriter_) return quotesWriter_;
    if (quotesCsvPath_.empty()) return nullptr;
    return config_.asyncTradesQuotes ? static_cast<CsvWriter*>(quotesAsync_.get())
                                     : static_cast<CsvWriter*>(&quotesCsv_);
}

void MatchingEngine::setQuotesCsvPath(const std::string& path) {
    quotesCsvPath_ = path;
    if (!quotesWriter_ && !path.empty()) {
        const std::string header = csv_schema::quotes(config_.quotesDepth);
        if (config_.asyncTradesQuotes) {
            if (!quotesAsync_)
                quotesAsync_ = std::make_unique<AsyncCsvWriter>(1 << 20, config_.asyncIoCapacity);
            quotesAsync_->open(path, header);
        } else {
            quotesCsv_.open(path, header);
        }
    }
    for (auto& [sym, sb] : books_)
        sb.sink->csv().setQuotesWriter(quotesWriter());
}

void MatchingEngine::setEventsCsvWriter(CsvWriter* writer) {
    eventsWriter_ = writer;
}

void MatchingEngine::setTradesCsvWriter(CsvWriter* writer) {
    tradesWriter_ = writer;
    for (auto& [sym, sb] : books_)
        sb.sink->csv().setTradesWriter(writer);
}

void MatchingEngine::setQuotesCsvWriter(CsvWriter* writer) {
    quotesWriter_ = writer;
    for (auto& [sym, sb] : books_)
        sb.sink->csv().setQuotesWriter(writer);
}

// Snapshot cadence and file creation are the application's business; the book
// only knows how to render itself into a stream.
void MatchingEngine::setSnapshotCadence(size_t everyN, const std::string& dir) {
    snapshotEvery_ = everyN;
    snapshotDir_ = dir;
    if (snapshotEvery_ > 0 && !snapshotDir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(snapshotDir_, ec);
    }
}

void MatchingEngine::setKeepTrades(bool keep) {
    keepTrades_ = keep;
    for (auto& [sym, sb] : books_)
        sb.book->setKeepTrades(keep);
}

void MatchingEngine::setQuoteOnEveryEvent(bool on) {
    quoteOnEveryEvent_ = on;
    for (auto& [sym, sb] : books_)
        sb.sink->csv().setQuoteOnEveryEvent(on);
}

// Periodic depth snapshot. The cadence, the directory and the filename are the
// application's concern; the book only renders itself into the stream.
void MatchingEngine::maybeWriteSnapshot(const OrderBook& book, const std::string& symbol) {
    if (snapshotEvery_ == 0 || snapshotDir_.empty()) return;
    if (book.tickCount() % snapshotEvery_ != 0) return;

    std::string safe = symbol;
    for (char& c : safe) {
        if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
    }
    std::ostringstream fn;
    fn << snapshotDir_ << "/snapshot_" << safe << "_" << std::setw(9) << std::setfill('0')
       << book.tickCount() << ".txt";
    std::ofstream out(fn.str());
    if (!out) throw std::runtime_error("cannot write snapshot: " + fn.str());
    book.dumpSnapshot(out);
}

EventResult MatchingEngine::processLine(const std::string& line) {
    if (nextSeq_ == std::numeric_limits<uint64_t>::max()) {
        throw std::overflow_error("engine sequence number overflow");
    }
    ++nextSeq_;
    ParseResult parsed = parser_.parseLine(line, nextSeq_, config_.defaultSymbol);
    if (!parsed.ok) {
        recordParseReject(nextSeq_, parsed.reason);
        EventResult r;
        r.status = EventStatus::REJECT;
        r.reason = parsed.reason;
        r.exec = ExecStatus::Rejected;
        return r;
    }
    return processEvent(parsed.event);
}

// Log a line that never became an event. Callers that parse themselves (the
// single-threaded runner, which parses outside the timed region so its latency
// samples are comparable to the sharded runner's) report rejects through here.
void MatchingEngine::recordParseReject(uint64_t seq, RejectReason reason) {
    ++stats_.totalEvents;
    nextSeq_ = std::max({nextSeq_, seq, stats_.totalEvents});
    if (reason == RejectReason::NONE) return; // blank line or comment
    ++stats_.parseRejects;
    CsvWriter* writer = eventsWriter_ ? eventsWriter_ : static_cast<CsvWriter*>(&eventsCsv_);
    if (writer && writer->isOpen()) {
        EventRow row;
        row.set(0, std::to_string(seq));
        row.set(3, "PARSE");
        row.set(4, "REJECT");
        row.set(5, toString(reason));
        writer->writeLine(row.str());
    }
}

EventResult MatchingEngine::processEvent(const EngineEvent& ev) {
    ++stats_.totalEvents;
    nextSeq_ = std::max({nextSeq_, ev.seq, stats_.totalEvents});
    auto& symbolBook = bookFor(ev.symbol);
    OrderBook& book = *symbolBook.book;
    symbolBook.sink->csv().setSeq(ev.seq);
    Order addOrderCopy;
    bool hasAddOrder = false;

    if (ev.type == EventType::ADD || ev.type == EventType::CANCEL || ev.type == EventType::MODIFY) {
        const std::string& owner =
            (ev.type == EventType::ADD) ? ev.order.owner : book.ownerOf(ev.targetId);
        risk_.noteOrderAction(owner);
    }

    if (ev.timestampSeconds >= 0) {
        auto expired = book.expireOrders(ev.timestampSeconds, ev.timestamp);
        for (int id : expired) {
            ++stats_.expiries;
            CsvWriter* writer = eventsWriter_ ? eventsWriter_ : static_cast<CsvWriter*>(&eventsCsv_);
            if (writer && writer->isOpen()) {
                EventRow row;
                row.set(0, std::to_string(ev.seq));
                row.set(1, ev.timestamp);
                row.set(2, ev.symbol);
                row.set(3, "EXPIRE");
                row.set(4, "ACK");
                row.set(5, "NONE");
                row.set(6, std::to_string(id));
                writer->writeLine(row.str());
            }
        }
    }

    EventResult result{EventStatus::ACK, RejectReason::NONE};
    auto reject = [&](RejectReason why) {
        result.status = EventStatus::REJECT;
        result.reason = why;
        result.exec = ExecStatus::Rejected;
    };
    auto admit = [&](const Order& order) {
        const auto why = risk_.check(book, order);
        if (why == RejectReason::NONE) return;
        if (why == RejectReason::SELF_TRADE)
            ++stats_.selfTradeRejects;
        else if (why == RejectReason::RISK_OTR_OWNER)
            ++stats_.otrOwnerRejects;
        else
            ++stats_.riskRejects;
        reject(why);
    };

    if (ev.type == EventType::ADD) {
        Order o = ev.order;
        o.timestamp = ev.timestamp;
        hasAddOrder = true;
        const int origQty = o.quantity;
        if (o.pegType != PegType::NONE) {
            auto priceTicks = book.computePegPrice(o.side, o.pegType, o.pegOffsetTicks);
            if (!priceTicks || o.type != OrderType::LIMIT)
                reject(RejectReason::INVALID_PEG);
            else
                o.priceTicks = *priceTicks;
        }
        if (result.status == EventStatus::ACK) admit(o);
        if (result.status == EventStatus::ACK) {
            if (o.tif == TimeInForce::DAY) {
                if (sessionEndSeconds_ < 0 || ev.timestampSeconds >= sessionEndSeconds_)
                    reject(RejectReason::SESSION_END_INVALID);
                else
                    o.expirySeconds = sessionEndSeconds_;
            } else if (o.tif == TimeInForce::GTD) {
                if (o.expirySeconds < 0) {
                    reject(RejectReason::INVALID_GTD);
                } else if (sessionEndSeconds_ >= 0 && o.expirySeconds > sessionEndSeconds_) {
                    reject(RejectReason::INVALID_GTD);
                } else if (ev.timestampSeconds >= 0 && o.expirySeconds <= ev.timestampSeconds) {
                    reject(RejectReason::INVALID_GTD);
                }
            }
        }

        if (result.status == EventStatus::ACK) {
            auto res = book.addOrder(o);
            if (!res.ok()) {
                result = {EventStatus::REJECT, res.reject, res.status, CancelReason::NONE, 0, 0};
            } else {
                result.exec = res.status;
                result.cancel = res.cancel;
                result.filledQty = res.filledQty;
                if (res.status == ExecStatus::CanceledUnfilled) {
                    result.canceledQty = origQty - res.filledQty;
                    ++stats_.canceledUnfilled;
                }
            }
        }
        o.quantity = origQty;
        addOrderCopy = o;

        if (result.status == EventStatus::ACK)
            ++stats_.addAck;
        else
            ++stats_.addReject;
    } else if (ev.type == EventType::CANCEL) {
        auto res = book.cancelOrder(ev.targetId, ev.timestamp);
        if (!res.ok()) {
            result.status = EventStatus::REJECT;
            result.reason = res.reject;
        }
        result.exec = res.status;
        if (result.status == EventStatus::ACK)
            ++stats_.cancelAck;
        else
            ++stats_.cancelReject;
    } else if (ev.type == EventType::MODIFY) {
        // Check the proposed replacement while the original still has its queue position.
        auto side = book.sideOf(ev.targetId);
        if (!side) {
            reject(RejectReason::UNKNOWN_ID);
        } else {
            Order replacement(ev.targetId, ev.timestamp, *side, OrderType::LIMIT, TimeInForce::GTC,
                              ev.newPriceTicks, ev.newQty, book.ownerOf(ev.targetId));
            admit(replacement);
            if (result.status == EventStatus::ACK) {
                auto res = book.modifyOrder(ev.targetId, ev.newPriceTicks, ev.newQty, ev.timestamp);
                if (!res.ok()) reject(res.reject);
                result.exec = res.status;
                result.filledQty = res.filledQty;
            }
        }
        if (result.status == EventStatus::ACK)
            ++stats_.modifyAck;
        else
            ++stats_.modifyReject;
    } else if (ev.type == EventType::AUCTION_OPEN) {
        book.setAuctionMode(true);
    } else if (ev.type == EventType::AUCTION_CLOSE) {
        book.runAuction(ev.timestamp);
        book.setAuctionMode(false);
    }

    if (result.status == EventStatus::ACK) {
        book.onTick(ev.timestamp);
        maybeWriteSnapshot(book, ev.symbol);
    }

    CsvWriter* writer = eventsWriter_ ? eventsWriter_ : static_cast<CsvWriter*>(&eventsCsv_);
    if (writer && writer->isOpen()) {
        const Order& o = hasAddOrder ? addOrderCopy : ev.order;

        EventRow row;
        row.set(0, std::to_string(ev.seq));
        row.set(1, ev.timestamp);
        row.set(2, ev.symbol);
        row.set(3, eventTypeToString(ev.type));
        row.set(4, statusToString(result.status));
        row.set(5, toString(result.reason));

        if (ev.type == EventType::ADD) {
            row.set(6, std::to_string(o.id));
            row.set(7, o.side == OrderSide::BUY ? "BUY" : "SELL");
            if (o.type == OrderType::LIMIT) row.set(8, price(o.priceTicks));
            row.set(9, std::to_string(o.quantity));
        } else if (ev.type == EventType::CANCEL) {
            row.set(6, std::to_string(ev.targetId));
        } else if (ev.type == EventType::MODIFY) {
            row.set(6, std::to_string(ev.targetId));
            row.set(10, price(ev.newPriceTicks));
            row.set(11, std::to_string(ev.newQty));
        }
        writer->writeLine(row.str());

        // Log the unfilled portion of an accepted IOC, FOK or market order.
        if (result.exec == ExecStatus::CanceledUnfilled) {
            EventRow term;
            term.set(0, std::to_string(ev.seq));
            term.set(1, ev.timestamp);
            term.set(2, ev.symbol);
            term.set(3, "CANCEL");
            term.set(4, "ACK");
            term.set(5, toString(result.cancel));
            term.set(6, std::to_string(o.id));
            term.set(7, o.side == OrderSide::BUY ? "BUY" : "SELL");
            if (o.type == OrderType::LIMIT) term.set(8, price(o.priceTicks));
            term.set(9, std::to_string(result.canceledQty));
            writer->writeLine(term.str());
        }
    }

    if (config_.invariantCheckEvery > 0 && (ev.seq % config_.invariantCheckEvery) == 0) {
        std::string err;
        if (!book.checkInvariants(&err)) {
            throw std::logic_error("invariant failure for " + ev.symbol + ": " + err);
        }
    }

    return result;
}

MatchingEngine::SymbolBook& MatchingEngine::bookFor(const std::string& symbol) {
    auto it = books_.find(symbol);
    if (it != books_.end()) return it->second;

    Price minTicks = config_.ladderMinTicks;
    Price maxTicks = config_.ladderMaxTicks;
    if (config_.backend == BookBackend::LADDER) {
        auto rit = config_.ladderRanges.find(symbol);
        if (rit != config_.ladderRanges.end()) {
            minTicks = rit->second.first;
            maxTicks = rit->second.second;
        }
    }

    SymbolBook sb;
    // The sink is created first and outlives the book, which borrows it.
    sb.sink = std::make_unique<BookSink>(symbol, config_.tickScale, config_.quotesDepth, risk_);
    sb.sink->csv().setTradesWriter(tradesWriter());
    sb.sink->csv().setQuotesWriter(quotesWriter());
    sb.sink->csv().setQuoteOnEveryEvent(quoteOnEveryEvent_);

    sb.book = std::make_unique<OrderBook>(config_.tickScale, config_.backend, minTicks, maxTicks,
                                          config_.orderPoolBytes, config_.orderPoolOrders);
    sb.book->setEventSink(*sb.sink);
    sb.book->setKeepTrades(keepTrades_);

    auto inserted = books_.emplace(symbol, std::move(sb));
    return inserted.first->second;
}

OrderBook* MatchingEngine::findBook(const std::string& symbol) {
    auto it = books_.find(symbol);
    if (it == books_.end()) return nullptr;
    return it->second.book.get();
}
