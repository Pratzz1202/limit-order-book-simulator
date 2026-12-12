#include "io/csv_book_sink.h"
#include "domain/book_events.h"

void CsvBookSink::onTrade(const TradeEvent& ev) {
    if (!trades_ || !trades_->isOpen()) return;
    line_.clear();
    line_.append(std::to_string(seq_));
    line_.push_back(',');
    line_.append(symbol_);
    line_.push_back(',');
    line_.append(ev.timestamp);
    line_.push_back(',');
    appendPrice(line_, ev.priceTicks, tickScale_, decimals_);
    line_.push_back(',');
    line_.append(std::to_string(ev.qty));
    line_.push_back(',');
    line_.append(std::to_string(ev.buyId));
    line_.push_back(',');
    line_.append(std::to_string(ev.sellId));
    trades_->writeLine(line_);
}

void CsvBookSink::onQuote(const QuoteEvent& ev) {
    if (!quotes_ || !quotes_->isOpen()) return;

    if (!quoteOnEveryEvent_) {
        const bool changed = ev.hasBid != hadBid_ || ev.hasAsk != hadAsk_ ||
                             (ev.hasBid && (ev.bidPriceTicks != lastBid_ || ev.bidQty != lastBidQty_)) ||
                             (ev.hasAsk && (ev.askPriceTicks != lastAsk_ || ev.askQty != lastAskQty_));
        if (!changed) return;
    }
    hadBid_ = ev.hasBid;
    hadAsk_ = ev.hasAsk;
    lastBid_ = ev.bidPriceTicks;
    lastAsk_ = ev.askPriceTicks;
    lastBidQty_ = ev.bidQty;
    lastAskQty_ = ev.askQty;

    line_.clear();
    line_.append(std::to_string(seq_));
    line_.push_back(',');
    line_.append(symbol_);
    line_.push_back(',');
    line_.append(ev.timestamp);
    line_.push_back(',');
    if (ev.hasBid) appendPrice(line_, ev.bidPriceTicks, tickScale_, decimals_);
    line_.push_back(',');
    line_.append(std::to_string(ev.bidQty));
    line_.push_back(',');
    if (ev.hasAsk) appendPrice(line_, ev.askPriceTicks, tickScale_, decimals_);
    line_.push_back(',');
    line_.append(std::to_string(ev.askQty));
    line_.push_back(',');
    // spread and mid are exact rationals over the tick grid; mid carries one
    // extra decimal because it can land on a half tick.
    if (ev.hasBid && ev.hasAsk) {
        appendFixed(line_, ev.askPriceTicks - ev.bidPriceTicks, tickScale_, decimals_);
    }
    line_.push_back(',');
    if (ev.hasBid && ev.hasAsk) {
        appendFixed(line_, ev.bidPriceTicks + ev.askPriceTicks, 2 * tickScale_, decimals_ + 1);
    }

    // Levels 2..depth; level 1 is already in the best_bid/best_ask columns.
    for (size_t i = 1; i < depth_; ++i) {
        const bool haveBid = ev.bids && i < ev.bidDepth;
        const bool haveAsk = ev.asks && i < ev.askDepth;
        line_.push_back(',');
        if (haveBid) appendPrice(line_, ev.bids[i].priceTicks, tickScale_, decimals_);
        line_.push_back(',');
        line_.append(std::to_string(haveBid ? ev.bids[i].qty : 0));
        line_.push_back(',');
        if (haveAsk) appendPrice(line_, ev.asks[i].priceTicks, tickScale_, decimals_);
        line_.push_back(',');
        line_.append(std::to_string(haveAsk ? ev.asks[i].qty : 0));
    }
    quotes_->writeLine(line_);
}
