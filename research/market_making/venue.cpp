#include "venue.h"
#include <algorithm>
#include <limits>

namespace mm {
Venue::Venue(BookBackend backend) : backend_(backend), book_(100, backend, lowPrice, highPrice) {
    book_.setEventSink(*this);
}
int Venue::freshId() {
    require(nextOwn_ < 2'000'000'000, "own id limit");
    return nextOwn_++;
}
int Venue::leaves(int id) const {
    auto it = orders_.find(id);
    return it == orders_.end() ? 0 : it->second.qty;
}
bool Venue::post(int id, int sign, Price price, int qty) {
    require(id > 0 && qty > 0 && qty <= 100000 && price >= lowPrice && price <= highPrice,
            "invalid post");
    require(!orders_.contains(id), "duplicate order");
    if (id < firstOwn) {
        require(id > lastExternal_, "out-of-sequence external order");
        lastExternal_ = id;
    } else {
        require(id < nextOwn_ && id > lastOwn_, "unallocated or reused own id");
        lastOwn_ = id;
    }
    const bool bid = sign == buy;
    Order o(id, "", sideOf(sign), OrderType::LIMIT, TimeInForce::GTC, price, qty,
            id < firstOwn ? "ext" : "mm");
    if ((bid && book_.hasBestAsk() && book_.bestAskTicks() <= price) ||
        (!bid && book_.hasBestBid() && book_.bestBidTicks() >= price))
        return false;
    auto result = book_.addOrder(o);
    require(result.ok() && !result.filledQty && book_.hasOrder(id), "limit failed");
    orders_.emplace(id, Resting{sign, price, qty, ++priority_});
    if (id < firstOwn) (bid ? bids_ : asks_)[price] += qty;
    return true;
}
void Venue::remove(int id, int qty) {
    auto it = orders_.find(id);
    require(it != orders_.end() && qty > 0 && qty <= it->second.qty, "invalid removal");
    auto& o = it->second;
    if (id < firstOwn) {
        auto& side = o.sign == buy ? bids_ : asks_;
        if ((side.at(o.price) -= qty) == 0) side.erase(o.price);
    }
    if ((o.qty -= qty) == 0) orders_.erase(it);
}
bool Venue::cancel(int id) {
    int qty = leaves(id);
    if (!qty) return false;
    require(book_.cancelOrder(id).ok(), "cancel failed");
    remove(id, qty);
    return true;
}
int Venue::reduce(int id, int target) {
    require(id >= firstOwn && target >= 0, "invalid reduction");
    int live = leaves(id);
    if (live <= target) return live;
    if (!target) {
        cancel(id);
        return 0;
    }
    require(book_.modifyOrder(id, orders_.at(id).price, target).ok(), "reduction failed");
    remove(id, live - target);
    return target;
}
void Venue::onTrade(const TradeEvent& e) {
    require(incoming_ == e.buyId || incoming_ == e.sellId, "unexpected taker");
    int maker = e.buyId == incoming_ ? e.sellId : e.buyId;
    const auto& o = orders_.at(maker);
    require(o.price == e.priceTicks && o.sign == (maker == e.buyId ? buy : sell), "fill mismatch");
    remove(maker, e.qty);
    // Copy only primitive values. No borrowed event data escapes the callback.
    if (onFill) onFill({maker, incoming_, e.qty, e.priceTicks});
}
void Venue::market(int sign, int qty) {
    require(qty > 0 && nextMarket_ < std::numeric_limits<int>::max(), "invalid taker");
    incoming_ = nextMarket_++;
    Order o(incoming_, "", sideOf(sign), OrderType::MARKET, TimeInForce::IOC, 0, qty, "flow");
    require(book_.addOrder(o).ok(), "market failed");
    incoming_ = 0;
}
Snapshot Venue::external() const {
    Snapshot b;
    if (!bids_.empty()) {
        b.bid = bids_.rbegin()->first;
        b.bidQty = bids_.rbegin()->second;
    }
    if (!asks_.empty()) {
        b.ask = asks_.begin()->first;
        b.askQty = asks_.begin()->second;
    }
    return b;
}
int Venue::depth(int sign, Price price) const {
    const auto& side = sign == buy ? bids_ : asks_;
    auto it = side.find(price);
    return it == side.end() ? 0 : it->second;
}
Rank Venue::rank(int id) const {
    if (!leaves(id)) return {};
    const auto& me = orders_.at(id);
    Rank r{id};
    for (const auto& [key, o] : orders_)
        if (key != id && o.sign == me.sign && o.price == me.price)
            (o.priority < me.priority ? r.ahead : r.behind) += o.qty;
    return r;
}
void Venue::liquidate(Ledger& ledger, Time t) const {
    // Sweep a copy of the visible external queues. The live book continues
    // without this forced trade to supply uncontaminated markout horizons.
    ledger.advance(t);
    require(orders_.empty() || orders_.rbegin()->first < firstOwn, "live quote at exit");
    int q = ledger.position();
    if (!q) return;
    Venue exit(backend_);
    for (const auto& [id, o] : orders_)
        require(exit.post(id, o.sign, o.price, o.qty), "exit copy crossed");
    int sign = q > 0 ? sell : buy;
    exit.onFill = [&](Trade f) { ledger.fill(t, sign * f.qty, f.price * cent, Role::Exit); };
    exit.market(sign, std::abs(q));
}
void Venue::verify() const {
    require(book_.checkInvariants() && book_.orderCount() == orders_.size(), "book invariant");
    std::map<Price, int> bids, asks;
    for (const auto& [id, o] : orders_) {
        require(book_.hasOrder(id) && book_.sideOf(id) == sideOf(o.sign), "index mismatch");
        if (id < firstOwn) (o.sign == buy ? bids : asks)[o.price] += o.qty;
    }
    require(bids == bids_ && asks == asks_, "depth mismatch");
}
} // namespace mm
