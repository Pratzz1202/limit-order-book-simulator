#pragma once
#include "domain/orderbook.h"
#include "ledger.h"
#include <functional>
#include <map>

namespace mm {
constexpr int buy = 1, sell = -1;
constexpr int firstOwn = 1'000'000'000;
constexpr Price lowPrice = 8000, highPrice = 12000;
inline OrderSide sideOf(int s) {
    require(s == buy || s == sell, "invalid direction");
    return s == buy ? OrderSide::BUY : OrderSide::SELL;
}
struct Resting {
    int sign;
    Price price;
    int qty;
    uint64_t priority;
};
struct Trade {
    int maker, taker, qty;
    Price price;
    bool operator==(const Trade&) const = default;
};
struct Snapshot {
    Price bid = 0, ask = 0;
    int bidQty = 0, askQty = 0;
    Money mid() const { return bid && ask && bid < ask ? (bid + ask) * (cent / 2) : 0; }
    bool operator==(const Snapshot&) const = default;
};
struct Rank {
    int id = 0, ahead = 0, behind = 0;
};

// Only non-crossing displayed limits and market takers. The exchange remains
// the sole matcher. The index below tracks remaining size and external quotes.
class Venue final : private BookEventSink {
    BookBackend backend_;
    std::map<int, Resting> orders_;
    std::map<Price, int> bids_, asks_;
    uint64_t priority_ = 0;
    int incoming_ = 0;
    int nextOwn_ = firstOwn, lastOwn_ = 0;
    int nextMarket_ = 2'000'000'000;
    int lastExternal_ = 0;
    OrderBook book_;
    void remove(int id, int qty);
    void onTrade(const TradeEvent& event) override;
    size_t depthWanted() const override { return 0; }

public:
    explicit Venue(BookBackend backend);
    const auto& orders() const { return orders_; }
    std::function<void(Trade)> onFill;
    bool post(int id, int sign, Price price, int qty);
    int freshId();
    void market(int sign, int qty);
    bool cancel(int id);
    int reduce(int id, int target);
    int leaves(int id) const;
    Snapshot external() const;
    Rank rank(int id) const;
    int depth(int sign, Price price) const;
    void liquidate(Ledger& ledger, Time t) const;
    void verify() const;
};
} // namespace mm
