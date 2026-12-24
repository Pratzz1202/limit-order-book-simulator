#ifndef ORDERBOOK_H
#define ORDERBOOK_H

#include "domain/book_events.h"
#include "domain/order.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

enum class BookBackend { MAP, FLAT, LADDER };

class OrderBook {
public:
    explicit OrderBook(int64_t tickScale = 100, BookBackend backend = BookBackend::MAP,
                       Price ladderMin = 0, Price ladderMax = 0, size_t orderPoolBytes = 0,
                       size_t orderPoolOrders = 0);
    ~OrderBook();
    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    // Direct API
    //
    // Trivially copyable POD: no allocation, safe to return by value on the hot
    // path. `reject` is meaningful only when status == Rejected; `cancel` only
    // when status == CanceledUnfilled.
    struct ApplyResult {
        ExecStatus status{ExecStatus::Rejected};
        RejectReason reject{RejectReason::NONE};
        CancelReason cancel{CancelReason::NONE};
        int filledQty{0};    // quantity that traded
        Price avgPxTicks{0}; // qty-weighted average fill price, 0 if no fill

        // True when the venue accepted the message (it reached the book).
        bool ok() const { return status != ExecStatus::Rejected; }
    };

    ApplyResult addOrder(Order& o);
    ApplyResult cancelOrder(int orderId, const std::string& timestamp = "");
    ApplyResult modifyOrder(int orderId, Price newPxTicks, int newQty,
                            const std::string& timestamp = "");
    bool hasOrder(int orderId) const;
    size_t orderCount() const { return idIndex_.size(); }
    std::optional<OrderSide> sideOf(int orderId) const;
    std::optional<Price> computePegPrice(OrderSide side, PegType peg, int offsetTicks) const;

    // A level can contain more units than fit in one order.
    bool bestBidAsk(double& bid, int64_t& bidQty, double& ask, int64_t& askQty) const;
    bool bestBid(double& bid, int64_t& bidQty) const;
    bool bestAsk(double& ask, int64_t& askQty) const;
    bool hasBestBid() const { return bestBidQty_ > 0; }
    bool hasBestAsk() const { return bestAskQty_ > 0; }
    Price bestBidTicks() const { return bestBidPx_; }
    Price bestAskTicks() const { return bestAskPx_; }
    int64_t bestBidQty() const { return bestBidQty_; }
    int64_t bestAskQty() const { return bestAskQty_; }

    // Compatibility overloads for int callers. Quantities saturate at INT32_MAX.
    bool bestBidAsk(double& bid, int& bidQty, double& ask, int& askQty) const;
    bool bestBid(double& bid, int& bidQty) const;
    bool bestAsk(double& ask, int& askQty) const;
    double midPrice() const;
    double spread() const;
    std::optional<Price> referencePriceTicks() const;

    // Rendering (in-memory; the caller supplies the stream)
    void printBook(std::ostream& os = std::cout, int depth = 10) const;
    void dumpSnapshot(std::ostream& os, int depth = 10) const;

    // Where book output goes. The sink must outlive this book.
    void setEventSink(BookEventSink& sink) { sink_ = &sink; }
    void setKeepTrades(bool keep);
    void setAuctionMode(bool on);
    bool auctionMode() const { return auctionMode_; }
    const std::vector<Trade>& trades() const { return trades_; }

    // Owner of a resting order, for self-trade prevention and risk accounting.
    const std::string& ownerOf(int orderId) const;

    // Tick accounting (call after each processed input event)
    void onTick(const std::string& timestamp = "");
    size_t tickCount() const { return tick_; }

    // Expiry + checks
    std::vector<int> expireOrders(int64_t nowSeconds, const std::string& timestamp = "");
    bool wouldSelfTrade(const Order& incoming) const;
    bool checkInvariants(std::string* err = nullptr) const;
    struct AuctionMatch {
        Price priceTicks;
        int64_t matchedQty;
        int64_t imbalanceQty; // eligible buys minus eligible sells, including reserve
    };
    // Preview the close without changing any orders. No value if nothing crosses.
    std::optional<AuctionMatch> indicativeAuction() const;
    int64_t runAuction(const std::string& timestamp = "");

    struct BookStats {
        uint64_t trades{0};
        uint64_t fills{0};
        uint64_t fullFills{0};
        uint64_t partialFills{0};
    };
    const BookStats& stats() const { return stats_; }

    using OrderIdx = int32_t;
    static constexpr OrderIdx kNoOrder = -1;

private:
    friend class Checkpoint;

    struct LevelInfo {
        OrderIdx head{kNoOrder};
        OrderIdx tail{kNoOrder};
        int64_t displayed{0};
    };

    struct OrderStore {
        std::vector<int> id;
        std::vector<Price> price;
        std::vector<int> qty;
        std::vector<int> hidden;
        std::vector<int> peak;
        std::vector<int8_t> pegType;
        std::vector<int> pegOffset;
        std::vector<uint8_t> type;
        std::vector<uint8_t> side;
        std::vector<int64_t> expiry;
        std::vector<uint32_t> owner;
        std::vector<OrderIdx> prev;
        std::vector<OrderIdx> next;
        std::vector<OrderIdx> freeList;
        // Owner strings are interned to a 32-bit id for fast comparison during
        // self-trade prevention. ownerNames is the reverse map, so the risk layer
        // can be told which owner a resting order belongs to.
        std::unordered_map<std::string, uint32_t> ownerIds;
        std::vector<std::string> ownerNames{1}; // index 0 = "no owner"

        void preallocate(size_t n);
        uint32_t internOwner(const std::string& ownerStr);
        uint32_t lookupOwner(const std::string& ownerStr) const;
        const std::string& ownerName(uint32_t ownerId) const {
            return (ownerId < ownerNames.size()) ? ownerNames[ownerId] : ownerNames[0];
        }
        OrderIdx allocate(const Order& o);
        void free(OrderIdx idx);
        bool valid(OrderIdx idx) const { return idx >= 0 && static_cast<size_t>(idx) < id.size(); }
    };

    class MapSide {
    public:
        explicit MapSide(OrderSide side = OrderSide::BUY) : side_(side) {}
        bool empty() const { return levels_.empty(); }
        size_t levelCount() const { return levels_.size(); }
        Price bestPrice() const;
        LevelInfo* bestLevel();
        const LevelInfo* bestLevel() const;
        LevelInfo* find(Price px);
        const LevelInfo* find(Price px) const;
        LevelInfo& getOrCreate(Price px);
        void erase(Price px) { levels_.erase(px); }

        // std::map maintains its own ordering; nothing extra to verify.
        bool validate(std::string*) const { return true; }

        template <typename Fn> void forEachLevel(Fn&& fn) const {
            if (side_ == OrderSide::BUY) {
                for (auto it = levels_.rbegin(); it != levels_.rend(); ++it) {
                    if (!fn(it->first, it->second)) break;
                }
            } else {
                for (auto it = levels_.begin(); it != levels_.end(); ++it) {
                    if (!fn(it->first, it->second)) break;
                }
            }
        }

    private:
        OrderSide side_{OrderSide::BUY};
        std::map<Price, LevelInfo> levels_; // ascending by price
    };

    struct FlatEntry {
        Price px{0};
        LevelInfo level;
    };

    class FlatSide {
    public:
        explicit FlatSide(OrderSide side = OrderSide::BUY) : side_(side) {}
        bool empty() const { return levels_.empty(); }
        size_t levelCount() const { return levels_.size(); }
        Price bestPrice() const;
        LevelInfo* bestLevel();
        const LevelInfo* bestLevel() const;
        LevelInfo* find(Price px);
        const LevelInfo* find(Price px) const;
        LevelInfo& getOrCreate(Price px);
        void erase(Price px);

        // Every lookup is a binary search, so a vector that fell out of sorted
        // order would silently return wrong levels rather than fail.
        bool validate(std::string* err) const;

        template <typename Fn> void forEachLevel(Fn&& fn) const {
            if (side_ == OrderSide::BUY) {
                for (auto it = levels_.rbegin(); it != levels_.rend(); ++it) {
                    if (!fn(it->px, it->level)) break;
                }
            } else {
                for (auto it = levels_.begin(); it != levels_.end(); ++it) {
                    if (!fn(it->px, it->level)) break;
                }
            }
        }

    private:
        OrderSide side_{OrderSide::BUY};
        std::vector<FlatEntry> levels_; // sorted ascending by px
    };

    class LadderSide {
    public:
        LadderSide(OrderSide side, Price minPx, Price maxPx);
        bool empty() const { return activeCount_ == 0; }
        size_t levelCount() const { return static_cast<size_t>(activeCount_); }
        bool inRange(Price px) const { return px >= minPx_ && px <= maxPx_; }
        Price bestPrice() const;
        LevelInfo* bestLevel();
        const LevelInfo* bestLevel() const;
        LevelInfo* find(Price px);
        const LevelInfo* find(Price px) const;
        LevelInfo& getOrCreate(Price px);
        void erase(Price px);

        // Checks the occupancy bitmap against its summary layer, the cached
        // active count and the cached best index. These four must agree; if
        // they drift the book corrupts silently rather than failing, so this is
        // wired into OrderBook::checkInvariants().
        bool validate(std::string* err) const;

        template <typename Fn> void forEachLevel(Fn&& fn) const {
            if (empty()) return;
            if (side_ == OrderSide::BUY) {
                int i = bestIdx_;
                while (i >= 0) {
                    if (!fn(priceAt(i), levels_[i])) break;
                    i = prevActiveFrom(i - 1);
                }
            } else {
                int i = bestIdx_;
                while (i >= 0) {
                    if (!fn(priceAt(i), levels_[i])) break;
                    i = nextActiveFrom(i + 1);
                }
            }
        }

    private:
        int indexOf(Price px) const { return static_cast<int>(px - minPx_); }
        Price priceAt(int idx) const { return minPx_ + static_cast<Price>(idx); }
        int nextActiveFrom(int idx) const;
        int prevActiveFrom(int idx) const;
        void activate(int idx);
        void deactivate(int idx);
        bool isActive(int idx) const {
            return (bits_[static_cast<size_t>(idx) >> 6] >> (idx & 63)) & 1ull;
        }
        void setBit(int idx);
        void clearBit(int idx);

        OrderSide side_{OrderSide::BUY};
        Price minPx_{0};
        Price maxPx_{0};
        int range_{0};
        int bestIdx_{-1};
        int activeCount_{0};

        // One bit per tick plus one summary bit per 64-tick word.
        std::vector<uint64_t> bits_;
        std::vector<uint64_t> summary_;
        std::vector<LevelInfo> levels_;
    };

    struct MapPair {
        MapSide asks{OrderSide::SELL};
        MapSide bids{OrderSide::BUY};
    };
    struct FlatPair {
        FlatSide asks{OrderSide::SELL};
        FlatSide bids{OrderSide::BUY};
    };
    struct LadderPair {
        LadderSide asks;
        LadderSide bids;
        LadderPair(Price minPx, Price maxPx)
            : asks(OrderSide::SELL, minPx, maxPx), bids(OrderSide::BUY, minPx, maxPx) {}
    };

    using SideVariant = std::variant<MapPair, FlatPair, LadderPair>;

    template <typename Fn> auto withSides(Fn&& fn) -> decltype(fn(std::declval<MapPair&>())) {
        return std::visit([&](auto& s) { return fn(s); }, sides_);
    }
    template <typename Fn>
    auto withSides(Fn&& fn) const -> decltype(fn(std::declval<const MapPair&>())) {
        return std::visit([&](const auto& s) { return fn(s); }, sides_);
    }

    template <typename Pair> static auto& asksOf(Pair& p) { return p.asks; }
    template <typename Pair> static auto& bidsOf(Pair& p) { return p.bids; }
    template <typename Pair> static const auto& asksOf(const Pair& p) { return p.asks; }
    template <typename Pair> static const auto& bidsOf(const Pair& p) { return p.bids; }

    bool priceInRange(Price px) const;

    BookBackend backend_{BookBackend::MAP};
    Price ladderMin_{0};
    Price ladderMax_{0};
    size_t orderPoolBytes_{0};
    size_t orderPoolOrders_{0};

    OrderStore store_;
    SideVariant sides_;

public:
    // Open-addressed hash table mapping positive order IDs to OrderStore indices.
    // Uses key == 0 as the empty sentinel (resting IDs are strictly positive) and
    // backward-shift deletion so steady-state cancel/add loops never accumulate
    // tombstones or allocate per-node heap blocks.
    class FlatOrderIdMap {
    public:
        size_t size() const noexcept { return size_; }
        size_t capacity() const noexcept { return slots_.size(); }
        bool empty() const noexcept { return size_ == 0; }

        void reserve(size_t expected) {
            if (expected == 0) return;
            size_t cap = 16;
            const size_t minCap = expected > (std::numeric_limits<size_t>::max() / 2)
                                      ? std::numeric_limits<size_t>::max()
                                      : expected * 2;
            while (cap < minCap && cap <= (std::numeric_limits<size_t>::max() >> 1)) cap <<= 1;
            if (cap > slots_.size()) rehash(cap);
        }

        static constexpr size_t kNoSlot = std::numeric_limits<size_t>::max();

        size_t findSlot(int key) const noexcept {
            if (key <= 0 || slots_.empty()) return kNoSlot;
            const size_t mask = slots_.size() - 1;
            size_t i = hashKey(key) & mask;
            while (true) {
                const int k = slots_[i].key;
                if (k == 0) return kNoSlot;
                if (k == key) return i;
                i = (i + 1) & mask;
            }
        }

        OrderIdx valueAt(size_t slot) const noexcept { return slots_[slot].value; }

        OrderIdx find(int key) const noexcept {
            const size_t slot = findSlot(key);
            return slot == kNoSlot ? kNoOrder : slots_[slot].value;
        }

        bool contains(int key) const noexcept { return findSlot(key) != kNoSlot; }

        OrderIdx at(int key) const {
            const OrderIdx idx = find(key);
            if (idx == kNoOrder) throw std::out_of_range("order id not found");
            return idx;
        }

        void insertOrAssign(int key, OrderIdx value) {
            if (key <= 0) throw std::invalid_argument("order id must be positive");
            if (slots_.empty() || (size_ + 1) * 2 > slots_.size()) {
                rehash(slots_.empty() ? 16 : slots_.size() * 2);
            }
            const size_t mask = slots_.size() - 1;
            size_t i = hashKey(key) & mask;
            while (true) {
                if (slots_[i].key == 0) {
                    slots_[i] = {key, value};
                    ++size_;
                    return;
                }
                if (slots_[i].key == key) {
                    slots_[i].value = value;
                    return;
                }
                i = (i + 1) & mask;
            }
        }

        void eraseAt(size_t slot) noexcept {
            const size_t mask = slots_.size() - 1;
            --size_;
            size_t hole = slot;
            size_t cur = (hole + 1) & mask;
            while (slots_[cur].key != 0) {
                const size_t home = hashKey(slots_[cur].key) & mask;
                if (((hole - home) & mask) < ((cur - home) & mask)) {
                    slots_[hole] = slots_[cur];
                    hole = cur;
                }
                cur = (cur + 1) & mask;
            }
            slots_[hole] = {0, kNoOrder};
        }

        bool erase(int key) noexcept {
            const size_t slot = findSlot(key);
            if (slot == kNoSlot) return false;
            eraseAt(slot);
            return true;
        }

    private:
        struct Slot {
            int key{0};
            OrderIdx value{kNoOrder};
        };

        // 64-bit Fibonacci hashing (golden ratio multiplier): 1 mul + 1 shift,
        // maps contiguous order IDs with near-uniform spacing (no clustering
        // under linear probing + backward-shift deletion).
        size_t hashKey(int key) const noexcept {
            const uint64_t x = static_cast<uint64_t>(static_cast<uint32_t>(key));
            return static_cast<size_t>((x * 11400714819323198485ull) >> shift_);
        }

        void rehash(size_t newCap) {
            std::vector<Slot> next(newCap);
            uint32_t bits = 0;
            for (size_t c = newCap; c > 1; c >>= 1) ++bits;
            shift_ = 64u - bits;
            const size_t mask = newCap - 1;
            for (const Slot& s : slots_) {
                if (s.key == 0) continue;
                size_t i = hashKey(s.key) & mask;
                while (next[i].key != 0) i = (i + 1) & mask;
                next[i] = s;
            }
            slots_.swap(next);
        }

        std::vector<Slot> slots_;
        size_t size_{0};
        uint32_t shift_{64};
    };

private:
    FlatOrderIdMap idIndex_;

    // Only levels with hidden quantity require a reserve entry. A dense ladder
    // should not pay another eight bytes per tick per side for iceberg support.
    std::array<std::unordered_map<Price, int64_t>, 2> reserves_;
    int64_t reserveAt(OrderSide side, Price price) const;
    void adjustReserve(OrderIdx idx, int delta);

    // Expiry tracking (seconds -> order id)
    std::multimap<int64_t, int> expiryQueue_;
    std::unordered_map<int, std::multimap<int64_t, int>::iterator> expiryIndex_;

    // Trades (also persisted to CSV)
    std::vector<Trade> trades_;
    bool keepTrades_{false};
    std::optional<Price> lastTradePxTicks_;
    BookStats stats_;

    // Cached top-of-book (ticks)
    Price bestBidPx_{std::numeric_limits<Price>::min()};
    int64_t bestBidQty_{0};
    Price bestAskPx_{std::numeric_limits<Price>::max()};
    int64_t bestAskQty_{0};

    BookEventSink* sink_{&nullBookEventSink()};
    bool auctionMode_{false};
    bool pegging_{false};
    // Reused depth buffers, filled only when the sink asks for depth > 1.
    std::vector<BookLevel> depthBids_;
    std::vector<BookLevel> depthAsks_;

    size_t tick_{0};

    // Auto id if feed doesn't provide one
    int64_t nextOrderId_{1};
    std::set<int> peggedIds_;
    struct PendingPegMove {
        int id;
        OrderIdx idx;
        OrderSide side;
        Price oldPx;
        Price targetPx;
    };
    // Reused across repricing passes. Never part of the saved book state.
    std::vector<std::pair<OrderSide, Price>> pegLevels_;
    std::vector<int> pegPriority_;
    std::vector<PendingPegMove> pegCandidates_;
    std::vector<PendingPegMove> pegActualMoves_;
    std::vector<int> pegUnpriceable_;
    std::vector<int> pegToErase_;

    // Price tick scale (ticks per $1.0)
    int64_t tickScale_{100}; // e.g., cents
    int priceDecimals_{2};   // decimals implied by tickScale_, for output

    // Running total of what an incoming order traded, used to build ApplyResult.
    struct FillAccum {
        int qty{0};
        __int128_t notionalTicks{0}; // sum(px_ticks * qty), for the weighted average
    };

    // Matching (single templated engine)
    template <OrderSide SIDE, typename Pair> void match(Pair& sides, Order& incoming, FillAccum& fills);
    template <typename Pair> void repricePeggedOrders(Pair& sides);
    void refreshIceberg(LevelInfo& lvl, OrderIdx idx);

    template <typename Pair>
    bool canFullyFill(Pair& sides, OrderSide side, std::optional<Price> limitPx, int qty) const;

    // Helpers
    template <typename Pair> void restOrder(Pair& sides, const Order& o);
    template <typename Pair> void restOrder(Pair& sides, OrderIdx idx);
    template <typename Pair> void updateBestOnChange(Pair& sides);
    void linkAtTail(LevelInfo& lvl, OrderIdx idx);
    void unlinkOrder(LevelInfo& lvl, OrderIdx idx);
    void levelPushBack(LevelInfo& lvl, OrderIdx idx);
    void levelRemove(LevelInfo& lvl, OrderIdx idx);
    bool levelEmpty(const LevelInfo& lvl) const;
    void emitQuote(const std::string& ts);
    void logTrade(const std::string& ts, Price pxTicks, int qty, int buyId, int sellId,
                  uint32_t buyOwnerId, uint32_t sellOwnerId);
    void restoreResting(const Order& order);
    void removeExpiryIndex(int orderId);
    void addExpiryIndex(int orderId, int64_t expirySeconds);

    // Tick helper. The reverse conversion lives in price_format.h as a free
    // function; OrderBook's own toTicks() had no callers.
    inline double fromTicks(Price p) const {
        return static_cast<double>(p) / static_cast<double>(tickScale_);
    }
};

#endif // ORDERBOOK_H
