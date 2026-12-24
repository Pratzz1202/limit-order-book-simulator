#include "app/risk_engine.h"

void RiskEngine::noteOrderAction(std::string_view owner) {
    ++bookWide_.orders;
    if (owner.empty()) return;
    if (auto it = byOwner_.find(owner); it != byOwner_.end()) {
        ++it->second.orders;
    } else {
        byOwner_.emplace(std::string(owner), Counters{1, 0});
    }
}

void RiskEngine::noteTrades(std::string_view buyOwner, std::string_view sellOwner) {
    ++bookWide_.trades;
    auto bump = [&](std::string_view owner) {
        if (owner.empty()) return;
        if (auto it = byOwner_.find(owner); it != byOwner_.end()) {
            ++it->second.trades;
        } else {
            byOwner_.emplace(std::string(owner), Counters{0, 1});
        }
    };
    bump(buyOwner);
    bump(sellOwner);
}

std::optional<double> RiskEngine::referencePrice(const OrderBook& book, const Order& o) const {
    if (o.type == OrderType::LIMIT) {
        return static_cast<double>(o.priceTicks) / static_cast<double>(tickScale_);
    }
    if (o.side == OrderSide::BUY) {
        double ask = 0;
        int64_t aq = 0;
        if (!book.bestAsk(ask, aq)) return std::nullopt;
        return ask;
    }
    double bid = 0;
    int64_t bq = 0;
    if (!book.bestBid(bid, bq)) return std::nullopt;
    return bid;
}

RejectReason RiskEngine::check(const OrderBook& book, const Order& o) const {
    if (cfg_.maxQty > 0 && o.quantity > cfg_.maxQty) {
        return RejectReason::RISK_MAX_QTY;
    }

    if (cfg_.maxOtrOwner > 0.0 && !o.owner.empty()) {
        auto it = byOwner_.find(o.owner);
        if (it != byOwner_.end()) {
            const uint64_t trades = it->second.trades;
            // trades > 0 first: it guards the division, and --otr-min-trades 0
            // would otherwise let a zero through.
            if (trades > 0 && trades >= cfg_.minTradesForOtr) {
                const double ratio =
                    static_cast<double>(it->second.orders) / static_cast<double>(trades);
                if (ratio > cfg_.maxOtrOwner) return RejectReason::RISK_OTR_OWNER;
            }
        }
    }

    if (cfg_.maxOtr > 0.0 && bookWide_.trades > 0 && bookWide_.trades >= cfg_.minTradesForOtr) {
        const double ratio =
            static_cast<double>(bookWide_.orders) / static_cast<double>(bookWide_.trades);
        if (ratio > cfg_.maxOtr) return RejectReason::RISK_OTR;
    }

    if (cfg_.selfTradePrevention && book.wouldSelfTrade(o)) {
        return RejectReason::SELF_TRADE;
    }

    // Notional and band both need a price to value the order against. If neither
    // is configured, skip the lookup entirely.
    if (cfg_.maxNotional <= 0.0 && cfg_.priceBandPct <= 0.0) {
        return RejectReason::NONE;
    }
    auto price = referencePrice(book, o);
    if (!price) return RejectReason::NONE; // unvaluable, not refusable

    if (cfg_.maxNotional > 0.0 && *price * static_cast<double>(o.quantity) > cfg_.maxNotional) {
        return RejectReason::RISK_MAX_NOTIONAL;
    }

    if (cfg_.priceBandPct > 0.0) {
        if (auto ref = book.referencePriceTicks()) {
            const double refPx = static_cast<double>(*ref) / static_cast<double>(tickScale_);
            const double lo = refPx * (1.0 - cfg_.priceBandPct);
            const double hi = refPx * (1.0 + cfg_.priceBandPct);
            const double chk = (o.type == OrderType::LIMIT)
                                   ? static_cast<double>(o.priceTicks) / static_cast<double>(tickScale_)
                                   : *price;
            if (chk < lo || chk > hi) return RejectReason::RISK_PRICE_BAND;
        }
    }

    return RejectReason::NONE;
}
