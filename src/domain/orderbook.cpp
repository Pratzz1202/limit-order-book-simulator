#include "domain/orderbook.h"

#include "domain/price_format.h"

#include <algorithm>
#include <climits>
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
        if (id.size() >= static_cast<size_t>(std::numeric_limits<OrderIdx>::max()))
            throw std::length_error("order store exceeds index range");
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
static constexpr int64_t kMaxLadderTicks = 64 * 1024 * 1024;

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
static constexpr size_t kOrderSlotBytes = 64;

OrderBook::OrderBook(int64_t tickScale, BookBackend backend, Price ladderMin, Price ladderMax,
                     size_t orderPoolBytes, size_t orderPoolOrders)
    : backend_(backend), ladderMin_(ladderMin), ladderMax_(ladderMax), orderPoolBytes_(orderPoolBytes),
      orderPoolOrders_(orderPoolOrders),
      idIndex_(orderPoolOrders || orderPoolBytes >= kOrderSlotBytes ? &nodes_.emplace()
                                                                    : std::pmr::new_delete_resource()),
      tickScale_(tickScale) {
    if (tickScale_ <= 0 || tickScale_ > INT64_MAX / 2) {
        throw std::invalid_argument("tickScale outside supported range");
    }
    priceDecimals_ = decimalsForTickScale(tickScale_);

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
    if (o.side != OrderSide::BUY && o.side != OrderSide::SELL) return rejected(RejectReason::MALFORMED);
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
    if (o.id < 0) return rejected(RejectReason::MALFORMED);
    if (o.id == 0) {
        while (nextOrderId_ <= INT_MAX && hasOrder(static_cast<int>(nextOrderId_)))
            ++nextOrderId_;
        if (nextOrderId_ > INT_MAX) return rejected(RejectReason::DUPLICATE_ID);
        o.id = static_cast<int>(nextOrderId_++);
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
            if (!auctionMode_) repricePeggedOrders(sides);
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
        const auto idx = it->second;
        const auto side = static_cast<OrderSide>(store_.side[idx]);
        const Price px = store_.price[idx];
        auto& book = (side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
        auto* lvl = book.find(px);
        if (!lvl) return rejected(RejectReason::UNKNOWN_ID);
        levelRemove(*lvl, idx);
        idIndex_.erase(it);
        if (store_.pegType[idx] != 0) peggedIds_.erase(orderId);
        removeExpiryIndex(orderId);
        if (levelEmpty(*lvl)) book.erase(px);
        store_.free(idx);
        updateBestOnChange(sides);
        if (!auctionMode_) repricePeggedOrders(sides);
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

        const auto idx = itIdx->second;
        const auto side = static_cast<OrderSide>(store_.side[idx]);
        const Price oldPx = store_.price[idx];
        auto& fromBook = (side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
        auto* lvl = fromBook.find(oldPx);
        if (!lvl) return rejected(RejectReason::UNKNOWN_ID);

        // A same-price reduction retains time priority (including for pegged orders,
        // which keep their peg specification). A same-price quantity increase loses
        // time priority but still preserves peg semantics; changing price explicitly
        // converts a pegged order to a static limit at newPxTicks.
        const int total = store_.qty[idx] + store_.hidden[idx];
        if (newPxTicks == oldPx && newQty <= total) {
            const int displayed = std::min(newQty, store_.qty[idx]);
            lvl->displayed -= store_.qty[idx] - displayed;
            adjustReserve(idx, (newQty - displayed) - store_.hidden[idx]);
            store_.qty[idx] = displayed;
            store_.hidden[idx] = newQty - displayed;
            updateBestOnChange(sides);
            emitQuote(ts);
            return accepted();
        }

        const PegType keepPeg = (newPxTicks == oldPx)
                                    ? static_cast<PegType>(store_.pegType[idx])
                                    : PegType::NONE;
        const int keepPegOffset = (keepPeg != PegType::NONE) ? store_.pegOffset[idx] : 0;

        idIndex_.erase(itIdx);
        levelRemove(*lvl, idx);
        removeExpiryIndex(orderId);
        if (levelEmpty(*lvl)) fromBook.erase(oldPx);
        if (store_.pegType[idx] != 0) peggedIds_.erase(orderId);

        Order incoming(orderId, ts, side, OrderType::LIMIT, TimeInForce::GTC, newPxTicks, newQty,
                       store_.ownerName(store_.owner[idx]), store_.expiry[idx], store_.peak[idx],
                       keepPeg, keepPegOffset);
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
            if (!auctionMode_) repricePeggedOrders(sides);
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
    return static_cast<OrderSide>(store_.side[it->second]);
}

const std::string& OrderBook::ownerOf(int orderId) const {
    static const std::string kNone;
    auto it = idIndex_.find(orderId);
    if (it == idIndex_.end()) return kNone;
    const OrderIdx idx = it->second;
    if (!store_.valid(idx)) return kNone;
    return store_.ownerName(store_.owner[idx]);
}

bool OrderBook::hasOrder(int orderId) const {
    return idIndex_.find(orderId) != idIndex_.end();
}

bool OrderBook::bestBidAsk(double& bid, int64_t& bidQty, double& ask, int64_t& askQty) const {
    if (!bestBidQty_ || !bestAskQty_) return false;
    bid = fromTicks(bestBidPx_);
    bidQty = bestBidQty_;
    ask = fromTicks(bestAskPx_);
    askQty = bestAskQty_;
    return true;
}

bool OrderBook::bestBid(double& bid, int64_t& bidQty) const {
    if (!bestBidQty_) return false;
    bid = fromTicks(bestBidPx_);
    bidQty = bestBidQty_;
    return true;
}

bool OrderBook::bestAsk(double& ask, int64_t& askQty) const {
    if (!bestAskQty_) return false;
    ask = fromTicks(bestAskPx_);
    askQty = bestAskQty_;
    return true;
}

bool OrderBook::bestBidAsk(double& bid, int& bidQty, double& ask, int& askQty) const {
    int64_t bq, aq;
    if (!bestBidAsk(bid, bq, ask, aq)) return false;
    bidQty = static_cast<int>(std::min<int64_t>(bq, INT32_MAX));
    askQty = static_cast<int>(std::min<int64_t>(aq, INT32_MAX));
    return true;
}

bool OrderBook::bestBid(double& bid, int& bidQty) const {
    int64_t qty;
    if (!bestBid(bid, qty)) return false;
    bidQty = static_cast<int>(std::min<int64_t>(qty, INT32_MAX));
    return true;
}

bool OrderBook::bestAsk(double& ask, int& askQty) const {
    int64_t qty;
    if (!bestAsk(ask, qty)) return false;
    askQty = static_cast<int>(std::min<int64_t>(qty, INT32_MAX));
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
            os << "ASK " << formatPrice(px, tickScale_, priceDecimals_) << " x " << lvl.displayed
               << "\n";
            ++printed;
            return true;
        });
        printed = 0;
        const auto& bids = bidsOf(sides);
        bids.forEachLevel([&](Price px, const LevelInfo& lvl) {
            if (printed >= depth) return false;
            os << "BID " << formatPrice(px, tickScale_, priceDecimals_) << " x " << lvl.displayed
               << "\n";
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

std::optional<OrderBook::AuctionMatch> OrderBook::indicativeAuction() const {
    if (bestBidPx_ < bestAskPx_) return std::nullopt;

    // Sweep upward. At p, asks at p have joined and bids at p have not yet left.
    // The bid side is stored high-to-low, so its back is the next candidate.
    std::vector<BookLevel> bids;
    int64_t demand = 0, supply = 0;
    AuctionMatch best{};
    auto evaluate = [&](Price px) {
        const int64_t volume = std::min(demand, supply);
        const int64_t imbalance = demand - supply;
        // Candidates arrive in strictly increasing order. The higher price wins a tie.
        if (volume > best.matchedQty ||
            (volume == best.matchedQty && std::abs(imbalance) <= std::abs(best.imbalanceQty)))
            best = {px, volume, imbalance};
    };

    withSides([&](const auto& sides) {
        bidsOf(sides).forEachLevel([&](Price price, const LevelInfo& level) {
            if (price < bestAskPx_) return false;
            const int64_t quantity = level.displayed + reserveAt(OrderSide::BUY, price);
            bids.push_back({price, quantity});
            demand += quantity;
            return true;
        });
        auto visitBidsBelow = [&](Price upper) {
            while (!bids.empty() && bids.back().priceTicks < upper) {
                evaluate(bids.back().priceTicks);
                demand -= bids.back().qty;
                bids.pop_back();
            }
        };
        asksOf(sides).forEachLevel([&](Price price, const LevelInfo& level) {
            if (price > bestBidPx_) return false;
            visitBidsBelow(price);
            supply += level.displayed + reserveAt(OrderSide::SELL, price);
            evaluate(price);
            if (!bids.empty() && bids.back().priceTicks == price) {
                demand -= bids.back().qty;
                bids.pop_back();
            }
            return true;
        });
        visitBidsBelow(std::numeric_limits<Price>::max());
    });
    return best;
}

int64_t OrderBook::runAuction(const std::string& timestamp) {
    const auto indication = indicativeAuction();
    return withSides([&](auto& sides) -> int64_t {
        // An uncrossed book can still have new references after the auction.
        if (!indication) {
            repricePeggedOrders(sides);
            emitQuote(timestamp);
            return 0;
        }
        const Price bestPx = indication->priceTicks;
        auto& bids = bidsOf(sides);
        auto& asks = asksOf(sides);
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
            bidLvl->displayed -= traded;
            askLvl->displayed -= traded;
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
        if (executedQty != indication->matchedQty)
            throw std::logic_error("auction volume differs from indication");
        return executedQty;
    });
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
    auto fail = [&](const char* reason) {
        if (err) *err = reason;
        return false;
    };
    size_t counted = 0, pegs = 0, expiring = 0, reserves = 0;
    auto validate = [&](const auto& book, OrderSide side, Price bestPrice, int64_t bestQty) {
        if (!book.validate(err)) return false;
        const auto* best = book.bestLevel();
        if (bestPrice != book.bestPrice() || bestQty != (best ? best->displayed : 0))
            return fail("incorrect cached top of book");

        // Check the reverse index during the walk. Looking up each node by scanning
        // its queue again would make this quadratic at a heavily populated price.
        bool valid = true;
        book.forEachLevel([&](Price price, const LevelInfo& level) {
            auto bad = [&](const char* reason) {
                valid = false;
                return fail(reason);
            };
            if (level.head == kNoOrder) return bad("empty active level");
            int64_t shown = 0, hidden = 0;
            OrderIdx prev = kNoOrder;
            for (OrderIdx i = level.head; i != kNoOrder; i = store_.next[i]) {
                ++counted;
                if (!store_.valid(i) || counted > idIndex_.size()) return bad("invalid queue link");
                if (store_.prev[i] != prev) return bad("broken FIFO links");
                const int id = store_.id[i];
                auto loc = idIndex_.find(id);
                if (loc == idIndex_.end() || loc->second != i || store_.price[i] != price ||
                    static_cast<OrderSide>(store_.side[i]) != side)
                    return bad("incorrect order location");
                if (store_.qty[i] <= 0 || store_.hidden[i] < 0 ||
                    (store_.hidden[i] > 0 && store_.peak[i] == 0) ||
                    (store_.peak[i] > 0 && store_.qty[i] > store_.peak[i]))
                    return bad("invalid displayed or reserve quantity");
                shown += store_.qty[i];
                hidden += store_.hidden[i];
                if (store_.pegType[i]) {
                    ++pegs;
                    if (!peggedIds_.contains(id)) return bad("missing peg index");
                }
                if (store_.expiry[i] >= 0) {
                    ++expiring;
                    auto it = expiryIndex_.find(id);
                    if (it == expiryIndex_.end() || it->second == expiryQueue_.end() ||
                        it->second->first != store_.expiry[i] || it->second->second != id)
                        return bad("incorrect expiry index");
                }
                prev = i;
            }
            if (level.tail != prev) return bad("invalid queue tail");
            if (hidden) ++reserves;
            if (shown != level.displayed || hidden != reserveAt(side, price))
                return bad("incorrect level quantity");
            return true;
        });
        return valid;
    };
    if (!withSides([&](const auto& sides) {
            return validate(bidsOf(sides), OrderSide::BUY, bestBidPx_, bestBidQty_) &&
                   validate(asksOf(sides), OrderSide::SELL, bestAskPx_, bestAskQty_);
        }))
        return false;
    if (reserves != reserves_[0].size() + reserves_[1].size()) return fail("stale reserve entry");
    if (counted != idIndex_.size()) return fail("order index size mismatch");
    if (pegs != peggedIds_.size()) return fail("peg index size mismatch");
    if (expiring != expiryQueue_.size() || expiring != expiryIndex_.size())
        return fail("expiry index size mismatch");
    return true;
}

// Restore the saved FIFO without matching, refreshing peaks or repricing a
// peg against an incomplete book. Expiries are linked in their original order.
void OrderBook::restoreResting(const Order& order) {
    if (!priceInRange(order.priceTicks) || order.id <= 0 || hasOrder(order.id) || order.quantity <= 0 ||
        order.hiddenQty < 0 || order.hiddenQty > INT_MAX - order.quantity || order.displayQty < 0 ||
        (order.hiddenQty && !order.displayQty) ||
        (order.displayQty && order.quantity > order.displayQty))
        throw std::runtime_error("invalid resting order");
    pegging_ = true;
    withSides([&](auto& sides) -> void { restOrder(sides, order); });
    pegging_ = false;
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
    idIndex_[store_.id[idx]] = idx;
    if (store_.expiry[idx] >= 0) addExpiryIndex(store_.id[idx], store_.expiry[idx]);
    if (store_.pegType[idx] != 0) peggedIds_.insert(store_.id[idx]);
    updateBestOnChange(sides);
    if (!auctionMode_) repricePeggedOrders(sides);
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
        bestBidQty_ = lvl ? lvl->displayed : 0;
    }
    if (asks.empty()) {
        bestAskPx_ = std::numeric_limits<Price>::max();
        bestAskQty_ = 0;
    } else {
        auto* lvl = asks.bestLevel();
        bestAskPx_ = asks.bestPrice();
        bestAskQty_ = lvl ? lvl->displayed : 0;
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
// slice rejoins at the tail under this simulator's FIFO rule.
void OrderBook::refreshIceberg(LevelInfo& lvl, OrderIdx idx) {
    int refill = std::min(store_.peak[idx], store_.hidden[idx]);
    if (refill <= 0) return;
    // Moving to the tail at the same price transfers only the next peak.
    adjustReserve(idx, -refill);
    store_.hidden[idx] -= refill;
    store_.qty[idx] = refill;
    lvl.displayed += refill;
    if (idx != lvl.tail) {
        unlinkOrder(lvl, idx);
        linkAtTail(lvl, idx);
    }
}

template <typename Pair> void OrderBook::repricePeggedOrders(Pair& sides) {
    if (pegging_ || peggedIds_.empty()) return;
    pegging_ = true;
    // Freeze priority before moving anything. At a common destination, pegs
    // join behind existing orders in their previous best-price/FIFO order.
    const auto count = peggedIds_.size();
    if (count > 1) {
        pegPriority_.clear();
        pegLevels_.clear();
        pegPriority_.reserve(count);
        pegLevels_.reserve(count);
        // Visit only levels containing pegs, including when the other side
        // has a deep book with no pegged orders.
        for (int id : peggedIds_) {
            const auto i = idIndex_.at(id);
            const auto side = static_cast<OrderSide>(store_.side[i]);
            const Price px = store_.price[i];
            pegLevels_.emplace_back(side, side == OrderSide::BUY ? -px : px);
        }
        std::sort(pegLevels_.begin(), pegLevels_.end());
        auto end = std::unique(pegLevels_.begin(), pegLevels_.end());
        for (auto it = pegLevels_.begin(); it != end; ++it) {
            auto [side, key] = *it;
            const auto& book = side == OrderSide::BUY ? bidsOf(sides) : asksOf(sides);
            const auto* level = book.find(side == OrderSide::BUY ? -key : key);
            if (!level) throw std::logic_error("missing peg level");
            for (auto i = level->head; i != kNoOrder; i = store_.next[i])
                if (store_.pegType[i]) pegPriority_.push_back(store_.id[i]);
        }
    }

    // Snapshot non-pegged references once for the entire pass so moving pegs
    // on one side cannot clamp or trap pegs on the opposite side against stale
    // pre-pass peg prices.
    auto findRef = [&](const auto& book) -> std::optional<Price> {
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
    };
    const std::optional<Price> refBid = findRef(bidsOf(sides));
    const std::optional<Price> refAsk = findRef(asksOf(sides));

    auto rawTarget = [&](OrderSide side, PegType peg, int offsetTicks) -> std::optional<Price> {
        if (peg == PegType::NONE) return std::nullopt;
        const auto& same = (side == OrderSide::BUY) ? refBid : refAsk;
        const auto& other = (side == OrderSide::BUY) ? refAsk : refBid;
        if (!same) return std::nullopt;
        Price ref = *same;
        if (peg == PegType::MID) {
            if (!other) return std::nullopt;
            ref = (*same + *other) / 2;
        }
        Price px = ref + static_cast<Price>(offsetTicks);
        if (side == OrderSide::BUY && refAsk && px >= *refAsk) px = *refAsk - 1;
        if (side == OrderSide::SELL && refBid && px <= *refBid) px = *refBid + 1;
        if (px <= 0 || px > std::numeric_limits<Price>::max() / 2) return std::nullopt;
        return px;
    };

    struct PendingMove {
        int id;
        OrderIdx idx;
        OrderSide side;
        Price oldPx;
        Price targetPx;
    };
    std::vector<PendingMove> candidates;
    std::vector<PendingMove> actualMoves;
    std::vector<PendingMove> evictMoves;
    std::vector<int> unpriceable;
    std::vector<int> toErase;

    Price simBestBid = refBid.value_or(std::numeric_limits<Price>::min());
    Price simBestAsk = refAsk.value_or(std::numeric_limits<Price>::max());
    auto foldSimBest = [&](OrderSide s, Price px) {
        if (s == OrderSide::BUY) {
            if (px > simBestBid) simBestBid = px;
        } else {
            if (px < simBestAsk) simBestAsk = px;
        }
    };

    // Phase 1: classify each peg without mutating the book yet so we can check
    // final clamped prices before unlinking anything.
    for (size_t pos = 0; pos < count; ++pos) {
        const int id = count == 1 ? *peggedIds_.begin() : pegPriority_.at(pos);
        auto it = idIndex_.find(id);
        if (it == idIndex_.end()) {
            toErase.push_back(id);
            continue;
        }
        const auto idx = it->second;
        const auto side = static_cast<OrderSide>(store_.side[idx]);
        const Price oldPx = store_.price[idx];
        const PegType peg = static_cast<PegType>(store_.pegType[idx]);
        if (peg == PegType::NONE) {
            toErase.push_back(id);
            continue;
        }
        auto maybePx = rawTarget(side, peg, store_.pegOffset[idx]);
        if (!maybePx || !priceInRange(*maybePx)) {
            unpriceable.push_back(id);
            foldSimBest(side, oldPx);
            continue;
        }
        if (*maybePx == oldPx) {
            foldSimBest(side, oldPx);
            continue;
        }
        candidates.push_back({id, idx, side, oldPx, *maybePx});
    }

    // Phase 2: resolve final clamped prices in priority order. Only pegs whose
    // final effective price actually changes are unlinked and reinserted; pegs
    // that clamp back to their existing price keep their FIFO queue position.
    for (const auto& c : candidates) {
        Price newPx = c.targetPx;
        if (c.side == OrderSide::BUY && simBestAsk != std::numeric_limits<Price>::max() &&
            newPx >= simBestAsk) {
            newPx = simBestAsk - 1;
        } else if (c.side == OrderSide::SELL && simBestBid != std::numeric_limits<Price>::min() &&
                   newPx <= simBestBid) {
            newPx = simBestBid + 1;
        }
        if (!priceInRange(newPx)) {
            evictMoves.push_back(c);
            continue;
        }
        if (newPx == c.oldPx) {
            foldSimBest(c.side, c.oldPx);
            continue;
        }
        actualMoves.push_back({c.id, c.idx, c.side, c.oldPx, newPx});
        foldSimBest(c.side, newPx);
    }

    for (const auto& e : evictMoves) {
        auto& book = (e.side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
        if (auto* lvl = book.find(e.oldPx)) {
            levelRemove(*lvl, e.idx);
            if (levelEmpty(*lvl)) book.erase(e.oldPx);
        }
        idIndex_.erase(e.id);
        removeExpiryIndex(e.id);
        store_.free(e.idx);
        toErase.push_back(e.id);
    }

    for (const auto& m : actualMoves) {
        auto& book = (m.side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
        auto* lvl = book.find(m.oldPx);
        if (!lvl) continue;
        levelRemove(*lvl, m.idx);
        if (levelEmpty(*lvl)) book.erase(m.oldPx);
    }

    for (const auto& m : actualMoves) {
        store_.price[m.idx] = m.targetPx;
        auto& book = (m.side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
        auto& newLvl = book.getOrCreate(m.targetPx);
        levelPushBack(newLvl, m.idx);
    }
    updateBestOnChange(sides);

    // Phase 3: evict any unpriceable peg that now crosses the final opposite touch.
    for (int id : unpriceable) {
        auto it = idIndex_.find(id);
        if (it == idIndex_.end()) {
            toErase.push_back(id);
            continue;
        }
        const auto idx = it->second;
        const auto side = static_cast<OrderSide>(store_.side[idx]);
        const Price oldPx = store_.price[idx];
        const bool crosses =
            (side == OrderSide::BUY && bestAskPx_ != std::numeric_limits<Price>::max() &&
             oldPx >= bestAskPx_) ||
            (side == OrderSide::SELL && bestBidPx_ != std::numeric_limits<Price>::min() &&
             oldPx <= bestBidPx_);
        if (crosses) {
            auto& book = (side == OrderSide::BUY) ? bidsOf(sides) : asksOf(sides);
            if (auto* lvl = book.find(oldPx)) {
                levelRemove(*lvl, idx);
                if (levelEmpty(*lvl)) book.erase(oldPx);
            }
            idIndex_.erase(it);
            removeExpiryIndex(id);
            store_.free(idx);
            toErase.push_back(id);
            updateBestOnChange(sides);
        }
    }

    for (int id : toErase)
        peggedIds_.erase(id);
    updateBestOnChange(sides);
    pegging_ = false;
}

int64_t OrderBook::reserveAt(OrderSide side, Price price) const {
    const auto& levels = reserves_[static_cast<size_t>(side)];
    if (levels.empty()) return 0;
    auto it = levels.find(price);
    return it == levels.end() ? 0 : it->second;
}

void OrderBook::adjustReserve(OrderIdx idx, int delta) {
    if (delta == 0) return;
    auto& levels = reserves_[store_.side[idx]];
    const Price price = store_.price[idx];
    if (delta > 0) {
        levels[price] += delta;
        return;
    }
    auto it = levels.find(price);
    if (it == levels.end() || it->second < -static_cast<int64_t>(delta))
        throw std::logic_error("missing iceberg reserve");
    it->second += delta;
    if (it->second == 0) levels.erase(it);
}

void OrderBook::levelPushBack(LevelInfo& lvl, OrderIdx idx) {
    lvl.displayed += store_.qty[idx];
    adjustReserve(idx, store_.hidden[idx]);
    linkAtTail(lvl, idx);
}

void OrderBook::linkAtTail(LevelInfo& lvl, OrderIdx idx) {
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
    lvl.displayed -= store_.qty[idx];
    adjustReserve(idx, -store_.hidden[idx]);
    unlinkOrder(lvl, idx);
}

void OrderBook::unlinkOrder(LevelInfo& lvl, OrderIdx idx) {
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
        ev.bidQty = bestBidQty_;
    }
    if (ev.hasAsk) {
        ev.askPriceTicks = bestAskPx_;
        ev.askQty = bestAskQty_;
    }

    if (want > 1) {
        depthBids_.assign(want, BookLevel{});
        depthAsks_.assign(want, BookLevel{});
        size_t bidCount = 0, askCount = 0;
        withSides([&](const auto& sides) {
            bidsOf(sides).forEachLevel([&](Price px, const LevelInfo& lvl) {
                if (bidCount >= want) return false;
                depthBids_[bidCount++] = BookLevel{px, lvl.displayed};
                return true;
            });
            asksOf(sides).forEachLevel([&](Price px, const LevelInfo& lvl) {
                if (askCount >= want) return false;
                depthAsks_[askCount++] = BookLevel{px, lvl.displayed};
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
    // A failed FOK must not mutate the queue, even when it could trade several peaks.
    if (incoming.tif == TimeInForce::FOK) {
        std::optional<Price> limit = (incoming.type == OrderType::LIMIT)
                                         ? std::optional<Price>(incoming.priceTicks)
                                         : std::nullopt;
        if (!canFullyFill(sides, SIDE, limit, incoming.quantity)) return;
    }

    std::optional<uint32_t> takerOwner;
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
            if (!takerOwner) takerOwner = store_.internOwner(incoming.owner);
            if constexpr (SIDE == OrderSide::BUY)
                logTrade(incoming.timestamp, px, traded, incoming.id, store_.id[maker], *takerOwner,
                         store_.owner[maker]);
            else
                logTrade(incoming.timestamp, px, traded, store_.id[maker], incoming.id,
                         store_.owner[maker], *takerOwner);

            incoming.quantity -= traded;
            store_.qty[maker] -= traded;
            lvl->displayed -= traded;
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
            need -= lvl.displayed + reserveAt(OrderSide::SELL, px);
            return need > 0;
        });
    } else {
        const auto& bids = bidsOf(sides);
        bids.forEachLevel([&](Price px, const LevelInfo& lvl) {
            if (limitPx && px < *limitPx) return false;
            need -= lvl.displayed + reserveAt(OrderSide::BUY, px);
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
