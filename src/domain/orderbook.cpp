#include "domain/orderbook.h"

#include "domain/price_format.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

// ---- OrderStore ----
void OrderBook::OrderStore::preallocate(size_t n) {
    if (n == 0) return;
    if (n > static_cast<size_t>(std::numeric_limits<OrderIdx>::max()))
        throw std::length_error("order pool exceeds index range");
    id.resize(n);
    price.resize(n);
    qty.resize(n);
    hidden.resize(n);
    peak.resize(n);
    pegType.resize(n);
    pegOffset.resize(n);
    type.resize(n);
    side.resize(n);
    expiry.resize(n);
    owner.resize(n);
    prev.resize(n, kNoOrder);
    next.resize(n, kNoOrder);
    // Push descending so allocate() (which pops the back) hands out ascending
    // indices, keeping early allocations contiguous.
    freeList.reserve(n);
    for (OrderIdx i = static_cast<OrderIdx>(n) - 1; i >= 0; --i) {
        freeList.push_back(i);
    }
}

uint32_t OrderBook::OrderStore::internOwner(const std::string& ownerStr) {
    if (ownerStr.empty()) return 0;
    auto it = ownerIds.find(ownerStr);
    if (it != ownerIds.end()) return it->second;
    uint32_t idVal = static_cast<uint32_t>(ownerIds.size() + 1);
    ownerIds.emplace(ownerStr, idVal);
    if (ownerNames.size() <= idVal) ownerNames.resize(idVal + 1);
    ownerNames[idVal] = ownerStr;
    return idVal;
}

uint32_t OrderBook::OrderStore::lookupOwner(const std::string& ownerStr) const {
    if (ownerStr.empty()) return 0;
    auto it = ownerIds.find(ownerStr);
    if (it == ownerIds.end()) return 0;
    return it->second;
}

OrderBook::OrderIdx OrderBook::OrderStore::allocate(const Order& o) {
    OrderIdx idx = kNoOrder;
    if (!freeList.empty()) {
        idx = freeList.back();
        freeList.pop_back();
    } else {
        idx = static_cast<OrderIdx>(id.size());
        id.push_back(0);
        price.push_back(0);
        qty.push_back(0);
        hidden.push_back(0);
        peak.push_back(0);
        pegType.push_back(0);
        pegOffset.push_back(0);
        type.push_back(0);
        side.push_back(0);
        expiry.push_back(-1);
        owner.push_back(0);
        prev.push_back(kNoOrder);
        next.push_back(kNoOrder);
    }

    id[idx] = o.id;
    price[idx] = o.priceTicks;
    qty[idx] = o.quantity;
    hidden[idx] = o.hiddenQty;
    peak[idx] = o.displayQty;
    pegType[idx] = static_cast<int8_t>(o.pegType);
    pegOffset[idx] = o.pegOffsetTicks;
    type[idx] = static_cast<uint8_t>(o.type);
    side[idx] = static_cast<uint8_t>(o.side);
    expiry[idx] = o.expirySeconds;
    owner[idx] = internOwner(o.owner);
    prev[idx] = kNoOrder;
    next[idx] = kNoOrder;
    return idx;
}

void OrderBook::OrderStore::free(OrderIdx idx) {
    if (idx == kNoOrder) return;
    if (static_cast<size_t>(idx) >= id.size()) return;
    prev[idx] = kNoOrder;
    next[idx] = kNoOrder;
    hidden[idx] = 0;
    peak[idx] = 0;
    pegType[idx] = 0;
    pegOffset[idx] = 0;
    type[idx] = 0;
    freeList.push_back(idx);
}

// ---- MapSide ----
Price OrderBook::MapSide::bestPrice() const {
    if (levels_.empty()) {
        return (side_ == OrderSide::BUY) ? std::numeric_limits<Price>::min()
                                         : std::numeric_limits<Price>::max();
    }
    return (side_ == OrderSide::BUY) ? levels_.rbegin()->first : levels_.begin()->first;
}

OrderBook::LevelInfo* OrderBook::MapSide::bestLevel() {
    if (levels_.empty()) return nullptr;
    return (side_ == OrderSide::BUY) ? &levels_.rbegin()->second : &levels_.begin()->second;
}

const OrderBook::LevelInfo* OrderBook::MapSide::bestLevel() const {
    if (levels_.empty()) return nullptr;
    return (side_ == OrderSide::BUY) ? &levels_.rbegin()->second : &levels_.begin()->second;
}

OrderBook::LevelInfo* OrderBook::MapSide::find(Price px) {
    auto it = levels_.find(px);
    if (it == levels_.end()) return nullptr;
    return &it->second;
}

const OrderBook::LevelInfo* OrderBook::MapSide::find(Price px) const {
    auto it = levels_.find(px);
    if (it == levels_.end()) return nullptr;
    return &it->second;
}

OrderBook::LevelInfo& OrderBook::MapSide::getOrCreate(Price px) {
    auto it = levels_.find(px);
    if (it == levels_.end()) {
        it = levels_.emplace(px, LevelInfo{}).first;
    }
    return it->second;
}

// ---- FlatSide ----
Price OrderBook::FlatSide::bestPrice() const {
    if (levels_.empty()) {
        return (side_ == OrderSide::BUY) ? std::numeric_limits<Price>::min()
                                         : std::numeric_limits<Price>::max();
    }
    return (side_ == OrderSide::BUY) ? levels_.back().px : levels_.front().px;
}

OrderBook::LevelInfo* OrderBook::FlatSide::bestLevel() {
    if (levels_.empty()) return nullptr;
    return (side_ == OrderSide::BUY) ? &levels_.back().level : &levels_.front().level;
}

const OrderBook::LevelInfo* OrderBook::FlatSide::bestLevel() const {
    if (levels_.empty()) return nullptr;
    return (side_ == OrderSide::BUY) ? &levels_.back().level : &levels_.front().level;
}

OrderBook::LevelInfo* OrderBook::FlatSide::find(Price px) {
    auto it = std::lower_bound(levels_.begin(), levels_.end(), px,
                               [](const FlatEntry& e, Price p) { return e.px < p; });
    if (it == levels_.end() || it->px != px) return nullptr;
    return &it->level;
}

const OrderBook::LevelInfo* OrderBook::FlatSide::find(Price px) const {
    auto it = std::lower_bound(levels_.begin(), levels_.end(), px,
                               [](const FlatEntry& e, Price p) { return e.px < p; });
    if (it == levels_.end() || it->px != px) return nullptr;
    return &it->level;
}

OrderBook::LevelInfo& OrderBook::FlatSide::getOrCreate(Price px) {
    auto it = std::lower_bound(levels_.begin(), levels_.end(), px,
                               [](const FlatEntry& e, Price p) { return e.px < p; });
    if (it == levels_.end() || it->px != px) {
        it = levels_.insert(it, FlatEntry{px, LevelInfo{}});
    }
    return it->level;
}

bool OrderBook::FlatSide::validate(std::string* err) const {
    for (size_t i = 1; i < levels_.size(); ++i) {
        if (levels_[i - 1].px >= levels_[i].px) {
            if (err) *err = "FlatSide levels are not strictly ascending by price";
            return false;
        }
    }
    return true;
}

void OrderBook::FlatSide::erase(Price px) {
    auto it = std::lower_bound(levels_.begin(), levels_.end(), px,
                               [](const FlatEntry& e, Price p) { return e.px < p; });
    if (it != levels_.end() && it->px == px) levels_.erase(it);
}

// ---- LadderSide ----
// A ladder allocates one slot per tick across its whole range, on both sides.
// Guard the range before converting to int: a wide range at a fine tick scale
// (say $1-$500 at 4 decimals) silently overflowed the int cast and then indexed
// past the end of the level vectors.
static constexpr int64_t kMaxLadderTicks = 64 * 1024 * 1024; // ~2.3 GB/side worst case

OrderBook::LadderSide::LadderSide(OrderSide side, Price minPx, Price maxPx)
    : side_(side), minPx_(minPx), maxPx_(maxPx) {
    if (maxPx_ < minPx_) {
        throw std::invalid_argument("ladder max < min");
    }
    const auto distance = static_cast<uint64_t>(maxPx_) - static_cast<uint64_t>(minPx_);
    if (distance >= kMaxLadderTicks)
        throw std::invalid_argument("ladder range too large, use --backend flat");
    const auto span = distance + 1;
    range_ = static_cast<int>(span);
    const size_t words = (static_cast<size_t>(range_) + 63) / 64;
    bits_.assign(words, 0ull);
    summary_.assign((words + 63) / 64, 0ull);
    levels_.resize(static_cast<size_t>(range_));
}

void OrderBook::LadderSide::setBit(int idx) {
    const size_t w = static_cast<size_t>(idx) >> 6;
    bits_[w] |= (1ull << (idx & 63));
    summary_[w >> 6] |= (1ull << (w & 63));
}

void OrderBook::LadderSide::clearBit(int idx) {
    const size_t w = static_cast<size_t>(idx) >> 6;
    bits_[w] &= ~(1ull << (idx & 63));
    if (bits_[w] == 0ull) summary_[w >> 6] &= ~(1ull << (w & 63));
}

// Lowest active index >= idx, or -1.
int OrderBook::LadderSide::nextActiveFrom(int idx) const {
    if (idx < 0) idx = 0;
    if (idx >= range_) return -1;
    size_t w = static_cast<size_t>(idx) >> 6;
    uint64_t word = bits_[w] & (~0ull << (idx & 63));
    if (word) return static_cast<int>(w * 64 + static_cast<size_t>(__builtin_ctzll(word)));

    // Skip whole empty words via the summary layer.
    size_t sw = (w + 1) >> 6;
    uint64_t sword = (w + 1 < bits_.size()) ? (summary_[sw] & (~0ull << ((w + 1) & 63))) : 0ull;
    while (true) {
        if (sword) {
            const size_t nw = sw * 64 + static_cast<size_t>(__builtin_ctzll(sword));
            const uint64_t b = bits_[nw];
            if (b) return static_cast<int>(nw * 64 + static_cast<size_t>(__builtin_ctzll(b)));
            sword &= sword - 1;
            continue;
        }
        if (++sw >= summary_.size()) return -1;
        sword = summary_[sw];
    }
}

// Highest active index <= idx, or -1.
int OrderBook::LadderSide::prevActiveFrom(int idx) const {
    if (idx >= range_) idx = range_ - 1;
    if (idx < 0) return -1;
    size_t w = static_cast<size_t>(idx) >> 6;
    const int bit = idx & 63;
    uint64_t word = bits_[w] & (bit == 63 ? ~0ull : ((1ull << (bit + 1)) - 1));
    if (word) return static_cast<int>(w * 64 + static_cast<size_t>(63 - __builtin_clzll(word)));

    if (w == 0) return -1;
    size_t sw = (w - 1) >> 6;
    const int sbit = static_cast<int>((w - 1) & 63);
    uint64_t sword = summary_[sw] & (sbit == 63 ? ~0ull : ((1ull << (sbit + 1)) - 1));
    while (true) {
        if (sword) {
            const size_t nw = sw * 64 + static_cast<size_t>(63 - __builtin_clzll(sword));
            const uint64_t b = bits_[nw];
            if (b) return static_cast<int>(nw * 64 + static_cast<size_t>(63 - __builtin_clzll(b)));
            sword &= sword - 1;
            continue;
        }
        if (sw == 0) return -1;
        --sw;
        sword = summary_[sw];
    }
}

void OrderBook::LadderSide::activate(int idx) {
    if (idx < 0 || idx >= range_) return;
    if (isActive(idx)) return;
    setBit(idx);
    ++activeCount_;
    if (bestIdx_ == -1)
        bestIdx_ = idx;
    else if (side_ == OrderSide::BUY) {
        if (idx > bestIdx_) bestIdx_ = idx;
    } else {
        if (idx < bestIdx_) bestIdx_ = idx;
    }
}

void OrderBook::LadderSide::deactivate(int idx) {
    if (idx < 0 || idx >= range_) return;
    if (!isActive(idx)) return;
    clearBit(idx);
    --activeCount_;
    if (bestIdx_ == idx) {
        bestIdx_ = (side_ == OrderSide::BUY) ? prevActiveFrom(idx - 1) : nextActiveFrom(idx + 1);
    }
}

bool OrderBook::LadderSide::validate(std::string* err) const {
    int counted = 0;
    int lowest = -1, highest = -1;
    for (int i = 0; i < range_; ++i) {
        const bool on = isActive(i);
        const bool summaryOn =
            (summary_[(static_cast<size_t>(i) >> 6) >> 6] >> ((static_cast<size_t>(i) >> 6) & 63)) &
            1ull;
        if (on && !summaryOn) {
            if (err) *err = "LadderSide summary bit clear for a word containing an active level";
            return false;
        }
        if (on) {
            ++counted;
            if (lowest < 0) lowest = i;
            highest = i;
        }
    }
    if (counted != activeCount_) {
        if (err) *err = "LadderSide activeCount_ disagrees with the bitmap";
        return false;
    }
    // A set summary bit with no bits under it would make a scan walk past live
    // levels, so check the reverse direction too.
    for (size_t w = 0; w < bits_.size(); ++w) {
        const bool summaryOn = (summary_[w >> 6] >> (w & 63)) & 1ull;
        if (summaryOn != (bits_[w] != 0ull)) {
            if (err) *err = "LadderSide summary layer disagrees with its bitmap word";
            return false;
        }
    }
    const int wantBest = (side_ == OrderSide::BUY) ? highest : lowest;
    if (bestIdx_ != wantBest) {
        if (err) *err = "LadderSide bestIdx_ is not the best active level";
        return false;
    }
    return true;
}

Price OrderBook::LadderSide::bestPrice() const {
    if (bestIdx_ < 0) {
        return (side_ == OrderSide::BUY) ? std::numeric_limits<Price>::min()
                                         : std::numeric_limits<Price>::max();
    }
    return priceAt(bestIdx_);
}

OrderBook::LevelInfo* OrderBook::LadderSide::bestLevel() {
    if (bestIdx_ < 0) return nullptr;
    return &levels_[static_cast<size_t>(bestIdx_)];
}

const OrderBook::LevelInfo* OrderBook::LadderSide::bestLevel() const {
    if (bestIdx_ < 0) return nullptr;
    return &levels_[static_cast<size_t>(bestIdx_)];
}

OrderBook::LevelInfo* OrderBook::LadderSide::find(Price px) {
    if (!inRange(px)) return nullptr;
    int idx = indexOf(px);
    if (!isActive(idx)) return nullptr;
    return &levels_[static_cast<size_t>(idx)];
}

const OrderBook::LevelInfo* OrderBook::LadderSide::find(Price px) const {
    if (!inRange(px)) return nullptr;
    int idx = indexOf(px);
    if (!isActive(idx)) return nullptr;
    return &levels_[static_cast<size_t>(idx)];
}

OrderBook::LevelInfo& OrderBook::LadderSide::getOrCreate(Price px) {
    if (!inRange(px)) {
        throw std::out_of_range("ladder price out of range");
    }
    int idx = indexOf(px);
    if (!isActive(idx)) activate(idx);
    return levels_[static_cast<size_t>(idx)];
}

void OrderBook::LadderSide::erase(Price px) {
    if (!inRange(px)) return;
    int idx = indexOf(px);
    if (isActive(idx)) deactivate(idx);
}

// ---- OrderBook ----
OrderBook::OrderBook(int64_t tickScale, BookBackend backend, Price ladderMin, Price ladderMax,
                     size_t orderPoolBytes, size_t orderPoolOrders)
    : backend_(backend), ladderMin_(ladderMin), ladderMax_(ladderMax), orderPoolBytes_(orderPoolBytes),
      orderPoolOrders_(orderPoolOrders), tickScale_(tickScale) {
    if (tickScale_ <= 0 || tickScale_ > INT64_MAX / 2) {
        throw std::invalid_argument("tickScale outside supported range");
    }
    priceDecimals_ = decimalsForTickScale(tickScale_);

    constexpr size_t kOrderSlotBytes = 64;
    size_t slots = 0;
    if (orderPoolOrders_ > 0) {
        slots = orderPoolOrders_;
    } else if (orderPoolBytes_ > 0) {
        slots = orderPoolBytes_ / kOrderSlotBytes;
    }
    if (slots > 0) {
        store_.preallocate(slots);
        idIndex_.reserve(slots + slots / 2 + 16);
        expiryIndex_.reserve(slots / 4 + 16);
        store_.ownerIds.reserve(256);
    }

    switch (backend_) {
    case BookBackend::MAP:
        sides_ = MapPair{};
        break;
    case BookBackend::FLAT:
        sides_ = FlatPair{};
        break;
    case BookBackend::LADDER:
        sides_ = LadderPair{ladderMin_, ladderMax_};
        break;
    }
}

OrderBook::~OrderBook() = default;

bool OrderBook::priceInRange(Price px) const {
    if (px <= 0 || px > std::numeric_limits<Price>::max() / 2) return false;
    if (backend_ != BookBackend::LADDER) return true;
    return px >= ladderMin_ && px <= ladderMax_;
}

void OrderBook::setKeepTrades(bool keep) {
    keepTrades_ = keep;
}

void OrderBook::setAuctionMode(bool on) {
    auctionMode_ = on;
}

// Build a Rejected result. Invariant: a reject never carries fills, because a
// rejected message never reached the book.
static OrderBook::ApplyResult rejected(RejectReason r) {
    return {ExecStatus::Rejected, r, CancelReason::NONE, 0, 0};
}

// Build the terminal result of an order that did reach the book, from what it
// traded and what (if anything) is left over. `remaining` is the quantity that
// could not be filled; `rested` says whether that remainder is now on the book.
static OrderBook::ApplyResult executed(int filledQty, __int128_t notionalTicks, int remaining,
                                       bool rested) {
    OrderBook::ApplyResult r;
    r.filledQty = filledQty;
    r.avgPxTicks = (filledQty > 0) ? static_cast<Price>(notionalTicks / filledQty) : 0;
    if (remaining <= 0)
        r.status = ExecStatus::Filled;
    else if (rested)
        r.status = ExecStatus::Resting;
    else {
        r.status = ExecStatus::CanceledUnfilled;
        r.cancel = CancelReason::NO_LIQUIDITY;
    }
    return r;
}

// A peak limits displayed resting volume. An incoming order can trade its full size.
static void setDisplayedQuantity(Order& o) {
    o.hiddenQty = 0;
    if (o.displayQty > 0 && o.displayQty < o.quantity) {
        o.hiddenQty = o.quantity - o.displayQty;
        o.quantity = o.displayQty;
    }
}

OrderBook::ApplyResult OrderBook::addOrder(Order& o) {
    if (o.quantity <= 0) return rejected(RejectReason::INVALID_QTY);
    if (o.displayQty < 0) return rejected(RejectReason::INVALID_QTY);
    if (o.displayQty > 0 && o.displayQty > o.quantity) return rejected(RejectReason::INVALID_QTY);
    // Pegged orders receive their price from the current book.
    const bool derivesPrice = (o.pegType != PegType::NONE);
    if (o.type == OrderType::LIMIT && !derivesPrice) {
        if (o.priceTicks <= 0) return rejected(RejectReason::INVALID_PRICE);
        if (!priceInRange(o.priceTicks)) return rejected(RejectReason::INVALID_PRICE);
    }
    if (o.pegType != PegType::NONE && o.type != OrderType::LIMIT)
        return rejected(RejectReason::INVALID_PEG);
    if (o.id == 0) {
        while (idIndex_.find(nextOrderId_) != idIndex_.end()) {
            ++nextOrderId_;
        }
        o.id = nextOrderId_++;
    }
    if (idIndex_.find(o.id) != idIndex_.end()) return rejected(RejectReason::DUPLICATE_ID);

    return withSides([&](auto& sides) -> ApplyResult {
        if (auctionMode_) {
            if (o.type == OrderType::MARKET) return rejected(RejectReason::INVALID_AUCTION);
            if (o.tif == TimeInForce::IOC || o.tif == TimeInForce::FOK)
                return rejected(RejectReason::INVALID_AUCTION);
            if (o.pegType != PegType::NONE) return rejected(RejectReason::INVALID_AUCTION);
            setDisplayedQuantity(o);
            restOrder(sides, o);
            emitQuote(o.timestamp);
            // During a call auction nothing trades until the uncross.
            return executed(0, 0, o.quantity + o.hiddenQty, /*rested=*/true);
        }

        if (o.pegType != PegType::NONE) {
            auto pegPx = computePegPrice(o.side, o.pegType, o.pegOffsetTicks);
            if (!pegPx) return rejected(RejectReason::INVALID_PEG);
            o.priceTicks = *pegPx;
            if (!priceInRange(o.priceTicks)) return rejected(RejectReason::INVALID_PRICE);
        }

        const int incomingTotal = o.quantity;

        FillAccum fills;
        if (o.side == OrderSide::BUY)
            match<OrderSide::BUY>(sides, o, fills);
        else
            match<OrderSide::SELL>(sides, o, fills);

        const int remaining = incomingTotal - fills.qty;

        // A remainder rests only for a limit order whose time-in-force allows
        // it. MARKET, IOC and FOK remainders are eliminated, uniformly, whether
        // the order filled nothing or filled most of its size.
        const bool mayRest =
            (o.type == OrderType::LIMIT) && o.tif != TimeInForce::IOC && o.tif != TimeInForce::FOK;
        if (remaining > 0 && mayRest) {
            setDisplayedQuantity(o);
            restOrder(sides, o);
        } else if (fills.qty > 0) {
            updateBestOnChange(sides);
            repricePeggedOrders(sides);
        }
        emitQuote(o.timestamp);
        return executed(fills.qty, fills.notionalTicks, remaining, mayRest);
    });
}

// Result of a successful cancel/modify: the message was accepted and applied.
static OrderBook::ApplyResult accepted() {
    return {ExecStatus::Accepted, RejectReason::NONE, CancelReason::NONE, 0, 0};
}

OrderBook::ApplyResult OrderBook::cancelOrder(int orderId, const std::string& ts) {
    return withSides([&](auto& sides) -> ApplyResult {
        auto it = idIndex_.find(orderId);
        if (it == idIndex_.end()) return rejected(RejectReason::UNKNOWN_ID);
        auto [side, px, idx] = it->second;
        auto& book = (side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
        auto* lvl = book.find(px);
        if (!lvl) return rejected(RejectReason::UNKNOWN_ID);
        lvl->totalQty -= store_.qty[idx];
        levelRemove(*lvl, idx);
        idIndex_.erase(it);
        if (store_.pegType[idx] != 0) peggedIds_.erase(orderId);
        removeExpiryIndex(orderId);
        if (levelEmpty(*lvl)) book.erase(px);
        store_.free(idx);
        updateBestOnChange(sides);
        repricePeggedOrders(sides);
        emitQuote(ts);
        return accepted();
    });
}

OrderBook::ApplyResult OrderBook::modifyOrder(int orderId, Price newPxTicks, int newQty,
                                              const std::string& ts) {
    if (newQty <= 0) return rejected(RejectReason::INVALID_QTY);
    if (newPxTicks <= 0) return rejected(RejectReason::INVALID_PRICE);
    if (!priceInRange(newPxTicks)) return rejected(RejectReason::INVALID_PRICE);

    return withSides([&](auto& sides) -> ApplyResult {
        auto itIdx = idIndex_.find(orderId);
        if (itIdx == idIndex_.end()) return rejected(RejectReason::UNKNOWN_ID);

        auto [side, oldPx, idx] = itIdx->second;
        auto& fromBook = (side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
        auto* lvl = fromBook.find(oldPx);
        if (!lvl) return rejected(RejectReason::UNKNOWN_ID);

        // A reduction retains time priority. An increase or price change rejoins the tail.
        const int total = store_.qty[idx] + store_.hidden[idx];
        if (newPxTicks == oldPx && newQty <= total && store_.pegType[idx] == 0) {
            const int displayed = std::min(newQty, store_.qty[idx]);
            lvl->totalQty -= store_.qty[idx] - displayed;
            store_.qty[idx] = displayed;
            store_.hidden[idx] = newQty - displayed;
            updateBestOnChange(sides);
            emitQuote(ts);
            return accepted();
        }

        idIndex_.erase(itIdx);
        lvl->totalQty -= store_.qty[idx];
        levelRemove(*lvl, idx);
        removeExpiryIndex(orderId);
        if (levelEmpty(*lvl)) fromBook.erase(oldPx);
        if (store_.pegType[idx] != 0) peggedIds_.erase(orderId);

        Order incoming(orderId, ts, side, OrderType::LIMIT, TimeInForce::GTC, newPxTicks, newQty,
                       store_.ownerName(store_.owner[idx]), store_.expiry[idx], store_.peak[idx]);
        FillAccum fills;
        if (!auctionMode_) {
            if (side == OrderSide::BUY)
                match<OrderSide::BUY>(sides, incoming, fills);
            else
                match<OrderSide::SELL>(sides, incoming, fills);
        }
        if (incoming.quantity > 0) {
            setDisplayedQuantity(incoming);
            store_.price[idx] = newPxTicks;
            store_.qty[idx] = incoming.quantity;
            store_.hidden[idx] = incoming.hiddenQty;
            store_.peak[idx] = incoming.displayQty;
            store_.pegType[idx] = static_cast<int8_t>(incoming.pegType);
            store_.pegOffset[idx] = incoming.pegOffsetTicks;
            restOrder(sides, idx);
        } else {
            store_.free(idx);
            updateBestOnChange(sides);
            repricePeggedOrders(sides);
        }
        emitQuote(ts);
        auto result = accepted();
        result.filledQty = fills.qty;
        if (fills.qty) result.avgPxTicks = static_cast<Price>(fills.notionalTicks / fills.qty);
        return result;
    });
}

std::optional<OrderSide> OrderBook::sideOf(int orderId) const {
    auto it = idIndex_.find(orderId);
    if (it == idIndex_.end()) return std::nullopt;
    return std::get<0>(it->second);
}

const std::string& OrderBook::ownerOf(int orderId) const {
    static const std::string kNone;
    auto it = idIndex_.find(orderId);
    if (it == idIndex_.end()) return kNone;
    const OrderIdx idx = std::get<2>(it->second);
    if (!store_.valid(idx)) return kNone;
    return store_.ownerName(store_.owner[idx]);
}

bool OrderBook::hasOrder(int orderId) const {
    return idIndex_.find(orderId) != idIndex_.end();
}

bool OrderBook::bestBidAsk(double& bid, int& bidQty, double& ask, int& askQty) const {
    bool hasBid = bestBidPx_ != std::numeric_limits<Price>::min();
    bool hasAsk = bestAskPx_ != std::numeric_limits<Price>::max();
    if (!hasBid || !hasAsk) return false;
    bid = fromTicks(bestBidPx_);
    bidQty = static_cast<int>(std::min<int64_t>(bestBidQty_, INT32_MAX));
    ask = fromTicks(bestAskPx_);
    askQty = static_cast<int>(std::min<int64_t>(bestAskQty_, INT32_MAX));
    return true;
}

bool OrderBook::bestBid(double& bid, int& bidQty) const {
    if (bestBidPx_ == std::numeric_limits<Price>::min()) return false;
    bid = fromTicks(bestBidPx_);
    bidQty = static_cast<int>(std::min<int64_t>(bestBidQty_, INT32_MAX));
    return true;
}

bool OrderBook::bestAsk(double& ask, int& askQty) const {
    if (bestAskPx_ == std::numeric_limits<Price>::max()) return false;
    ask = fromTicks(bestAskPx_);
    askQty = static_cast<int>(std::min<int64_t>(bestAskQty_, INT32_MAX));
    return true;
}

double OrderBook::midPrice() const {
    if (bestBidPx_ == std::numeric_limits<Price>::min() ||
        bestAskPx_ == std::numeric_limits<Price>::max()) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return (fromTicks(bestBidPx_) + fromTicks(bestAskPx_)) * 0.5;
}

double OrderBook::spread() const {
    if (bestBidPx_ == std::numeric_limits<Price>::min() ||
        bestAskPx_ == std::numeric_limits<Price>::max()) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return fromTicks(bestAskPx_ - bestBidPx_);
}

std::optional<Price> OrderBook::referencePriceTicks() const {
    if (lastTradePxTicks_) return lastTradePxTicks_;
    if (bestBidPx_ != std::numeric_limits<Price>::min() &&
        bestAskPx_ != std::numeric_limits<Price>::max()) {
        return (bestBidPx_ + bestAskPx_) / 2;
    }
    return std::nullopt;
}

void OrderBook::dumpSnapshot(std::ostream& os, int depth) const {
    os << "=== SNAPSHOT ===\n";
    printBook(os, depth);
    os << "================\n";
}

void OrderBook::printBook(std::ostream& os, int depth) const {
    os << "----- ORDER BOOK -----\n";
    withSides([&](const auto& sides) {
        int printed = 0;
        const auto& asks = asksOf(sides);
        asks.forEachLevel([&](Price px, const LevelInfo& lvl) {
            if (printed >= depth) return false;
            os << "ASK " << formatPrice(px, tickScale_, priceDecimals_) << " x " << lvl.totalQty << "\n";
            ++printed;
            return true;
        });
        printed = 0;
        const auto& bids = bidsOf(sides);
        bids.forEachLevel([&](Price px, const LevelInfo& lvl) {
            if (printed >= depth) return false;
            os << "BID " << formatPrice(px, tickScale_, priceDecimals_) << " x " << lvl.totalQty << "\n";
            ++printed;
            return true;
        });
    });

    if (bestBidPx_ != std::numeric_limits<Price>::min() &&
        bestAskPx_ != std::numeric_limits<Price>::max()) {
        os << "BestBid " << fromTicks(bestBidPx_) << " (" << bestBidQty_ << "), "
           << "BestAsk " << fromTicks(bestAskPx_) << " (" << bestAskQty_ << ")"
           << " | Spread " << spread() << " | Mid " << midPrice() << "\n";
    } else {
        os << "No full top-of-book.\n";
    }
}

void OrderBook::onTick(const std::string&) {
    ++tick_;
}

std::vector<int> OrderBook::expireOrders(int64_t nowSeconds, const std::string& timestamp) {
    std::vector<int> expired;
    auto it = expiryQueue_.begin();
    while (it != expiryQueue_.end() && it->first <= nowSeconds) {
        expired.push_back(it->second);
        expiryIndex_.erase(it->second);
        it = expiryQueue_.erase(it);
    }
    for (int id : expired) {
        (void)cancelOrder(id, timestamp);
    }
    return expired;
}

int64_t OrderBook::runAuction(const std::string& timestamp) {
    return withSides([&](auto& sides) -> int64_t {
        auto& bids = bidsOf(sides);
        auto& asks = asksOf(sides);
        if (bids.empty() || asks.empty()) return 0;

        std::vector<Price> prices;
        prices.reserve(bids.levelCount() + asks.levelCount());
        bids.forEachLevel([&](Price px, const LevelInfo&) {
            prices.push_back(px);
            return true;
        });
        asks.forEachLevel([&](Price px, const LevelInfo&) {
            prices.push_back(px);
            return true;
        });
        if (prices.empty()) return 0;
        std::sort(prices.begin(), prices.end());
        prices.erase(std::unique(prices.begin(), prices.end()), prices.end());

        int64_t bestExec = -1;
        int64_t bestImb = std::numeric_limits<int64_t>::max();
        Price bestPx = prices.front();
        for (Price p : prices) {
            int64_t demand = 0;
            int64_t supply = 0;
            bids.forEachLevel([&](Price px, const LevelInfo& lvl) {
                if (px < p) return false;
                demand += executableQty(lvl);
                return true;
            });
            asks.forEachLevel([&](Price px, const LevelInfo& lvl) {
                if (px > p) return false;
                supply += executableQty(lvl);
                return true;
            });
            int64_t exec = std::min(demand, supply);
            int64_t imb = std::abs(demand - supply);
            if (exec > bestExec || (exec == bestExec && imb < bestImb) ||
                (exec == bestExec && imb == bestImb && p > bestPx)) {
                bestExec = exec;
                bestImb = imb;
                bestPx = p;
            }
        }
        if (bestExec <= 0) return 0;

        int64_t executedQty = 0;
        while (!bids.empty() && !asks.empty()) {
            Price bidPx = bids.bestPrice();
            Price askPx = asks.bestPrice();
            if (bidPx < bestPx || askPx > bestPx) break;
            auto* bidLvl = bids.bestLevel();
            auto* askLvl = asks.bestLevel();
            if (!bidLvl || !askLvl) break;
            if (bidLvl->head == kNoOrder || askLvl->head == kNoOrder) break;

            OrderIdx bidIdx = bidLvl->head;
            OrderIdx askIdx = askLvl->head;
            int traded = std::min(store_.qty[bidIdx], store_.qty[askIdx]);
            logTrade(timestamp, bestPx, traded, store_.id[bidIdx], store_.id[askIdx],
                     store_.owner[bidIdx], store_.owner[askIdx]);
            executedQty += traded;

            store_.qty[bidIdx] -= traded;
            store_.qty[askIdx] -= traded;
            bidLvl->totalQty -= traded;
            askLvl->totalQty -= traded;
            ++stats_.fills;

            if (store_.qty[bidIdx] == 0) {
                if (store_.hidden[bidIdx] > 0 && store_.peak[bidIdx] > 0) {
                    refreshIceberg(*bidLvl, bidIdx);
                    ++stats_.partialFills;
                } else {
                    idIndex_.erase(store_.id[bidIdx]);
                    if (store_.pegType[bidIdx] != 0) peggedIds_.erase(store_.id[bidIdx]);
                    removeExpiryIndex(store_.id[bidIdx]);
                    levelRemove(*bidLvl, bidIdx);
                    store_.free(bidIdx);
                    ++stats_.fullFills;
                }
            } else {
                ++stats_.partialFills;
            }
            if (store_.qty[askIdx] == 0) {
                if (store_.hidden[askIdx] > 0 && store_.peak[askIdx] > 0) {
                    refreshIceberg(*askLvl, askIdx);
                    ++stats_.partialFills;
                } else {
                    idIndex_.erase(store_.id[askIdx]);
                    if (store_.pegType[askIdx] != 0) peggedIds_.erase(store_.id[askIdx]);
                    removeExpiryIndex(store_.id[askIdx]);
                    levelRemove(*askLvl, askIdx);
                    store_.free(askIdx);
                    ++stats_.fullFills;
                }
            } else {
                ++stats_.partialFills;
            }

            if (levelEmpty(*bidLvl)) bids.erase(bidPx);
            if (levelEmpty(*askLvl)) asks.erase(askPx);
        }

        updateBestOnChange(sides);
        repricePeggedOrders(sides);
        emitQuote(timestamp);
        return executedQty;
    });
}

int64_t OrderBook::executableQty(const LevelInfo& level) const {
    int64_t quantity = level.totalQty;
    for (OrderIdx i = level.head; i != kNoOrder; i = store_.next[i])
        quantity += store_.hidden[i];
    return quantity;
}

bool OrderBook::wouldSelfTrade(const Order& incoming) const {
    uint32_t incomingOwner = store_.lookupOwner(incoming.owner);
    if (incomingOwner == 0) return false;

    return withSides([&](const auto& sides) {
        const auto& opp = (incoming.side == OrderSide::BUY) ? asksOf(sides) : bidsOf(sides);
        auto crosses = [&](Price topPx) {
            if (incoming.type == OrderType::MARKET) return true;
            if (incoming.side == OrderSide::BUY) return topPx <= incoming.priceTicks;
            return topPx >= incoming.priceTicks;
        };
        int64_t remaining = incoming.quantity;
        bool found = false;
        opp.forEachLevel([&](Price px, const LevelInfo& lvl) {
            if (!crosses(px)) return false;
            int64_t reserve = 0;
            for (OrderIdx cur = lvl.head; cur != kNoOrder; cur = store_.next[cur]) {
                if (store_.owner[cur] == incomingOwner) {
                    found = true;
                    return false;
                }
                // Replenished peaks rejoin the tail after all currently visible orders.
                remaining -= store_.qty[cur];
                if (remaining <= 0 && !auctionMode_) return false;
                reserve += store_.hidden[cur];
            }
            remaining -= reserve;
            return auctionMode_ || remaining > 0;
        });
        return found;
    });
}

bool OrderBook::checkInvariants(std::string* err) const {
    if (!auctionMode_ && bestBidPx_ >= bestAskPx_) {
        if (err) *err = "crossed book outside an auction";
        return false;
    }
    size_t countedOrders = 0;

    // Backend-internal structure first: the ladder's occupancy bitmap, its
    // summary layer, its active count and its cached best index must all agree,
    // and the flat side's vector must stay sorted. If those drift, every check
    // below still passes while lookups quietly return the wrong level.
    bool sidesOk = withSides(
        [&](const auto& sides) { return asksOf(sides).validate(err) && bidsOf(sides).validate(err); });
    if (!sidesOk) return false;

    bool ok = withSides([&](const auto& sides) {
        const auto& asks = asksOf(sides);
        const auto& bids = bidsOf(sides);
        bool okLocal = true;
        asks.forEachLevel([&](Price, const LevelInfo& lvl) {
            int64_t sum = 0;
            OrderIdx prev = kNoOrder;
            size_t count = 0;
            for (OrderIdx cur = lvl.head; cur != kNoOrder; cur = store_.next[cur]) {
                if (store_.prev[cur] != prev) {
                    if (err) *err = "Ask level prev link mismatch";
                    okLocal = false;
                    return false;
                }
                if (store_.qty[cur] <= 0) {
                    if (err) *err = "order has no displayed quantity";
                    return false;
                }
                sum += store_.qty[cur];
                prev = cur;
                ++count;
            }
            if (prev != lvl.tail) {
                if (err) *err = "Ask level tail mismatch";
                okLocal = false;
                return false;
            }
            if (sum != lvl.totalQty) {
                if (err) *err = "Ask level totalQty mismatch";
                okLocal = false;
                return false;
            }
            countedOrders += count;
            return true;
        });
        if (!okLocal) return false;
        bids.forEachLevel([&](Price, const LevelInfo& lvl) {
            int64_t sum = 0;
            OrderIdx prev = kNoOrder;
            size_t count = 0;
            for (OrderIdx cur = lvl.head; cur != kNoOrder; cur = store_.next[cur]) {
                if (store_.prev[cur] != prev) {
                    if (err) *err = "Bid level prev link mismatch";
                    okLocal = false;
                    return false;
                }
                if (store_.qty[cur] <= 0) {
                    if (err) *err = "order has no displayed quantity";
                    return false;
                }
                sum += store_.qty[cur];
                prev = cur;
                ++count;
            }
            if (prev != lvl.tail) {
                if (err) *err = "Bid level tail mismatch";
                okLocal = false;
                return false;
            }
            if (sum != lvl.totalQty) {
                if (err) *err = "Bid level totalQty mismatch";
                okLocal = false;
                return false;
            }
            countedOrders += count;
            return true;
        });
        return okLocal;
    });
    if (!ok) return false;

    if (countedOrders != idIndex_.size()) {
        if (err) *err = "idIndex size mismatch";
        return false;
    }

    bool okIndex = withSides([&](const auto& sides) {
        const auto& asks = asksOf(sides);
        const auto& bids = bidsOf(sides);
        for (const auto& [id, tup] : idIndex_) {
            auto [side, px, idx] = tup;
            const auto& book = (side == OrderSide::BUY) ? bids : asks;
            const auto* lvl = book.find(px);
            if (!lvl) {
                if (err) *err = "idIndex points to missing price level";
                return false;
            }
            if (!store_.valid(idx) || store_.id[idx] != id) {
                if (err) *err = "idIndex node mismatch";
                return false;
            }
            if (!levelContains(*lvl, idx)) {
                if (err) *err = "idIndex node not in level";
                return false;
            }
        }
        return true;
    });
    if (!okIndex) return false;

    for (const auto& [id, it] : expiryIndex_) {
        if (idIndex_.find(id) == idIndex_.end()) {
            if (err) *err = "expiryIndex points to missing order";
            return false;
        }
        if (it == expiryQueue_.end() || it->second != id) {
            if (err) *err = "expiryQueue iterator mismatch";
            return false;
        }
    }
    return true;
}

// --------------- internals ---------------

template <typename Pair> void OrderBook::restOrder(Pair& sides, const Order& o) {
    OrderIdx idx = store_.allocate(o);
    restOrder(sides, idx);
}

template <typename Pair> void OrderBook::restOrder(Pair& sides, OrderIdx idx) {
    store_.prev[idx] = kNoOrder;
    store_.next[idx] = kNoOrder;
    auto& book =
        (static_cast<OrderSide>(store_.side[idx]) == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
    auto& lvl = book.getOrCreate(store_.price[idx]);
    levelPushBack(lvl, idx);
    lvl.totalQty += store_.qty[idx];
    idIndex_[store_.id[idx]] = {static_cast<OrderSide>(store_.side[idx]), store_.price[idx], idx};
    if (store_.expiry[idx] >= 0) addExpiryIndex(store_.id[idx], store_.expiry[idx]);
    if (store_.pegType[idx] != 0) peggedIds_.insert(store_.id[idx]);
    updateBestOnChange(sides);
    repricePeggedOrders(sides);
}

template <typename Pair> void OrderBook::updateBestOnChange(Pair& sides) {
    auto& bids = bidsOf(sides);
    auto& asks = asksOf(sides);
    if (bids.empty()) {
        bestBidPx_ = std::numeric_limits<Price>::min();
        bestBidQty_ = 0;
    } else {
        auto* lvl = bids.bestLevel();
        bestBidPx_ = bids.bestPrice();
        bestBidQty_ = lvl ? lvl->totalQty : 0;
    }
    if (asks.empty()) {
        bestAskPx_ = std::numeric_limits<Price>::max();
        bestAskQty_ = 0;
    } else {
        auto* lvl = asks.bestLevel();
        bestAskPx_ = asks.bestPrice();
        bestAskQty_ = lvl ? lvl->totalQty : 0;
    }
}

std::optional<Price> OrderBook::computePegPrice(OrderSide side, PegType peg, int offsetTicks) const {
    if (peg == PegType::NONE) return std::nullopt;
    // Pegged orders cannot provide their own reference price.
    auto reference = [&](OrderSide which) {
        return withSides([&](const auto& sides) {
            const auto& book = which == OrderSide::BUY ? bidsOf(sides) : asksOf(sides);
            std::optional<Price> result;
            book.forEachLevel([&](Price price, const LevelInfo& level) {
                for (auto i = level.head; i != kNoOrder; i = store_.next[i]) {
                    if (store_.pegType[i] == 0) {
                        result = price;
                        return false;
                    }
                }
                return true;
            });
            return result;
        });
    };
    auto same = reference(side);
    if (!same) return std::nullopt;
    Price ref = *same;
    if (peg == PegType::MID) {
        auto other = reference(side == OrderSide::BUY ? OrderSide::SELL : OrderSide::BUY);
        if (!other) return std::nullopt;
        ref = (*same + *other) / 2;
    }
    Price px = ref + static_cast<Price>(offsetTicks);
    if (side == OrderSide::BUY && bestAskPx_ != std::numeric_limits<Price>::max()) {
        if (px >= bestAskPx_) px = bestAskPx_ - 1;
    } else if (side == OrderSide::SELL && bestBidPx_ != std::numeric_limits<Price>::min()) {
        if (px <= bestBidPx_) px = bestBidPx_ + 1;
    }
    if (px <= 0 || px > std::numeric_limits<Price>::max() / 2) return std::nullopt;
    return px;
}

// Replenish an iceberg's visible peak from its hidden reserve. The refreshed
// slice goes to the back of the level: it loses time priority, as it would on a
// real venue.
void OrderBook::refreshIceberg(LevelInfo& lvl, OrderIdx idx) {
    int refill = std::min(store_.peak[idx], store_.hidden[idx]);
    if (refill <= 0) return;
    store_.hidden[idx] -= refill;
    levelRemove(lvl, idx);
    store_.qty[idx] = refill;
    levelPushBack(lvl, idx);
    lvl.totalQty += refill;
}

template <typename Pair> void OrderBook::repricePeggedOrders(Pair& sides) {
    if (pegging_ || peggedIds_.empty()) return;
    pegging_ = true;
    std::vector<int> toErase;
    for (int id : peggedIds_) {
        auto it = idIndex_.find(id);
        if (it == idIndex_.end()) {
            toErase.push_back(id);
            continue;
        }
        auto [side, oldPx, idx] = it->second;
        PegType peg = static_cast<PegType>(store_.pegType[idx]);
        if (peg == PegType::NONE) {
            toErase.push_back(id);
            continue;
        }
        auto maybePx = computePegPrice(side, peg, store_.pegOffset[idx]);
        if (!maybePx) continue;
        Price newPx = *maybePx;
        if (newPx == oldPx) continue;
        if (!priceInRange(newPx)) continue;

        auto& book = (side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
        auto* lvl = book.find(oldPx);
        if (!lvl) continue;
        lvl->totalQty -= store_.qty[idx];
        levelRemove(*lvl, idx);
        if (levelEmpty(*lvl)) book.erase(oldPx);
        store_.price[idx] = newPx;
        auto& newLvl = book.getOrCreate(newPx);
        levelPushBack(newLvl, idx);
        newLvl.totalQty += store_.qty[idx];
        idIndex_[id] = {side, newPx, idx};
        updateBestOnChange(sides);
    }
    for (int id : toErase)
        peggedIds_.erase(id);
    updateBestOnChange(sides);
    pegging_ = false;
}

void OrderBook::levelPushBack(LevelInfo& lvl, OrderIdx idx) {
    store_.prev[idx] = lvl.tail;
    store_.next[idx] = kNoOrder;
    if (lvl.tail != kNoOrder) {
        store_.next[lvl.tail] = idx;
    } else {
        lvl.head = idx;
    }
    lvl.tail = idx;
}

void OrderBook::levelRemove(LevelInfo& lvl, OrderIdx idx) {
    OrderIdx prev = store_.prev[idx];
    OrderIdx next = store_.next[idx];
    if (prev != kNoOrder)
        store_.next[prev] = next;
    else
        lvl.head = next;
    if (next != kNoOrder)
        store_.prev[next] = prev;
    else
        lvl.tail = prev;
    store_.prev[idx] = kNoOrder;
    store_.next[idx] = kNoOrder;
}

bool OrderBook::levelEmpty(const LevelInfo& lvl) const {
    return lvl.head == kNoOrder;
}

bool OrderBook::levelContains(const LevelInfo& lvl, OrderIdx idx) const {
    for (OrderIdx cur = lvl.head; cur != kNoOrder; cur = store_.next[cur]) {
        if (cur == idx) return true;
    }
    return false;
}

// Gathers top of book (and depth, if the sink wants it) and hands it to the
// sink. Change detection, formatting, sequence numbers and symbols are the
// sink's business -- all of that used to live here.
void OrderBook::emitQuote(const std::string& ts) {
    const size_t want = sink_->depthWanted();
    if (want == 0) return;

    QuoteEvent ev;
    ev.timestamp = ts;
    ev.hasBid = bestBidPx_ != std::numeric_limits<Price>::min();
    ev.hasAsk = bestAskPx_ != std::numeric_limits<Price>::max();
    if (ev.hasBid) {
        ev.bidPriceTicks = bestBidPx_;
        ev.bidQty = static_cast<int>(std::min<int64_t>(bestBidQty_, INT32_MAX));
    }
    if (ev.hasAsk) {
        ev.askPriceTicks = bestAskPx_;
        ev.askQty = static_cast<int>(std::min<int64_t>(bestAskQty_, INT32_MAX));
    }

    if (want > 1) {
        depthBids_.assign(want, BookLevel{});
        depthAsks_.assign(want, BookLevel{});
        size_t bidCount = 0, askCount = 0;
        withSides([&](const auto& sides) {
            bidsOf(sides).forEachLevel([&](Price px, const LevelInfo& lvl) {
                if (bidCount >= want) return false;
                depthBids_[bidCount++] = BookLevel{px, lvl.totalQty};
                return true;
            });
            asksOf(sides).forEachLevel([&](Price px, const LevelInfo& lvl) {
                if (askCount >= want) return false;
                depthAsks_[askCount++] = BookLevel{px, lvl.totalQty};
                return true;
            });
            return 0;
        });
        ev.bids = depthBids_.data();
        ev.asks = depthAsks_.data();
        ev.bidDepth = bidCount;
        ev.askDepth = askCount;
    }
    sink_->onQuote(ev);
}

void OrderBook::logTrade(const std::string& ts, Price pxTicks, int qty, int buyId, int sellId,
                         uint32_t buyOwnerId, uint32_t sellOwnerId) {
    if (keepTrades_) {
        trades_.push_back(Trade{ts, pxTicks, qty, buyId, sellId});
    }
    sink_->onTrade(TradeEvent{ts, pxTicks, qty, buyId, sellId, store_.ownerName(buyOwnerId),
                              store_.ownerName(sellOwnerId)});
    lastTradePxTicks_ = pxTicks;
    ++stats_.trades;
}

// Templated matcher (handles BUY or SELL).
// Trades are appended to `fills`; `incoming.quantity` is decremented in place.
template <OrderSide SIDE, typename Pair>
void OrderBook::match(Pair& sides, Order& incoming, FillAccum& fills) {
    // FOK pre-check. canFullyFill only reads level totals -- it never mutates
    // the book -- so a FOK that cannot fill in full emits zero trades rather
    // than filling and rolling back.
    if (incoming.tif == TimeInForce::FOK) {
        std::optional<Price> limit = (incoming.type == OrderType::LIMIT)
                                         ? std::optional<Price>(incoming.priceTicks)
                                         : std::nullopt;
        if (!canFullyFill(sides, SIDE, limit, incoming.quantity)) return;
    }

    const uint32_t takerOwner = store_.internOwner(incoming.owner);
    auto& opp = (SIDE == OrderSide::BUY) ? asksOf(sides) : bidsOf(sides);
    auto crosses = [&](Price topPx) {
        if (incoming.type == OrderType::MARKET) return true;
        if constexpr (SIDE == OrderSide::BUY)
            return topPx <= incoming.priceTicks;
        else
            return topPx >= incoming.priceTicks;
    };

    while (incoming.quantity > 0 && !opp.empty()) {
        Price px = opp.bestPrice();
        if (!crosses(px)) break;
        auto* lvl = opp.bestLevel();
        if (!lvl) break;

        while (incoming.quantity > 0 && lvl->head != kNoOrder) {
            OrderIdx maker = lvl->head;
            int makerBefore = store_.qty[maker];
            int traded = std::min(incoming.quantity, store_.qty[maker]);
            if constexpr (SIDE == OrderSide::BUY)
                logTrade(incoming.timestamp, px, traded, incoming.id, store_.id[maker], takerOwner,
                         store_.owner[maker]);
            else
                logTrade(incoming.timestamp, px, traded, store_.id[maker], incoming.id,
                         store_.owner[maker], takerOwner);

            incoming.quantity -= traded;
            store_.qty[maker] -= traded;
            lvl->totalQty -= traded;
            fills.qty += traded;
            fills.notionalTicks += static_cast<__int128_t>(px) * traded;
            ++stats_.fills;
            if (store_.qty[maker] == 0) {
                if (store_.hidden[maker] > 0 && store_.peak[maker] > 0) {
                    refreshIceberg(*lvl, maker);
                    ++stats_.partialFills;
                } else {
                    idIndex_.erase(store_.id[maker]);
                    if (store_.pegType[maker] != 0) peggedIds_.erase(store_.id[maker]);
                    removeExpiryIndex(store_.id[maker]);
                    levelRemove(*lvl, maker);
                    store_.free(maker);
                    ++stats_.fullFills;
                }
            } else if (store_.qty[maker] < makerBefore) {
                ++stats_.partialFills;
            }
        }
        if (levelEmpty(*lvl)) opp.erase(px);
        // Reprice only after the entire incoming order has finished matching.
        // The FOK feasibility check and execution must see the same prices.
    }
}

template <typename Pair>
bool OrderBook::canFullyFill(Pair& sides, OrderSide side, std::optional<Price> limitPx, int qty) const {
    int64_t need = qty;
    if (side == OrderSide::BUY) {
        const auto& asks = asksOf(sides);
        asks.forEachLevel([&](Price px, const LevelInfo& lvl) {
            if (limitPx && px > *limitPx) return false;
            need -= executableQty(lvl);
            return need > 0;
        });
    } else {
        const auto& bids = bidsOf(sides);
        bids.forEachLevel([&](Price px, const LevelInfo& lvl) {
            if (limitPx && px < *limitPx) return false;
            need -= executableQty(lvl);
            return need > 0;
        });
    }
    return need <= 0;
}

void OrderBook::removeExpiryIndex(int orderId) {
    auto it = expiryIndex_.find(orderId);
    if (it == expiryIndex_.end()) return;
    expiryQueue_.erase(it->second);
    expiryIndex_.erase(it);
}

void OrderBook::addExpiryIndex(int orderId, int64_t expirySeconds) {
    if (expirySeconds < 0) return;
    auto it = expiryQueue_.emplace(expirySeconds, orderId);
    expiryIndex_[orderId] = it;
}

// No explicit instantiations needed: every template above is called from
// addOrder/modifyOrder in this same translation unit via withSides(), which
// instantiates them for all three backend pair types.
