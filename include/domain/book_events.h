#ifndef BOOK_EVENTS_H
#define BOOK_EVENTS_H

#include "domain/order.h"

#include <cstddef>
#include <string_view>

// Borrowed views are valid for the duration of the callback.

// One price level, as seen from the top of a side.
struct BookLevel {
    Price priceTicks{0};
    int64_t qty{0};
};

struct TradeEvent {
    std::string_view timestamp;
    Price priceTicks{0};
    int qty{0};
    int buyId{0};
    int sellId{0};
    // Who traded. Carried on the event because a fully filled maker is removed
    // from the book immediately, so it cannot be looked up afterwards -- and the
    // risk layer needs it to maintain per-owner order-to-trade ratios.
    std::string_view buyOwner;
    std::string_view sellOwner;
};

// Top of book, plus optional depth when the sink asked for it.
//
// `bids`/`asks` point at buffers owned by the book and are valid only for the
// duration of the callback.
struct QuoteEvent {
    std::string_view timestamp;
    bool hasBid{false};
    bool hasAsk{false};
    Price bidPriceTicks{0};
    Price askPriceTicks{0};
    int64_t bidQty{0};
    int64_t askQty{0};
    // Depth buffers owned by the book, valid only during the callback.
    // bidDepth/askDepth are how many entries were actually filled -- the sides
    // can differ, and inferring presence from a zero quantity would be wrong for
    // any level that legitimately holds none.
    const BookLevel* bids{nullptr};
    const BookLevel* asks{nullptr};
    size_t bidDepth{0};
    size_t askDepth{0};
};

// Receives book output. The default implementation ignores everything, so a
// book constructed without a sink does no work beyond matching.
class BookEventSink {
public:
    virtual ~BookEventSink() = default;

    virtual void onTrade(const TradeEvent&) {}
    virtual void onQuote(const QuoteEvent&) {}

    // How many price levels per side this sink wants in QuoteEvent. Returning 1
    // (the default) means top-of-book only and skips the depth walk entirely.
    virtual size_t depthWanted() const { return 1; }
};

// Shared no-op sink, so the book never needs a null check on the hot path.
inline BookEventSink& nullBookEventSink() {
    struct NullSink final : BookEventSink {
        size_t depthWanted() const override { return 0; }
    };
    static NullSink sink;
    return sink;
}

#endif // BOOK_EVENTS_H
