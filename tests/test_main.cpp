#include "app/checkpoint.h"
#include "app/engine.h"
#include "domain/book_events.h"
#include "domain/price_format.h"
#include "runtime/sharded_runner.h"
#include "runtime/spsc_queue.h"
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

static_assert(!std::is_copy_constructible_v<OrderBook>,
              "OrderBook holds internal iterators and must not be copied");
static_assert(!std::is_copy_assignable_v<OrderBook>,
              "OrderBook holds internal iterators and must not be copy-assigned");

struct TestCase {
    const char* name;
    void (*fn)();
};

static std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

#define TEST_CASE(name)                                                                                 \
    static void name();                                                                                 \
    static Registrar name##_reg(#name, &name);                                                          \
    static void name()

#define REQUIRE(cond)                                                                                   \
    do {                                                                                                \
        if (!(cond)) {                                                                                  \
            throw std::runtime_error(std::string("REQUIRE failed: ") + #cond + " (" __FILE__ ":" +      \
                                     std::to_string(__LINE__) + ")");                                   \
        }                                                                                               \
    } while (0)

#define REQUIRE_EQ(a, b)                                                                                \
    do {                                                                                                \
        auto va_ = (a);                                                                                 \
        auto vb_ = (b);                                                                                 \
        if (!(va_ == vb_)) {                                                                            \
            std::ostringstream os_;                                                                     \
            os_ << "REQUIRE_EQ failed: " #a " == " #b " (" << va_ << " vs " << vb_                      \
                << ") (" __FILE__ ":" << __LINE__ << ")";                                               \
            throw std::runtime_error(os_.str());                                                        \
        }                                                                                               \
    } while (0)

// ---------------------------------------------------------------- helpers

// Split a CSV line into fields, keeping empty ones.
static std::vector<std::string> splitCsv(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : line) {
        if (c == ',') {
            out.push_back(cur);
            cur.clear();
        } else
            cur.push_back(c);
    }
    out.push_back(cur);
    return out;
}

static std::vector<std::string> readLines(const std::string& path) {
    std::vector<std::string> out;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) out.push_back(line);
    }
    return out;
}

// ---------------------------------------------------------------- matching

TEST_CASE(test_basic_match) {
    OrderBook book(100);
    book.setKeepTrades(true);
    Order buy(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order sell(2, "09:30:01", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 5);
    REQUIRE(book.addOrder(buy).ok());
    REQUIRE(book.addOrder(sell).ok());
    REQUIRE_EQ(book.stats().trades, 1u);
    double ask = 0;
    int aq = 0;
    REQUIRE(book.bestAsk(ask, aq) == false); // no ask after match
    double bid = 0;
    int bq = 0;
    REQUIRE(book.bestBid(bid, bq));
    REQUIRE_EQ(bq, 5);
}

TEST_CASE(test_maker_price_rule) {
    // Aggressor crossing through a better-priced maker trades at the MAKER's
    // price, not its own limit.
    OrderBook book(100);
    book.setKeepTrades(true);
    Order rest(1, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    REQUIRE(book.addOrder(rest).ok());
    Order aggr(2, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10050, 10);
    auto r = book.addOrder(aggr);
    REQUIRE(r.status == ExecStatus::Filled);
    REQUIRE_EQ(r.filledQty, 10);
    REQUIRE_EQ(r.avgPxTicks, 10000); // maker price
    REQUIRE_EQ(book.trades().back().priceTicks, 10000);
}

TEST_CASE(test_price_time_priority) {
    // Same price: earlier order fills first.
    OrderBook book(100);
    book.setKeepTrades(true);
    Order first(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 5);
    Order second(2, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 5);
    REQUIRE(book.addOrder(first).ok());
    REQUIRE(book.addOrder(second).ok());
    Order sell(3, "09:30:02", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 5);
    REQUIRE(book.addOrder(sell).ok());
    REQUIRE_EQ(book.trades().back().buyId, 1);
}

// ------------------------------------------------- time-in-force semantics

TEST_CASE(test_ioc_partial_fill_is_accepted_and_remainder_killed) {
    // An IOC that trades some and cannot trade the rest was ACCEPTED. It must
    // not be reported as a reject, and the killed remainder must be visible.
    OrderBook book(100);
    Order sell(1, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10100, 4);
    REQUIRE(book.addOrder(sell).ok());
    Order ioc(2, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::IOC, 10100, 10);
    auto r = book.addOrder(ioc);
    REQUIRE(r.ok()); // accepted, not rejected
    REQUIRE(r.status == ExecStatus::CanceledUnfilled);
    REQUIRE(r.cancel == CancelReason::NO_LIQUIDITY);
    REQUIRE_EQ(r.filledQty, 4);
    REQUIRE(r.reject == RejectReason::NONE);
    REQUIRE(!book.hasOrder(2)); // remainder did not rest
}

TEST_CASE(test_ioc_zero_fill_takes_same_path_as_partial) {
    // The zero-fill case must be reported identically to the partial case --
    // that symmetry is the whole point of separating exec status from reject.
    OrderBook book(100);
    Order sell(1, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10100, 4);
    REQUIRE(book.addOrder(sell).ok());
    Order ioc(2, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::IOC, 9000, 10);
    auto r = book.addOrder(ioc);
    REQUIRE(r.ok());
    REQUIRE(r.status == ExecStatus::CanceledUnfilled);
    REQUIRE(r.cancel == CancelReason::NO_LIQUIDITY);
    REQUIRE_EQ(r.filledQty, 0);
}

TEST_CASE(test_fok_all_or_nothing_emits_no_partial_trades) {
    // A FOK that cannot fill in full must emit ZERO trades -- the trial match
    // has to be non-mutating, not fill-then-roll-back.
    OrderBook book(100);
    book.setKeepTrades(true);
    Order sell(1, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10100, 5);
    REQUIRE(book.addOrder(sell).ok());
    Order fok(2, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::FOK, 10100, 10);
    auto r = book.addOrder(fok);
    REQUIRE(r.ok());
    REQUIRE(r.status == ExecStatus::CanceledUnfilled);
    REQUIRE_EQ(r.filledQty, 0);
    REQUIRE_EQ(book.stats().trades, 0u);
    REQUIRE(book.trades().empty());
    // resting liquidity untouched
    double ask = 0;
    int aq = 0;
    REQUIRE(book.bestAsk(ask, aq));
    REQUIRE_EQ(aq, 5);
}

TEST_CASE(test_fok_fills_when_liquidity_suffices) {
    OrderBook book(100);
    Order sell(1, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10100, 10);
    REQUIRE(book.addOrder(sell).ok());
    Order fok(2, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::FOK, 10100, 10);
    auto r = book.addOrder(fok);
    REQUIRE(r.status == ExecStatus::Filled);
    REQUIRE_EQ(r.filledQty, 10);
}

TEST_CASE(test_resting_and_filled_are_distinguishable) {
    // A fully filled aggressive order and a resting order must not report the
    // same status.
    OrderBook book(100);
    Order rest(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    auto rr = book.addOrder(rest);
    REQUIRE(rr.status == ExecStatus::Resting);
    REQUIRE_EQ(rr.filledQty, 0);

    Order hit(2, "09:30:01", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    auto hr = book.addOrder(hit);
    REQUIRE(hr.status == ExecStatus::Filled);

    Order partial(3, "09:30:02", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    REQUIRE(book.addOrder(partial).ok());
    Order takeSome(4, "09:30:03", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 25);
    auto pr = book.addOrder(takeSome);
    REQUIRE(pr.status == ExecStatus::Resting); // partially filled, remainder rests
    REQUIRE_EQ(pr.filledQty, 10);
}

TEST_CASE(test_market_order_on_empty_book_is_accepted_then_killed) {
    // Not a reject: the message was fine, there was simply no counterparty.
    OrderBook book(100);
    Order mkt(1, "09:30:00", OrderSide::BUY, OrderType::MARKET, TimeInForce::GTC, 0, 10);
    auto r = book.addOrder(mkt);
    REQUIRE(r.ok());
    REQUIRE(r.status == ExecStatus::CanceledUnfilled);
    REQUIRE(r.cancel == CancelReason::NO_LIQUIDITY);
    REQUIRE(!book.hasOrder(1)); // a market order must never rest
}

TEST_CASE(test_reject_never_carries_fills) {
    // Invariant: status == Rejected implies filledQty == 0.
    OrderBook book(100);
    Order bad(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 0);
    auto r = book.addOrder(bad);
    REQUIRE(r.status == ExecStatus::Rejected);
    REQUIRE_EQ(r.filledQty, 0);
    REQUIRE(r.reject == RejectReason::INVALID_QTY);
    REQUIRE(r.cancel == CancelReason::NONE);
}

TEST_CASE(test_market_order_with_risk_disabled_still_reaches_book) {
    // Regression: riskCheck used to compute a notional price unconditionally
    // and reject market orders against an empty book even with every limit off.
    EngineConfig cfg;
    RiskConfig risk; // all limits disabled
    MatchingEngine engine(cfg, risk);
    auto res = engine.processLine("09:30:00 MARKET BUY 10 id=1");
    REQUIRE(res.status == EventStatus::ACK);
    REQUIRE(res.exec == ExecStatus::CanceledUnfilled);
    REQUIRE(res.cancel == CancelReason::NO_LIQUIDITY);
}

// -------------------------------------------------------- modify / expiry

TEST_CASE(test_modify_priority_retain_on_reduce) {
    OrderBook book(100);
    book.setKeepTrades(true);
    Order o1(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order o2(2, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    REQUIRE(book.addOrder(o1).ok());
    REQUIRE(book.addOrder(o2).ok());
    REQUIRE(book.modifyOrder(1, 10000, 5, "09:30:01").ok());
    Order sell(3, "09:30:02", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 5);
    REQUIRE(book.addOrder(sell).ok());
    REQUIRE(!book.trades().empty());
    REQUIRE_EQ(book.trades().back().buyId, 1);
}

TEST_CASE(test_modify_price_loses_priority) {
    // Re-pricing must send the order to the back of the new level.
    OrderBook book(100);
    book.setKeepTrades(true);
    Order o1(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order o2(2, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 9900, 10);
    REQUIRE(book.addOrder(o1).ok());
    REQUIRE(book.addOrder(o2).ok());
    REQUIRE(book.modifyOrder(2, 10000, 10, "09:30:01").ok());
    Order sell(3, "09:30:02", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    REQUIRE(book.addOrder(sell).ok());
    REQUIRE_EQ(book.trades().back().buyId, 1); // original order still ahead
}

TEST_CASE(test_modify_unknown_id_is_rejected) {
    OrderBook book(100);
    auto r = book.modifyOrder(999, 10000, 5, "09:30:00");
    REQUIRE(r.status == ExecStatus::Rejected);
    REQUIRE(r.reject == RejectReason::UNKNOWN_ID);
}

TEST_CASE(test_expiry) {
    OrderBook book(100);
    Order o1(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTD, 10000, 10, "", 34200);
    REQUIRE(book.addOrder(o1).ok());
    REQUIRE(book.hasOrder(1));
    book.expireOrders(34200, "09:30:00");
    REQUIRE(!book.hasOrder(1));
}

// -------------------------------------------------------------- CSV output

// Records what the book emits. Behaviour that used to need a temporary file to
// observe is now checked in memory.
class RecordingSink : public BookEventSink {
public:
    explicit RecordingSink(size_t depth = 1) : depth_(depth) {}
    size_t depthWanted() const override { return depth_; }
    void onTrade(const TradeEvent& ev) override { trades.push_back(ev); }
    void onQuote(const QuoteEvent& ev) override {
        quotes.push_back(ev);
        if (ev.bids) bidDepth.assign(ev.bids, ev.bids + ev.bidDepth);
        if (ev.asks) askDepth.assign(ev.asks, ev.asks + ev.askDepth);
    }
    std::vector<TradeEvent> trades;
    std::vector<QuoteEvent> quotes;
    std::vector<BookLevel> bidDepth, askDepth;

private:
    size_t depth_;
};

TEST_CASE(test_book_emits_trade_events) {
    OrderBook book(100);
    RecordingSink sink;
    book.setEventSink(sink);
    Order s(1, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order b(2, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 4);
    REQUIRE(book.addOrder(s).ok());
    REQUIRE(book.addOrder(b).ok());
    REQUIRE_EQ(sink.trades.size(), size_t(1));
    REQUIRE_EQ(sink.trades[0].priceTicks, Price(10000));
    REQUIRE_EQ(sink.trades[0].qty, 4);
    REQUIRE_EQ(sink.trades[0].buyId, 2);
    REQUIRE_EQ(sink.trades[0].sellId, 1);
}

TEST_CASE(test_book_emits_quote_events_with_depth) {
    OrderBook book(100);
    RecordingSink sink(3);
    book.setEventSink(sink);
    Order b1(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order b2(2, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 9900, 20);
    Order a1(3, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10100, 30);
    REQUIRE(book.addOrder(b1).ok());
    REQUIRE(book.addOrder(b2).ok());
    REQUIRE(book.addOrder(a1).ok());
    REQUIRE(!sink.quotes.empty());
    const auto& q = sink.quotes.back();
    REQUIRE(q.hasBid);
    REQUIRE(q.hasAsk);
    REQUIRE_EQ(q.bidPriceTicks, Price(10000));
    REQUIRE_EQ(q.askPriceTicks, Price(10100));
    // Depth is ordered best-first.
    REQUIRE_EQ(sink.bidDepth[0].priceTicks, Price(10000));
    REQUIRE_EQ(sink.bidDepth[1].priceTicks, Price(9900));
    REQUIRE_EQ(sink.bidDepth[1].qty, 20);
}

TEST_CASE(test_book_without_sink_does_no_work) {
    // A book with no sink must still match correctly.
    OrderBook book(100);
    Order s(1, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order b(2, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    REQUIRE(book.addOrder(s).ok());
    REQUIRE(book.addOrder(b).status == ExecStatus::Filled);
    REQUIRE_EQ(book.stats().trades, 1u);
}

TEST_CASE(test_trades_and_quotes_csv_headers_match_rows) {
    // Regression: headers drifted from their row writers and shipped mismatched
    // columns. CSV is the engine's job now, so this is checked there.
    const std::string tp = "test_t_hdr.csv", qp = "test_q_hdr.csv";
    std::remove(tp.c_str());
    std::remove(qp.c_str());
    {
        EngineConfig cfg;
        cfg.quotesDepth = 3;
        RiskConfig risk;
        MatchingEngine engine(cfg, risk);
        engine.setTradesCsvPath(tp);
        engine.setQuotesCsvPath(qp);
        engine.processLine("09:30:00 LIMIT SELL 100.00 10 id=1");
        engine.processLine("09:30:01 LIMIT BUY 100.00 10 id=2");
    }
    for (const auto& path : {tp, qp}) {
        auto lines = readLines(path);
        REQUIRE(lines.size() >= 2);
        REQUIRE_EQ(splitCsv(lines[0]).size(), splitCsv(lines[1]).size());
        REQUIRE_EQ(splitCsv(lines[0])[0], std::string("seq"));
        std::remove(path.c_str());
    }
}

TEST_CASE(test_events_csv_every_row_has_full_column_count) {
    // Regression: MODIFY rows emitted 11 fields against a 12-column header, so
    // new_price landed in the qty column and new_qty was dropped entirely.
    // Auction rows emitted only 7.
    const std::string path = "test_events_cols.csv";
    std::remove(path.c_str());
    {
        EngineConfig cfg;
        RiskConfig risk;
        MatchingEngine engine(cfg, risk);
        engine.setEventsCsvPath(path);
        engine.processLine("09:30:00 LIMIT BUY 100.00 10 id=1");
        engine.processLine("09:30:01 MODIFY id=1 price=99.50 qty=7");
        engine.processLine("09:30:02 CANCEL id=1");
        engine.processLine("09:30:03 AUCTION_OPEN symbol=DEFAULT");
        engine.processLine("09:30:04 AUCTION_CLOSE symbol=DEFAULT");
        engine.processLine("this is not a valid order line");
        engine.processLine("09:30:05 LIMIT BUY 100.00 5 id=2 tif=IOC");
    }
    auto lines = readLines(path);
    REQUIRE(lines.size() > 6);
    const size_t want = splitCsv(lines[0]).size();
    REQUIRE_EQ(want, size_t(12));
    for (size_t i = 0; i < lines.size(); ++i) {
        if (splitCsv(lines[i]).size() != want) {
            throw std::runtime_error("events.csv row " + std::to_string(i) + " has " +
                                     std::to_string(splitCsv(lines[i]).size()) + " fields, want " +
                                     std::to_string(want) + ": " + lines[i]);
        }
    }

    // The MODIFY row must carry new_price/new_qty in the LAST two columns.
    bool sawModify = false;
    for (const auto& l : lines) {
        auto f = splitCsv(l);
        if (f[3] == "MODIFY") {
            sawModify = true;
            REQUIRE_EQ(f[10], std::string("99.50")); // new_price
            REQUIRE_EQ(f[11], std::string("7"));     // new_qty
            REQUIRE_EQ(f[9], std::string(""));       // qty stays empty
        }
    }
    REQUIRE(sawModify);
    std::remove(path.c_str());
}

TEST_CASE(test_unfilled_ioc_emits_terminal_cancel_row) {
    // A drop-copy consumer must be able to see that the order evaporated.
    const std::string path = "test_events_term.csv";
    std::remove(path.c_str());
    {
        EngineConfig cfg;
        RiskConfig risk;
        MatchingEngine engine(cfg, risk);
        engine.setEventsCsvPath(path);
        engine.processLine("09:30:00 LIMIT BUY 100.00 10 id=1 tif=IOC");
    }
    auto lines = readLines(path);
    bool sawAdd = false, sawTerminalCancel = false;
    for (const auto& l : lines) {
        auto f = splitCsv(l);
        if (f[3] == "ADD") {
            sawAdd = true;
            REQUIRE_EQ(f[4], std::string("ACK"));
        }
        if (f[3] == "CANCEL") {
            sawTerminalCancel = true;
            REQUIRE_EQ(f[5], std::string("NO_LIQUIDITY"));
            REQUIRE_EQ(f[9], std::string("10"));
        } // killed qty
    }
    REQUIRE(sawAdd);
    REQUIRE(sawTerminalCancel);
    std::remove(path.c_str());
}

TEST_CASE(test_price_formatting_is_exact_and_locale_free) {
    REQUIRE_EQ(formatPrice(10025, 100, 2), std::string("100.25"));
    REQUIRE_EQ(formatPrice(10000, 100, 2), std::string("100.00"));
    REQUIRE_EQ(formatPrice(1, 100, 2), std::string("0.01"));
    REQUIRE_EQ(formatPrice(1002500, 10000, 4), std::string("100.2500"));
    REQUIRE_EQ(decimalsForTickScale(100), 2);
    REQUIRE_EQ(decimalsForTickScale(10000), 4);
    // no trailing 6-decimal padding
    REQUIRE(formatPrice(10025, 100, 2).find("100.250000") == std::string::npos);
}

// ---------------------------------------------------------------- parsing

TEST_CASE(test_parser_basic) {
    EventParser p(100);
    auto r = p.parseLine("09:30:00 LIMIT BUY 100.25 50 id=123 tif=GTC symbol=ABC owner=me", 1);
    REQUIRE(r.ok);
    REQUIRE(r.event.type == EventType::ADD);
    REQUIRE_EQ(r.event.order.id, 123);
    REQUIRE(r.event.order.side == OrderSide::BUY);
    REQUIRE_EQ(r.event.symbol, std::string("ABC"));
}

TEST_CASE(test_parser_compact_csv) {
    EventParser p(100);
    auto r = p.parseLine("A,09:30:00,7,SELL,100.50,25,GTC,ABC,me", 1);
    REQUIRE(r.ok);
    REQUIRE(r.event.type == EventType::ADD);
    REQUIRE_EQ(r.event.order.id, 7);
    REQUIRE(r.event.order.side == OrderSide::SELL);
    REQUIRE_EQ(r.event.order.priceTicks, Price(10050));
    REQUIRE_EQ(r.event.symbol, std::string("ABC"));

    auto x = p.parseLine("X,09:30:01,7,ABC", 2);
    REQUIRE(x.ok);
    REQUIRE(x.event.type == EventType::CANCEL);
    REQUIRE_EQ(x.event.targetId, 7);
}

TEST_CASE(test_parser_rejects_malformed_id) {
    // Regression: a non-numeric id= was silently ignored on the ADD path and
    // the order got an auto-assigned id, while CANCEL/MODIFY rejected it.
    EventParser p(100);
    auto r = p.parseLine("09:30:00 LIMIT BUY 100.00 10 id=abc", 1);
    REQUIRE(!r.ok);
    REQUIRE(r.reason == RejectReason::MALFORMED);
}

TEST_CASE(test_parser_fuzz_random_bytes) {
    EventParser p(100);
    std::mt19937 rng(123);
    std::uniform_int_distribution<int> lenDist(0, 50);
    std::uniform_int_distribution<int> charDist(32, 126);
    for (int i = 0; i < 2000; ++i) {
        int len = lenDist(rng);
        std::string s;
        s.reserve(static_cast<size_t>(len));
        for (int j = 0; j < len; ++j)
            s.push_back(static_cast<char>(charDist(rng)));
        auto r = p.parseLine(s, static_cast<uint64_t>(i + 1));
        // A parse must never claim success without producing a usable event.
        if (r.ok) REQUIRE(r.event.seq == static_cast<uint64_t>(i + 1));
    }
}

TEST_CASE(test_parser_fuzz_structured_mutations) {
    // Mutating a valid line is far more likely to reach deep parser paths than
    // uniform random bytes.
    EventParser p(100);
    std::mt19937 rng(9);
    const std::string base = "09:30:00 LIMIT BUY 100.25 50 id=123 tif=GTD gtd=15:45:00 peak=10 peg=MID";
    std::uniform_int_distribution<int> charDist(32, 126);
    for (int i = 0; i < 2000; ++i) {
        std::string s = base;
        std::uniform_int_distribution<size_t> posDist(0, s.size() - 1);
        int edits = 1 + (i % 4);
        for (int e = 0; e < edits; ++e)
            s[posDist(rng)] = static_cast<char>(charDist(rng));
        (void)p.parseLine(s, static_cast<uint64_t>(i + 1));
    }
}

// ---------------------------------------------------------------- backends

TEST_CASE(test_flat_backend_basic) {
    OrderBook book(100, BookBackend::FLAT);
    Order buy(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order sell(2, "09:30:01", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 5);
    REQUIRE(book.addOrder(buy).ok());
    REQUIRE(book.addOrder(sell).ok());
    REQUIRE_EQ(book.stats().trades, 1u);
}

TEST_CASE(test_ladder_backend_basic) {
    OrderBook book(100, BookBackend::LADDER, 9900, 10100);
    Order buy(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order sell(2, "09:30:01", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 5);
    REQUIRE(book.addOrder(buy).ok());
    REQUIRE(book.addOrder(sell).ok());
    REQUIRE_EQ(book.stats().trades, 1u);
}

TEST_CASE(test_ladder_rejects_out_of_range_price) {
    OrderBook book(100, BookBackend::LADDER, 9900, 10100);
    Order tooHigh(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 20000, 10);
    auto r = book.addOrder(tooHigh);
    REQUIRE(r.status == ExecStatus::Rejected);
    REQUIRE(r.reject == RejectReason::INVALID_PRICE);
}

TEST_CASE(test_ladder_refuses_absurd_range) {
    // Regression: the tick span was cast to int with no guard, so a wide range
    // at a fine tick scale overflowed and then indexed out of bounds.
    bool threw = false;
    try {
        OrderBook book(10000, BookBackend::LADDER, 0, 40'000'000'000LL);
        (void)book;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    REQUIRE(threw);
}

TEST_CASE(test_backends_agree) {
    // The three backends must produce identical trades for identical input.
    auto run = [](BookBackend backend) {
        OrderBook book(100, backend, 9000, 11000);
        book.setKeepTrades(true);
        std::mt19937 rng(7);
        std::uniform_int_distribution<int> pxD(9900, 10100), qtyD(1, 50), sideD(0, 1);
        int id = 1;
        for (int i = 0; i < 3000; ++i) {
            Order o(id++, "09:30:00", sideD(rng) ? OrderSide::BUY : OrderSide::SELL, OrderType::LIMIT,
                    TimeInForce::GTC, pxD(rng), qtyD(rng));
            (void)book.addOrder(o);
        }
        std::vector<std::string> out;
        for (const auto& t : book.trades()) {
            out.push_back(std::to_string(t.priceTicks) + ":" + std::to_string(t.quantity) + ":" +
                          std::to_string(t.buyId) + ":" + std::to_string(t.sellId));
        }
        return out;
    };
    auto m = run(BookBackend::MAP);
    REQUIRE(!m.empty());
    REQUIRE(run(BookBackend::FLAT) == m);
    REQUIRE(run(BookBackend::LADDER) == m);
}

// Runs against all three backends. The ladder's occupancy bitmap, summary
// layer, active count and cached best index are checked by its validate(); a
// desync there corrupts lookups silently rather than failing, so it needs to be
// exercised under churn, not just on a two-order book.
static void invariantsUnderLoad(BookBackend backend) {
    OrderBook book(100, backend, 9000, 11000);
    std::mt19937 rng(11);
    std::uniform_int_distribution<int> pxD(9900, 10100), qtyD(1, 50), sideD(0, 1), opD(0, 9);
    std::vector<int> live;
    int id = 1;
    for (int i = 0; i < 5000; ++i) {
        int op = opD(rng);
        if (op < 6 || live.empty()) {
            Order o(id++, "09:30:00", sideD(rng) ? OrderSide::BUY : OrderSide::SELL, OrderType::LIMIT,
                    TimeInForce::GTC, pxD(rng), qtyD(rng));
            if (book.addOrder(o).ok() && book.hasOrder(o.id)) live.push_back(o.id);
        } else if (op < 8) {
            size_t k = rng() % live.size();
            book.cancelOrder(live[k], "");
            live[k] = live.back();
            live.pop_back();
        } else {
            size_t k = rng() % live.size();
            if (!book.modifyOrder(live[k], pxD(rng), qtyD(rng), "").ok()) {
                live[k] = live.back();
                live.pop_back();
            }
        }
        if (i % 500 == 0) {
            std::string err;
            if (!book.checkInvariants(&err)) throw std::runtime_error("invariant: " + err);
        }
    }
    std::string err;
    if (!book.checkInvariants(&err)) throw std::runtime_error("invariant: " + err);
}

// ------------------------------------------------------------- pegging

TEST_CASE(test_peg_primary_tracks_own_side) {
    // A PRIMARY-pegged buy sits at the best bid and follows it.
    OrderBook book(100);
    Order bid(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order ask(2, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10100, 10);
    REQUIRE(book.addOrder(bid).ok());
    REQUIRE(book.addOrder(ask).ok());

    Order pegged(3, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 5, "", -1, 0,
                 PegType::PRIMARY, 0);
    REQUIRE(book.addOrder(pegged).ok());
    double b = 0;
    int bq = 0;
    REQUIRE(book.bestBid(b, bq));
    REQUIRE_EQ(bq, 15); // pegged order joined the best bid

    // Improve the bid; the pegged order must follow it up.
    Order better(4, "09:30:02", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10050, 1);
    REQUIRE(book.addOrder(better).ok());
    REQUIRE(book.bestBid(b, bq));
    REQUIRE_EQ(bq, 6); // the 1 that improved plus the 5 that followed

    std::string err;
    if (!book.checkInvariants(&err)) throw std::runtime_error("invariant: " + err);
}

TEST_CASE(test_peg_mid_sits_between_touches) {
    OrderBook book(100);
    Order bid(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order ask(2, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10100, 10);
    REQUIRE(book.addOrder(bid).ok());
    REQUIRE(book.addOrder(ask).ok());

    Order pegged(3, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 5, "", -1, 0,
                 PegType::MID, 0);
    auto r = book.addOrder(pegged);
    REQUIRE(r.ok());
    REQUIRE(r.status == ExecStatus::Resting);
    double b = 0;
    int bq = 0;
    REQUIRE(book.bestBid(b, bq));
    REQUIRE(b > 100.00 && b < 101.00); // strictly inside the spread
    REQUIRE_EQ(bq, 5);
}

TEST_CASE(test_peg_without_reference_is_rejected) {
    // No opposite side to peg against: this is a pre-book validation failure,
    // so it is a reject rather than an execution outcome.
    OrderBook book(100);
    Order pegged(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 5, "", -1, 0,
                 PegType::MID, 0);
    auto r = book.addOrder(pegged);
    REQUIRE(r.status == ExecStatus::Rejected);
    REQUIRE(r.reject == RejectReason::INVALID_PEG);
    REQUIRE_EQ(r.filledQty, 0);
}

TEST_CASE(test_peg_on_market_order_is_rejected) {
    OrderBook book(100);
    Order o(1, "09:30:00", OrderSide::BUY, OrderType::MARKET, TimeInForce::GTC, 0, 5, "", -1, 0,
            PegType::MID, 0);
    REQUIRE(book.addOrder(o).reject == RejectReason::INVALID_PEG);
}

TEST_CASE(test_pegged_order_cancels_cleanly) {
    // Cancelling a pegged order must drop it from the peg tracking set too,
    // otherwise later repricing walks a stale id.
    OrderBook book(100);
    Order bid(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order ask(2, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10100, 10);
    REQUIRE(book.addOrder(bid).ok());
    REQUIRE(book.addOrder(ask).ok());
    Order pegged(3, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 5, "", -1, 0,
                 PegType::MID, 0);
    REQUIRE(book.addOrder(pegged).ok());
    REQUIRE(book.cancelOrder(3, "09:30:02").ok());
    REQUIRE(!book.hasOrder(3));

    // Move the book around; a stale peg entry would surface here.
    REQUIRE(book.cancelOrder(1, "09:30:03").ok());
    Order more(4, "09:30:04", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 9990, 7);
    REQUIRE(book.addOrder(more).ok());
    std::string err;
    if (!book.checkInvariants(&err)) throw std::runtime_error("invariant: " + err);
}

TEST_CASE(test_invariants_hold_under_random_load) {
    invariantsUnderLoad(BookBackend::MAP);
}

TEST_CASE(test_invariants_hold_under_random_load_flat) {
    invariantsUnderLoad(BookBackend::FLAT);
}

TEST_CASE(test_invariants_hold_under_random_load_ladder) {
    invariantsUnderLoad(BookBackend::LADDER);
}

// ----------------------------------------------------- iceberg / auction

TEST_CASE(test_iceberg_refresh) {
    OrderBook book(100);
    book.setKeepTrades(true);
    Order buy(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10, "", -1, 4);
    REQUIRE(book.addOrder(buy).ok());
    Order sell(2, "09:30:01", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 6);
    REQUIRE(book.addOrder(sell).ok());
    REQUIRE_EQ(book.stats().trades, 2u);
    double bid = 0;
    int bq = 0;
    REQUIRE(book.bestBid(bid, bq));
    REQUIRE_EQ(bq, 2);
}

TEST_CASE(test_auction_call) {
    OrderBook book(100);
    book.setKeepTrades(true);
    book.setAuctionMode(true);
    Order buy(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
    Order sell(2, "09:30:01", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 9900, 5);
    REQUIRE(book.addOrder(buy).ok());
    REQUIRE(book.addOrder(sell).ok());
    REQUIRE_EQ(book.stats().trades, 0u);
    int exec = book.runAuction("09:30:02");
    REQUIRE_EQ(exec, 5);
    REQUIRE_EQ(book.stats().trades, 1u);
    double bid = 0;
    int bq = 0;
    REQUIRE(book.bestBid(bid, bq));
    REQUIRE_EQ(bq, 5);
}

TEST_CASE(test_auction_rejects_ioc_and_market) {
    OrderBook book(100);
    book.setAuctionMode(true);
    Order ioc(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::IOC, 10000, 10);
    REQUIRE(book.addOrder(ioc).reject == RejectReason::INVALID_AUCTION);
    Order mkt(2, "09:30:00", OrderSide::BUY, OrderType::MARKET, TimeInForce::GTC, 0, 10);
    REQUIRE(book.addOrder(mkt).reject == RejectReason::INVALID_AUCTION);
}

// -------------------------------------------------------------- risk / STP

TEST_CASE(test_risk_max_qty) {
    EngineConfig cfg;
    RiskConfig risk;
    risk.maxQty = 5;
    MatchingEngine engine(cfg, risk);
    auto res = engine.processLine("09:30:00 LIMIT BUY 100.00 10 id=1");
    REQUIRE(res.status == EventStatus::REJECT);
    REQUIRE(res.reason == RejectReason::RISK_MAX_QTY);
}

TEST_CASE(test_self_trade_prevention) {
    EngineConfig cfg;
    RiskConfig risk;
    risk.selfTradePrevention = true;
    MatchingEngine engine(cfg, risk);
    REQUIRE(engine.processLine("09:30:00 LIMIT SELL 100.00 10 id=1 owner=A").status == EventStatus::ACK);
    auto r = engine.processLine("09:30:01 LIMIT BUY 100.00 10 id=2 owner=A");
    REQUIRE(r.status == EventStatus::REJECT);
    REQUIRE(r.reason == RejectReason::SELF_TRADE);
}

TEST_CASE(test_rejected_event_never_reports_accepted_exec) {
    // A REJECT must carry exec == Rejected. Several admission checks used to
    // build the result by aggregate init and leave exec at its Accepted default.
    EngineConfig cfg;
    RiskConfig risk;
    risk.maxQty = 5;
    MatchingEngine engine(cfg, risk);
    auto r = engine.processLine("09:30:00 LIMIT BUY 100.00 10 id=1");
    REQUIRE(r.status == EventStatus::REJECT);
    REQUIRE(r.exec == ExecStatus::Rejected);
    REQUIRE_EQ(r.filledQty, 0);

    // Same for a parse failure and for an unknown-id cancel.
    auto p = engine.processLine("not a valid line at all");
    REQUIRE(p.status == EventStatus::REJECT);
    REQUIRE(p.exec == ExecStatus::Rejected);
    auto c = engine.processLine("09:30:01 CANCEL id=999");
    REQUIRE(c.status == EventStatus::REJECT);
    REQUIRE(c.exec == ExecStatus::Rejected);
}

TEST_CASE(test_book_otr_honours_min_trades) {
    // --otr-min-trades applied only to the per-owner limit, so the same flag
    // meant different things depending on which OTR limit was configured.
    EngineConfig cfg;
    RiskConfig risk;
    risk.maxOtr = 1.0;
    risk.minTradesForOtr = 100; // far above what this feed will reach
    MatchingEngine engine(cfg, risk);
    REQUIRE(engine.processLine("09:30:00 LIMIT SELL 100.00 10 id=1").status == EventStatus::ACK);
    REQUIRE(engine.processLine("09:30:01 LIMIT BUY 100.00 10 id=2").status == EventStatus::ACK);
    // One trade has happened and the order/trade ratio exceeds 1.0, but the
    // minimum-trades threshold is not met, so OTR must not fire yet.
    auto r = engine.processLine("09:30:02 LIMIT BUY 99.00 10 id=3");
    REQUIRE(r.status == EventStatus::ACK);
    REQUIRE(r.reason == RejectReason::NONE);
}

TEST_CASE(test_risk_price_band) {
    EngineConfig cfg;
    RiskConfig risk;
    risk.priceBandPct = 0.10; // +/-10% around the reference
    MatchingEngine engine(cfg, risk);
    // Establish a reference price via a trade.
    REQUIRE(engine.processLine("09:30:00 LIMIT SELL 100.00 10 id=1").status == EventStatus::ACK);
    REQUIRE(engine.processLine("09:30:01 LIMIT BUY 100.00 10 id=2").status == EventStatus::ACK);
    // Inside the band.
    REQUIRE(engine.processLine("09:30:02 LIMIT BUY 95.00 10 id=3").status == EventStatus::ACK);
    // Outside it.
    auto r = engine.processLine("09:30:03 LIMIT BUY 50.00 10 id=4");
    REQUIRE(r.status == EventStatus::REJECT);
    REQUIRE(r.reason == RejectReason::RISK_PRICE_BAND);
}

TEST_CASE(test_risk_max_notional) {
    EngineConfig cfg;
    RiskConfig risk;
    risk.maxNotional = 1000.0;
    MatchingEngine engine(cfg, risk);
    REQUIRE(engine.processLine("09:30:00 LIMIT BUY 100.00 5 id=1").status == EventStatus::ACK); // 500
    auto r = engine.processLine("09:30:01 LIMIT BUY 100.00 50 id=2");                           // 5000
    REQUIRE(r.status == EventStatus::REJECT);
    REQUIRE(r.reason == RejectReason::RISK_MAX_NOTIONAL);
}

TEST_CASE(test_day_order_expires_at_session_end) {
    EngineConfig cfg;
    cfg.sessionEnd = "16:00:00";
    RiskConfig risk;
    MatchingEngine engine(cfg, risk);
    REQUIRE(engine.processLine("09:30:00 LIMIT BUY 100.00 10 id=1 tif=DAY").status == EventStatus::ACK);
    OrderBook* book = engine.findBook("DEFAULT");
    REQUIRE(book != nullptr);
    REQUIRE(book->hasOrder(1));
    // An event at the close must sweep it.
    engine.processLine("16:00:00 LIMIT SELL 200.00 1 id=2");
    REQUIRE(!book->hasOrder(1));
}

TEST_CASE(test_day_order_rejected_without_session_end) {
    EngineConfig cfg;
    cfg.sessionEnd = "not a time";
    RiskConfig risk;
    MatchingEngine engine(cfg, risk);
    auto r = engine.processLine("09:30:00 LIMIT BUY 100.00 10 id=1 tif=DAY");
    REQUIRE(r.status == EventStatus::REJECT);
    REQUIRE(r.reason == RejectReason::SESSION_END_INVALID);
}

TEST_CASE(test_owner_otr) {
    EngineConfig cfg;
    RiskConfig risk;
    risk.maxOtrOwner = 1.0;
    risk.minTradesForOtr = 1;
    MatchingEngine engine(cfg, risk);
    auto r1 = engine.processLine("09:30:00 LIMIT BUY 100.00 10 id=1 owner=A");
    REQUIRE(r1.status == EventStatus::ACK);
    auto r2 = engine.processLine("09:30:01 LIMIT SELL 100.00 10 id=2 owner=B");
    REQUIRE(r2.status == EventStatus::ACK);
    auto r3 = engine.processLine("09:30:02 LIMIT BUY 99.00 10 id=3 owner=A");
    REQUIRE(r3.status == EventStatus::REJECT);
    REQUIRE(r3.reason == RejectReason::RISK_OTR_OWNER);
}

// ------------------------------------------------------------------ SPSC

TEST_CASE(test_spsc_queue_preserves_order_across_threads) {
    SpscQueue<int> q(1024);
    const int N = 200000;
    std::thread producer([&] {
        for (int i = 0; i < N; ++i) {
            while (!q.tryPush(int(i)))
                std::this_thread::yield();
        }
        q.close();
    });
    int expect = 0, v = 0;
    bool ordered = true;
    for (;;) {
        const bool closed = q.closed();
        if (q.tryPop(v)) {
            if (v != expect++) ordered = false;
        } else if (closed) {
            break;
        }
    }
    producer.join();
    REQUIRE(ordered);
    REQUIRE(!q.tryPush(1));
    REQUIRE_EQ(expect, N);
}

TEST_CASE(test_incoming_iceberg_only_hides_resting_volume) {
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        OrderBook book(100, backend, 9900, 10100);
        Order ask(1, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 7);
        Order bid(2, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 12, "", -1, 3);
        REQUIRE(book.addOrder(ask).ok());
        REQUIRE_EQ(book.addOrder(bid).filledQty, 7);
        double px = 0;
        int qty = 0;
        REQUIRE(book.bestBid(px, qty));
        REQUIRE_EQ(qty, 3);
        Order sweep(3, "", OrderSide::SELL, OrderType::MARKET, TimeInForce::FOK, 0, 5);
        REQUIRE_EQ(book.addOrder(sweep).filledQty, 5);
        REQUIRE(!book.hasOrder(2));
        REQUIRE(book.checkInvariants());
    }
}

TEST_CASE(test_fok_checks_total_before_trading_any_peak) {
    MatchingEngine engine({}, {});
    engine.processLine("09:30:00 LIMIT SELL 100 5 id=1");
    auto r = engine.processLine("09:30:01 LIMIT BUY 100 6 id=2 peak=2 tif=FOK");
    REQUIRE_EQ(r.filledQty, 0);
    REQUIRE_EQ(r.canceledQty, 6);
    REQUIRE_EQ(engine.findBook("DEFAULT")->stats().trades, 0u);
}

TEST_CASE(test_increase_loses_fifo_priority) {
    MatchingEngine engine({}, {});
    engine.setKeepTrades(true);
    engine.processLine("09:30:00 LIMIT BUY 100 1 id=1");
    engine.processLine("09:30:01 LIMIT BUY 100 1 id=2");
    engine.processLine("09:30:02 MODIFY id=1 price=100 qty=5");
    engine.processLine("09:30:03 MARKET SELL 1 id=3");
    REQUIRE_EQ(engine.findBook("DEFAULT")->trades().at(0).buyId, 2);
}

TEST_CASE(test_replacement_risk_is_checked_before_removal) {
    RiskConfig risk;
    risk.maxQty = 10;
    risk.selfTradePrevention = true;
    MatchingEngine engine({}, risk);
    engine.processLine("09:30:00 LIMIT BUY 99 5 id=1 owner=A");
    engine.processLine("09:30:01 LIMIT SELL 100 5 id=2 owner=A");
    REQUIRE(engine.processLine("09:30:02 MODIFY id=1 price=99 qty=11").reason ==
            RejectReason::RISK_MAX_QTY);
    REQUIRE(engine.processLine("09:30:03 MODIFY id=1 price=100 qty=5").reason ==
            RejectReason::SELF_TRADE);
    REQUIRE_EQ(engine.processLine("09:30:04 MARKET SELL 10 owner=B").filledQty, 5);
}

TEST_CASE(test_modify_iceberg_preserves_reserve_and_reports_fills) {
    MatchingEngine engine({}, {});
    engine.processLine("09:30:00 LIMIT BUY 99 10 id=1 peak=2");
    engine.processLine("09:30:01 LIMIT SELL 100 3 id=2");
    REQUIRE_EQ(engine.processLine("09:30:02 MODIFY id=1 price=100 qty=10").filledQty, 3);
    REQUIRE_EQ(engine.processLine("09:30:03 MARKET SELL 10").filledQty, 7);
}

TEST_CASE(test_no_execution_during_auction_modify) {
    MatchingEngine engine({}, {});
    engine.processLine("09:30:00 AUCTION_OPEN");
    engine.processLine("09:30:01 LIMIT BUY 99 5 id=1");
    engine.processLine("09:30:02 LIMIT SELL 100 5 id=2");
    engine.processLine("09:30:03 MODIFY id=1 price=101 qty=5");
    auto* book = engine.findBook("DEFAULT");
    REQUIRE_EQ(book->stats().trades, 0u);
    engine.processLine("09:30:04 AUCTION_CLOSE");
    REQUIRE_EQ(book->stats().trades, 1u);
}

TEST_CASE(test_expired_on_arrival) {
    MatchingEngine engine({}, {});
    REQUIRE(engine.processLine("12:00:00 LIMIT BUY 1 1 tif=GTD gtd=12:00:00").reason ==
            RejectReason::INVALID_GTD);
    REQUIRE(engine.processLine("16:00:00 LIMIT BUY 1 1 tif=DAY").reason ==
            RejectReason::SESSION_END_INVALID);
}

TEST_CASE(test_peg_uses_unpegged_reference_for_risk_and_repricing) {
    RiskConfig risk;
    risk.maxNotional = 1010;
    MatchingEngine engine({}, risk);
    engine.processLine("09:30:00 LIMIT BUY 100 1 id=1");
    engine.processLine("09:30:01 LIMIT SELL 104 1 id=2");
    REQUIRE(engine.processLine("09:30:02 LIMIT BUY 0 10 peg=MID").reason ==
            RejectReason::RISK_MAX_NOTIONAL);
    REQUIRE(engine.processLine("09:30:03 LIMIT BUY 0 2 peg=MID").status == EventStatus::ACK);
    engine.processLine("09:30:04 LIMIT BUY 90 1 id=9");
    double bid = 0;
    int qty = 0;
    REQUIRE(engine.findBook("DEFAULT")->bestBid(bid, qty));
    REQUIRE_EQ(bid, 102.0);
}

TEST_CASE(test_parser_boundaries) {
    EventParser parser(100);
    REQUIRE(!parser.parseLine("25:30:00 LIMIT BUY 100 1", 8).ok);
    REQUIRE(!parser.parseLine("X,09:30:01bad,1", 9).ok);
    REQUIRE(parser.parseLine("O,09:30:00", 1).ok);
    REQUIRE(parser.parseLine("C,09:30:01", 2).ok);
    REQUIRE(!parser.parseLine("ADD,09:30:00,1,BUY,100,1", 3).ok);
    REQUIRE(!parser.parseLine("09:30:00 LIMIT SELL nan 1 peg=MID", 4).ok);
    REQUIRE(!parser.parseLine("09:30:00 LIMIT SELL 100 1 symbol=A,B", 5).ok);
    REQUIRE(!parser.parseLine("09:30:00 LIMIT SELL 100 1 tif=GTD gtd=09:31:00bad", 6).ok);
    REQUIRE_EQ(parser.parseLine("09:30:00 LIMIT BUY 1.005 5", 7).event.order.priceTicks, 101);
}

TEST_CASE(test_level_size_exceeds_one_order) {
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        RecordingSink sink(2);
        OrderBook book(100, backend, 10000, 10100);
        book.setEventSink(sink);
        for (int id = 1; id <= 4; ++id) {
            const bool buy = id <= 2;
            Order o(id, "", buy ? OrderSide::BUY : OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC,
                    buy ? 10000 : 10100, id % 2 ? INT32_MAX : id);
            REQUIRE(book.addOrder(o).ok());
        }
        const int64_t maxOrder = INT32_MAX;
        REQUIRE_EQ(sink.quotes.back().bidQty, maxOrder + 2);
        REQUIRE_EQ(sink.quotes.back().askQty, maxOrder + 4);
        REQUIRE_EQ(sink.quotes.back().bidQty, sink.bidDepth.front().qty);
        REQUIRE_EQ(sink.quotes.back().askQty, sink.askDepth.front().qty);
        double bid, ask;
        int64_t bq = 0, aq = 0;
        REQUIRE(book.bestBidAsk(bid, bq, ask, aq));
        REQUIRE_EQ(bq, maxOrder + 2);
        REQUIRE_EQ(aq, maxOrder + 4);
    }
}

TEST_CASE(test_iceberg_reserve_follows_edits_and_expiration) {
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        OrderBook book(1, backend, 1, 200);
        book.setKeepTrades(true);
        Order a(1, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTD, 100, 10, "", 5, 3);
        Order b(2, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 100, 6, "", -1, 2);
        REQUIRE(book.addOrder(a).ok());
        REQUIRE(book.addOrder(b).ok());
        REQUIRE(book.modifyOrder(1, 100, 7).ok());
        REQUIRE(book.checkInvariants());
        Order small(3, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::FOK, 100, 4);
        REQUIRE_EQ(book.addOrder(small).filledQty, 4);
        REQUIRE_EQ(book.trades().at(0).sellId, 1);
        REQUIRE_EQ(book.trades().at(1).sellId, 2);
        REQUIRE(book.modifyOrder(2, 101, 8).ok());
        REQUIRE(book.checkInvariants());
        Order tooBig(4, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::FOK, 100, 5);
        REQUIRE_EQ(book.addOrder(tooBig).filledQty, 0);
        REQUIRE_EQ(book.expireOrders(5).size(), 1u);
        REQUIRE(book.checkInvariants());
        REQUIRE(book.cancelOrder(2).ok());
        REQUIRE(book.checkInvariants());
        REQUIRE_EQ(book.orderCount(), 0u);
    }
}

TEST_CASE(test_iceberg_reserve_moves_with_primary_peg) {
    OrderBook book;
    Order anchor(1, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 100, 1);
    Order peg(2, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 9, "", -1, 2,
              PegType::PRIMARY);
    REQUIRE(book.addOrder(anchor).ok());
    REQUIRE(book.addOrder(peg).ok());
    REQUIRE(book.modifyOrder(1, 101, 1).ok());
    REQUIRE(book.checkInvariants());
    Order sweep(3, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::FOK, 101, 10);
    REQUIRE_EQ(book.addOrder(sweep).filledQty, 10);
    REQUIRE(book.checkInvariants());
}

TEST_CASE(test_large_sizes_in_changes_only_csv) {
    const std::string file = "test_large_sizes.csv";
    {
        MatchingEngine engine({}, {});
        engine.setQuotesCsvPath(file);
        engine.processLine("09:30:00 LIMIT BUY 100 2147483647 id=1");
        engine.processLine("09:30:01 LIMIT BUY 100 5 id=2");
        engine.processLine("09:30:02 MARKET SELL 2 id=3");
    }
    const auto rows = readLines(file);
    std::remove(file.c_str());
    REQUIRE_EQ(rows.size(), 4u);
    REQUIRE_EQ(splitCsv(rows[2]).at(4), std::string("2147483652"));
    REQUIRE_EQ(splitCsv(rows[3]).at(4), std::string("2147483650"));
}

TEST_CASE(test_reuse_index_with_sparse_ids) {
    OrderBook book(100, BookBackend::MAP, 0, 0, 0, 1);
    Order a(INT32_MAX, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 99, 2);
    REQUIRE(book.addOrder(a).ok());
    Order b(-1, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 100, 1);
    REQUIRE(book.addOrder(b).reject == RejectReason::MALFORMED);
    b.id = 0;
    REQUIRE(book.addOrder(b).ok() && b.id == 1);
    REQUIRE(book.cancelOrder(a.id).ok());
    a.side = OrderSide::SELL;
    a.priceTicks = 102;
    REQUIRE(book.addOrder(a).ok() && book.sideOf(a.id) == OrderSide::SELL);
    REQUIRE(book.checkInvariants());
}

TEST_CASE(test_restore_risk_fifo_and_expiry) {
    for (auto mode : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        EngineConfig cfg;
        cfg.backend = mode;
        cfg.orderPoolOrders = 2;
        cfg.ladderMinTicks = 1;
        cfg.ladderMaxTicks = 11000;
        RiskConfig risk;
        risk.maxOtrOwner = 1.5;
        risk.selfTradePrevention = true;
        MatchingEngine before(cfg, risk);
        for (const auto* line :
             {"09:30:00 LIMIT SELL 100 8 id=10 peak=2 owner=A",
              "09:30:00 LIMIT SELL 100 7 id=11 owner=B", "09:30:00 MARKET BUY 2 owner=C",
              "09:30:00 LIMIT BUY 99 3 id=12 tif=DAY", "09:30:00 LIMIT SELL 101 3 id=13 tif=DAY",
              "09:30:01 LIMIT BUY 98 3 id=14 tif=DAY"})
            REQUIRE(before.processLine(line).status == EventStatus::ACK);
        const auto image = Checkpoint::save(before);
        auto restored = Checkpoint::load(image, cfg, risk);
        REQUIRE(restored->processLine("09:30:02 LIMIT BUY 98 1 owner=A").reason ==
                RejectReason::RISK_OTR_OWNER);
        REQUIRE(restored->processLine("09:30:03 MARKET BUY 1 owner=B").reason ==
                RejectReason::SELF_TRADE);
        REQUIRE(restored->processLine("09:30:04 MARKET BUY 7").filledQty == 7);
        auto* book = restored->findBook("DEFAULT");
        REQUIRE(book && book->hasOrder(10) && !book->hasOrder(11));
        REQUIRE(book->expireOrders(57600) == std::vector<int>({12, 13, 14}));
        REQUIRE(book->checkInvariants());
        risk.maxQty = 2;
        bool failed = false;
        try {
            Checkpoint::load(image, cfg, risk);
        } catch (const std::runtime_error&) {
            failed = true;
        }
        REQUIRE(failed);
    }
}

TEST_CASE(test_fractional_event_clock_and_whole_second_expiry) {
    EventParser parser(100);
    auto add = parser.parseLine("09:30:00.000000001 LIMIT BUY 99 3", 1);
    REQUIRE(add.ok && add.event.timestamp == "09:30:00.000000001");
    REQUIRE(add.event.timestampSeconds == 34200);
    REQUIRE(parser.parseLine("X,09:30:00.7,1", 2).ok);
    for (const auto* bad : {"09:30:00.", "09:30:00.1.2", "09:30:00.1234567890", "09:30:00.-1"})
        REQUIRE(!parser.parseLine(std::string(bad) + " MARKET BUY 1", 3).ok);
    MatchingEngine engine({}, {});
    REQUIRE(engine.processLine("09:30:00.5 LIMIT BUY 99 3 id=5 tif=GTD gtd=09:30:01").status ==
            EventStatus::ACK);
    REQUIRE(engine.processLine("09:30:00.999999999 MARKET SELL 1").filledQty == 1);
    REQUIRE(engine.processLine("09:30:01.000000000 MARKET SELL 1").filledQty == 0);
    REQUIRE(engine.stats().expiries == 1);
    REQUIRE(!parser.parseLine("09:30:00 LIMIT BUY 99 1 tif=GTD gtd=09:30:01.5", 4).ok);
}

TEST_CASE(test_spsc_queue_rejects_overflow_capacity) {
    const size_t limit = std::vector<int>().max_size();
    const size_t roundsPastLimit = limit - 1;
    REQUIRE(roundsPastLimit > limit / 2 + 1);
    for (size_t capacity : {std::numeric_limits<size_t>::max(), roundsPastLimit}) {
        bool threw = false;
        try {
            SpscQueue<int> q(capacity);
        } catch (const std::length_error& e) {
            threw = true;
            if (capacity == roundsPastLimit)
                REQUIRE(std::string(e.what()) == "rounded queue capacity too large");
        }
        REQUIRE(threw);
    }
}

TEST_CASE(test_auction_close_reprices_before_next_trade) {
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        EngineConfig cfg;
        cfg.backend = backend;
        cfg.ladderMinTicks = 9000;
        cfg.ladderMaxTicks = 11000;
        for (bool buy : {true, false}) {
            MatchingEngine engine(cfg, {});
            engine.setKeepTrades(true);
            auto ack = [&](const char* line) {
                REQUIRE(engine.processLine(line).status == EventStatus::ACK);
            };
            ack("09:30:00 LIMIT BUY 100 5 id=1");
            ack("09:30:01 LIMIT SELL 104 5 id=2");
            ack(buy ? "09:30:02 LIMIT BUY 0 3 id=9 peg=MID" : "09:30:02 LIMIT SELL 0 3 id=9 peg=MID");
            ack(buy ? "09:30:03 LIMIT BUY 0 3 id=3 peg=MID" : "09:30:03 LIMIT SELL 0 3 id=3 peg=MID");
            ack("09:30:04 AUCTION_OPEN");
            ack(buy ? "09:30:05 CANCEL id=2" : "09:30:05 CANCEL id=1");
            ack(buy ? "09:30:06 LIMIT SELL 108 5 id=4" : "09:30:06 LIMIT BUY 96 5 id=4");
            auto restored = Checkpoint::load(Checkpoint::save(engine), cfg, {});
            restored->processLine("09:30:07 AUCTION_CLOSE");
            restored->processLine(buy ? "09:30:08 MARKET SELL 1 id=5" : "09:30:08 MARKET BUY 1 id=5");
            ack("09:30:07 AUCTION_CLOSE");
            auto* book = engine.findBook("DEFAULT");
            REQUIRE(book && book->trades().empty());
            double price;
            int qty;
            REQUIRE(buy ? book->bestBid(price, qty) : book->bestAsk(price, qty));
            REQUIRE_EQ(price, buy ? 104.0 : 100.0);
            REQUIRE_EQ(qty, 6);
            ack(buy ? "09:30:08 MARKET SELL 1 id=5" : "09:30:08 MARKET BUY 1 id=5");
            REQUIRE_EQ(book->trades().size(), size_t{1});
            const auto& t = book->trades().front();
            REQUIRE_EQ(t.priceTicks, buy ? 10400 : 10000);
            REQUIRE_EQ(buy ? t.buyId : t.sellId, 9);
            REQUIRE_EQ(t.quantity, 1);
            REQUIRE(Checkpoint::save(*restored) == Checkpoint::save(engine));
            ack("09:30:09 CANCEL id=3");
            REQUIRE(buy ? book->bestBid(price, qty) : book->bestAsk(price, qty));
            REQUIRE_EQ(qty, 2);
            REQUIRE(book->checkInvariants());
        }
    }
}

TEST_CASE(test_crossing_auction_keeps_partially_filled_peg) {
    MatchingEngine engine({}, {});
    engine.setKeepTrades(true);
    for (auto line : {"09:30:00 LIMIT BUY 100.00 5 id=1", "09:30:01 LIMIT SELL 102.00 5 id=2",
                      "09:30:02 LIMIT BUY 0 3 id=3 peg=MID", "09:30:03 AUCTION_OPEN",
                      "09:30:04 LIMIT SELL 99.00 2 id=4", "09:30:05 AUCTION_CLOSE"})
        REQUIRE(engine.processLine(line).status == EventStatus::ACK);
    auto* book = engine.findBook("DEFAULT");
    REQUIRE(book && book->checkInvariants() && book->hasOrder(3));
    REQUIRE_EQ(book->trades().size(), size_t{1});
    const auto& t = book->trades().front();
    REQUIRE_EQ(t.buyId, 3);
    REQUIRE_EQ(t.sellId, 4);
    REQUIRE_EQ(t.priceTicks, 10100);
    REQUIRE_EQ(t.quantity, 2);
    double price;
    int qty;
    REQUIRE(book->bestBid(price, qty));
    REQUIRE_EQ(qty, 1);
}

TEST_CASE(test_modify_pegged_order_same_price_preserves_peg_and_price_change_detaches) {
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        OrderBook book(100, backend, 9000, 11000);
        Order bid(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
        Order ask(2, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10400, 10);
        REQUIRE(book.addOrder(bid).ok());
        REQUIRE(book.addOrder(ask).ok());

        // Mid peg sits at 10200.
        Order peg(3, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 10, "", -1, 0,
                  PegType::MID, 0);
        REQUIRE(book.addOrder(peg).ok());

        // Same-price qty reduction must retain peg tracking.
        REQUIRE(book.modifyOrder(3, 10200, 6, "09:30:02").ok());
        // Same-price qty increase must also retain peg tracking.
        REQUIRE(book.modifyOrder(3, 10200, 12, "09:30:03").ok());

        // Move the non-pegged ask to 10800 -> mid becomes 10400; peg 3 must follow.
        REQUIRE(book.modifyOrder(2, 10800, 10, "09:30:04").ok());
        double b = 0;
        int bq = 0;
        REQUIRE(book.bestBid(b, bq));
        REQUIRE_EQ(b, 104.0);
        REQUIRE_EQ(bq, 12);
        REQUIRE(book.checkInvariants());

        // Explicitly changing price detaches the peg to a static limit at 10300.
        REQUIRE(book.modifyOrder(3, 10300, 12, "09:30:05").ok());
        REQUIRE(book.modifyOrder(2, 11000, 10, "09:30:06").ok());
        REQUIRE(book.bestBid(b, bq));
        REQUIRE_EQ(b, 103.0);
        REQUIRE_EQ(bq, 12);
        REQUIRE(book.checkInvariants());
    }
}

TEST_CASE(test_two_sided_pegs_reprice_without_stale_opposite_clamp) {
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        OrderBook book(100, backend, 9000, 11000);
        Order bid(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
        Order ask(2, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10400, 10);
        REQUIRE(book.addOrder(bid).ok());
        REQUIRE(book.addOrder(ask).ok());

        // Buy MID sits at 10200; Sell MID clamps above it at 10201.
        Order buyPeg(3, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 5, "", -1, 0,
                     PegType::MID, 0);
        Order sellPeg(4, "09:30:02", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 0, 5, "", -1,
                      0, PegType::MID, 0);
        REQUIRE(book.addOrder(buyPeg).ok());
        REQUIRE(book.addOrder(sellPeg).ok());

        // Move non-pegged ask up to 10800 -> true midpoint is 10400.
        // Previously, buyPeg ran first and clamped against stale sellPeg at 10201,
        // trapping buyPeg at 10200 while sellPeg moved to 10400.
        REQUIRE(book.modifyOrder(2, 10800, 10, "09:30:03").ok());
        double b = 0, a = 0;
        int bq = 0, aq = 0;
        REQUIRE(book.bestBidAsk(b, bq, a, aq));
        REQUIRE_EQ(b, 104.0);
        REQUIRE_EQ(bq, 5);
        REQUIRE_EQ(a, 104.01);
        REQUIRE_EQ(aq, 5);
        REQUIRE(book.checkInvariants());
    }
}

TEST_CASE(test_checkpoint_save_works_when_driven_via_process_event) {
    EngineConfig cfg;
    RiskConfig risk;
    MatchingEngine engine(cfg, risk);
    EventParser parser(cfg.tickScale);
    for (uint64_t seq = 1; seq <= 2; ++seq) {
        const char* line = (seq == 1) ? "09:30:00 LIMIT BUY 100.00 10 id=1"
                                      : "09:30:01 LIMIT SELL 101.00 5 id=2";
        auto parsed = parser.parseLine(line, seq, cfg.defaultSymbol);
        REQUIRE(parsed.ok);
        REQUIRE(engine.processEvent(parsed.event).status == EventStatus::ACK);
    }
    const std::string image = Checkpoint::save(engine);
    auto restored = Checkpoint::load(image, cfg, risk);
    REQUIRE(restored != nullptr);
    REQUIRE_EQ(restored->stats().totalEvents, 2u);
    REQUIRE(restored->findBook("DEFAULT") != nullptr);
    REQUIRE(restored->findBook("DEFAULT")->hasOrder(1));
    REQUIRE(restored->findBook("DEFAULT")->hasOrder(2));
}

TEST_CASE(test_mixed_process_event_sparse_seq_and_process_line_monotonic) {
    const std::string evPath1 = "test_seq_monotonic_1.csv";
    const std::string evPath2 = "test_seq_monotonic_2.csv";
    std::remove(evPath1.c_str());
    std::remove(evPath2.c_str());

    EngineConfig cfg;
    RiskConfig risk;
    std::string image;
    {
        MatchingEngine engine(cfg, risk);
        engine.setEventsCsvPath(evPath1);
        EventParser parser(cfg.tickScale);
        auto parsed = parser.parseLine("09:30:00 LIMIT BUY 100.00 10 id=1", 100, cfg.defaultSymbol);
        REQUIRE(parsed.ok);
        REQUIRE(engine.processEvent(parsed.event).status == EventStatus::ACK);
        // Subsequent processLine() must advance past 100 (emitting 101, never 2).
        REQUIRE(engine.processLine("09:30:01 LIMIT SELL 101.00 5 id=2").status == EventStatus::ACK);
        image = Checkpoint::save(engine);
    }
    auto lines1 = readLines(evPath1);
    std::remove(evPath1.c_str());
    REQUIRE_EQ(lines1.size(), size_t(3)); // header + 2 events
    REQUIRE_EQ(splitCsv(lines1[1])[0], std::string("100"));
    REQUIRE_EQ(splitCsv(lines1[2])[0], std::string("101"));

    {
        auto restored = Checkpoint::load(image, cfg, risk);
        restored->setEventsCsvPath(evPath2);
        REQUIRE(restored->processLine("09:30:02 LIMIT BUY 99.50 3 id=3").status == EventStatus::ACK);
    }
    auto lines2 = readLines(evPath2);
    std::remove(evPath2.c_str());
    REQUIRE_EQ(lines2.size(), size_t(2)); // header + 1 event
    REQUIRE_EQ(splitCsv(lines2[1])[0], std::string("102"));
}

TEST_CASE(test_peg_unchanged_effective_price_preserves_fifo_priority) {
    // Regression: when a peg's raw reference target changes but clamping against
    // the opposite touch leaves its final effective price unchanged, it must NOT
    // be unlinked and reinserted behind newer resting orders at that price.
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        OrderBook book(100, backend, 9000, 12000);
        book.setKeepTrades(true);
        Order o1(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 10000, 10);
        Order o2(2, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 11000, 10);
        // Primary peg Buy +500 ticks -> rests at 10500.
        Order o3(3, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 10, "", -1, 0,
                 PegType::PRIMARY, 500);
        // Primary peg Sell -500 ticks -> raw target 10500, clamped above best bid 10500 -> rests at 10501.
        Order o4(4, "09:30:02", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 0, 10, "", -1, 0,
                 PegType::PRIMARY, -500);
        // Static limit Sell at 10501 arrives AFTER order 4.
        Order o5(5, "09:30:03", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10501, 10);
        REQUIRE(book.addOrder(o1).ok());
        REQUIRE(book.addOrder(o2).ok());
        REQUIRE(book.addOrder(o3).ok());
        REQUIRE(book.addOrder(o4).ok());
        REQUIRE(book.addOrder(o5).ok());

        Order mktBuy(6, "09:30:04", OrderSide::BUY, OrderType::MARKET, TimeInForce::GTC, 0, 1);
        auto res = book.addOrder(mktBuy);
        REQUIRE(res.ok());
        REQUIRE_EQ(res.filledQty, 1);
        REQUIRE(!book.trades().empty());
        REQUIRE_EQ(book.trades().back().sellId, 4);
        REQUIRE(book.checkInvariants());
    }
}

TEST_CASE(test_peg_clamped_before_ladder_bounds_buy_and_sell) {
    // Regression: raw peg target ($112 on buy, $88 on sell) lies outside the
    // ladder range [$90, $110], but opposing-peg clamping brings the effective
    // price back in range ($104.99 / $95.01). All three backends must agree.
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
        // Buy-side case
        {
            OrderBook book(100, backend, 9000, 11000);
            book.setKeepTrades(true);
            Order bid(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 9500, 10);
            Order ask(2, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 11000, 10);
            Order sellPeg(3, "09:30:01", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 0, 5,
                          "", -1, 0, PegType::PRIMARY, -500);
            Order buyPeg(4, "09:30:02", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 5,
                         "", -1, 0, PegType::PRIMARY, 800);
            REQUIRE(book.addOrder(bid).ok());
            REQUIRE(book.addOrder(ask).ok());
            REQUIRE(book.addOrder(sellPeg).ok());
            REQUIRE(book.addOrder(buyPeg).ok());
            REQUIRE(book.cancelOrder(2, "09:30:03").ok());
            REQUIRE(book.modifyOrder(1, 10400, 10, "09:30:04").ok());
            Order mktSell(5, "09:30:05", OrderSide::SELL, OrderType::MARKET, TimeInForce::GTC, 0, 1);
            auto r = book.addOrder(mktSell);
            REQUIRE(r.ok());
            REQUIRE_EQ(r.filledQty, 1);
            REQUIRE_EQ(book.trades().back().priceTicks, Price(10499));
            REQUIRE_EQ(book.trades().back().buyId, 4);
            REQUIRE(book.checkInvariants());
        }
        // Mirrored sell-side case
        {
            OrderBook book(100, backend, 9000, 11000);
            book.setKeepTrades(true);
            Order bid(1, "09:30:00", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 9000, 10);
            Order ask(2, "09:30:00", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10500, 10);
            Order buyPeg(3, "09:30:01", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, 0, 5,
                         "", -1, 0, PegType::PRIMARY, 500);
            Order sellPeg(4, "09:30:02", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 0, 5,
                          "", -1, 0, PegType::PRIMARY, -800);
            REQUIRE(book.addOrder(bid).ok());
            REQUIRE(book.addOrder(ask).ok());
            REQUIRE(book.addOrder(buyPeg).ok());
            REQUIRE(book.addOrder(sellPeg).ok());
            REQUIRE(book.cancelOrder(1, "09:30:03").ok());
            REQUIRE(book.modifyOrder(2, 9600, 10, "09:30:04").ok());
            Order mktBuy(5, "09:30:05", OrderSide::BUY, OrderType::MARKET, TimeInForce::GTC, 0, 1);
            auto r = book.addOrder(mktBuy);
            REQUIRE(r.ok());
            REQUIRE_EQ(r.filledQty, 1);
            REQUIRE_EQ(book.trades().back().priceTicks, Price(9501));
            REQUIRE_EQ(book.trades().back().sellId, 4);
            REQUIRE(book.checkInvariants());
        }
    }
}

TEST_CASE(test_checkpoint_sequence_overflow_guard) {
    EngineConfig cfg;
    RiskConfig risk;
    MatchingEngine engine(cfg, risk);
    EventParser parser(cfg.tickScale);
    auto parsed = parser.parseLine("09:30:00 LIMIT BUY 100.00 10 id=1",
                                   std::numeric_limits<uint64_t>::max(), cfg.defaultSymbol);
    REQUIRE(parsed.ok);
    REQUIRE(engine.processEvent(parsed.event).status == EventStatus::ACK);
    const std::string image = Checkpoint::save(engine);
    auto restored = Checkpoint::load(image, cfg, risk);
    bool threw = false;
    try {
        (void)restored->processLine("09:30:01 LIMIT SELL 101.00 5 id=2");
    } catch (const std::overflow_error&) {
        threw = true;
    }
    REQUIRE(threw);
}

TEST_CASE(test_flat_order_id_map_differential_collisions_wraparound_rehash) {
    // 1. Forced collision chain across the table wraparound boundary (slot cap-1 -> 0 -> 1...).
    {
        OrderBook::FlatOrderIdMap m;
        m.reserve(8); // capacity 16 -> shift = 60, top 4 bits of (k * 11400714819323198485ull)
        REQUIRE_EQ(m.capacity(), size_t(16));
        std::vector<int> sameBucket;
        for (int k = 1; sameBucket.size() < 7 && k < 10000; ++k) {
            const uint64_t h = (static_cast<uint64_t>(k) * 11400714819323198485ull) >> 60;
            if (h == 15) sameBucket.push_back(k); // all hash to the very last slot (wraparound!)
        }
        REQUIRE_EQ(sameBucket.size(), size_t(7));
        for (size_t i = 0; i < sameBucket.size(); ++i) {
            m.insertOrAssign(sameBucket[i], static_cast<OrderBook::OrderIdx>(i + 10));
        }
        REQUIRE_EQ(m.capacity(), size_t(16)); // no rehash yet (7/16 <= 0.5)
        // Delete in adversarial order: head (at slot 15), middle (across wrap), tail.
        for (size_t delIdx : {size_t(0), size_t(2), size_t(1), size_t(5), size_t(3), size_t(6), size_t(4)}) {
            const size_t slot = m.findSlot(sameBucket[delIdx]);
            REQUIRE(slot != OrderBook::FlatOrderIdMap::kNoSlot);
            REQUIRE_EQ(m.valueAt(slot), static_cast<OrderBook::OrderIdx>(delIdx + 10));
            m.eraseAt(slot);
            REQUIRE(!m.contains(sameBucket[delIdx]));
        }
        REQUIRE(m.empty());
    }

    // 2. Randomized differential test against std::unordered_map across growth, churn, and high IDs.
    OrderBook::FlatOrderIdMap flat;
    std::unordered_map<int, OrderBook::OrderIdx> ref;
    std::mt19937 rng(20261223);
    std::uniform_int_distribution<int> opDist(0, 9);
    std::uniform_int_distribution<int> keyDist(1, 2048);

    // Seed extreme boundary keys too.
    for (int edge : {1, 2, INT32_MAX - 1, INT32_MAX}) {
        flat.insertOrAssign(edge, edge % 1000);
        ref[edge] = edge % 1000;
    }

    for (int step = 0; step < 50000; ++step) {
        const int op = opDist(rng);
        const int k = (step % 997 == 0) ? (INT32_MAX - (step % 17)) : keyDist(rng);
        if (op < 5) {
            const auto v = static_cast<OrderBook::OrderIdx>(step);
            flat.insertOrAssign(k, v);
            ref[k] = v;
        } else if (op < 8) {
            const bool erasedFlat = flat.erase(k);
            const bool erasedRef = ref.erase(k) > 0;
            REQUIRE_EQ(erasedFlat, erasedRef);
        } else {
            auto it = ref.find(k);
            const auto got = flat.find(k);
            if (it == ref.end()) {
                REQUIRE_EQ(got, OrderBook::kNoOrder);
            } else {
                REQUIRE_EQ(got, it->second);
            }
        }
        REQUIRE_EQ(flat.size(), ref.size());
    }
    for (const auto& [k, v] : ref) {
        REQUIRE_EQ(flat.find(k), v);
    }
}

TEST_CASE(test_spsc_queue_wraparound_and_cached_indices) {
    // Capacity 4 holds 3 items (1 slot distinguishes full from empty).
    SpscQueue<int> q(4);
    int out = 0;
    REQUIRE(!q.tryPop(out));
    for (int round = 0; round < 32; ++round) {
        const int base = round * 3;
        REQUIRE(q.tryPush(base + 1));
        REQUIRE(q.tryPush(base + 2));
        REQUIRE(q.tryPush(base + 3));
        REQUIRE(!q.tryPush(base + 4)); // full
        REQUIRE(q.tryPop(out) && out == base + 1);
        REQUIRE(q.tryPop(out) && out == base + 2);
        REQUIRE(q.tryPop(out) && out == base + 3);
        REQUIRE(!q.tryPop(out)); // empty
    }
}

TEST_CASE(test_parser_zero_alloc_parity_human_and_compact) {
    EventParser p(100);
    // Time boundary checks
    REQUIRE(EventParser::parseTimeSeconds("0:0:0") == 0);
    REQUIRE(EventParser::parseTimeSeconds("23:59:59") == 86399);
    REQUIRE(!EventParser::parseTimeSeconds("-1:00:00").has_value());
    REQUIRE(!EventParser::parseTimeSeconds("09:30:00 ").has_value());
    REQUIRE(!EventParser::parseTimeSeconds("09:30:00:00").has_value());
    REQUIRE(!EventParser::parseTimeSeconds("09::00").has_value());

    // Human & compact parity with full optional fields
    auto h = p.parseLine(
        "09:30:00.123 LIMIT BUY 100.25 50 id=7 tif=GTD gtd=15:30:00 peak=10 peg=PRIMARY "
        "peg_offset=0.05 symbol=AAPL owner=desk1",
        1);
    auto c = p.parseLine("A,09:30:00.123,7,BUY,100.25,50,GTD,AAPL,desk1,15:30:00,10,PRIMARY,0.05", 1);
    REQUIRE(h.ok && c.ok);
    REQUIRE_EQ(h.event.timestampSeconds, c.event.timestampSeconds);
    REQUIRE_EQ(h.event.symbol, c.event.symbol);
    REQUIRE_EQ(h.event.order.id, c.event.order.id);
    REQUIRE_EQ(h.event.order.priceTicks, c.event.order.priceTicks);
    REQUIRE_EQ(h.event.order.quantity, c.event.order.quantity);
    REQUIRE_EQ(h.event.order.displayQty, c.event.order.displayQty);
    REQUIRE_EQ(h.event.order.expirySeconds, c.event.order.expirySeconds);
    REQUIRE(h.event.order.pegType == c.event.order.pegType);
    REQUIRE_EQ(h.event.order.pegOffsetTicks, c.event.order.pegOffsetTicks);
    REQUIRE_EQ(h.event.order.owner, c.event.order.owner);
}

TEST_CASE(test_spsc_queue_multithreaded_wraparound_stress) {
    // Small power-of-two ring buffer forces thousands of wraparounds and
    // cached-index refreshes across producer and consumer threads.
    SpscQueue<uint64_t> q(64);
    constexpr uint64_t kCount = 200000;
    std::thread producer([&] {
        for (uint64_t i = 0; i < kCount; ++i) {
            while (!q.tryPush(uint64_t(i))) std::this_thread::yield();
        }
        q.close();
    });
    uint64_t expected = 0;
    uint64_t val = 0;
    bool ok = true;
    while (true) {
        const bool closed = q.closed();
        if (q.tryPop(val)) {
            if (val != expected++) ok = false;
        } else if (closed) {
            break;
        }
    }
    producer.join();
    REQUIRE(ok);
    REQUIRE_EQ(expected, kCount);
}

TEST_CASE(test_sharded_runner_distinct_symbols_under_drop_on_overload) {
    std::ostringstream feed;
    constexpr size_t kSymbols = 500;
    for (size_t i = 0; i < kSymbols; ++i) {
        feed << "A,09:30:00," << (i + 1) << ",BUY,100.00,10,GTC,SYM" << i << "\n";
    }
    std::istringstream in(feed.str());
    Args args;
    args.threads = 1;
    args.queueCapacity = 4; // holds exactly 3 items before full
    args.queuePolicy = "drop";
    args.tradesCsv.clear();
    args.quotesCsv.clear();
    args.eventsCsv.clear();
    args.latencyCsv.clear();
    EngineConfig cfg;
    RiskConfig risk;
    RunSummary summary;
    std::atomic<bool> pauseWorker{true};
    const int rc = runSharded(in, args, cfg, risk, {}, false, -1, false, &summary, &pauseWorker);
    REQUIRE_EQ(rc, 0);
    REQUIRE_EQ(summary.stats.addAck, uint64_t(3));
    REQUIRE_EQ(summary.dropped, uint64_t(kSymbols - 3));
    REQUIRE_EQ(summary.distinctSymbols, kSymbols);
}

TEST_CASE(test_sharded_runner_startup_gate_requires_drop_policy) {
    Args args;
    args.threads = 1;
    args.queueCapacity = 2;
    EngineConfig cfg;
    RiskConfig risk;
    RunSummary summary;
    std::atomic<bool> paused{true};
    for (const char* policy : {"block", "throttle"}) {
        args.queuePolicy = policy;
        std::istringstream feed("A,09:30:00,1,BUY,100.00,10,GTC,AAPL\n"
                                "A,09:30:00,2,BUY,100.00,10,GTC,AAPL\n");
        REQUIRE_EQ(runSharded(feed, args, cfg, risk, {}, false, -1, false, &summary, &paused), 2);
    }
}

int main() {
    int passed = 0;
    std::vector<std::string> failures;
    for (const auto& t : registry()) {
        try {
            t.fn();
            ++passed;
        } catch (const std::exception& e) {
            failures.push_back(std::string(t.name) + ": " + e.what());
        } catch (...) {
            failures.push_back(std::string(t.name) + ": unknown exception");
        }
    }
    for (const auto& f : failures)
        std::cerr << "[FAIL] " << f << "\n";
    const size_t total = registry().size();
    std::cout << "[tests] " << passed << "/" << total << " passed\n";
    return (static_cast<size_t>(passed) == total) ? 0 : 1;
}
