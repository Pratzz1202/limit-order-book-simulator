#ifndef ORDER_H
#define ORDER_H

#include <cstdint>
#include <string>

enum class OrderSide { BUY, SELL };
enum class OrderType { LIMIT, MARKET };
enum class TimeInForce { GTC, IOC, FOK, DAY, GTD };
enum class PegType { NONE, MID, PRIMARY };

// Rejected messages cannot generate fills.
enum class RejectReason {
    NONE,
    MALFORMED,
    MISSING_FIELD,
    INVALID_QTY,
    INVALID_PRICE,
    DUPLICATE_ID,
    UNKNOWN_ID,
    INVALID_TIF,
    INVALID_GTD,
    INVALID_PEG,
    INVALID_AUCTION,
    SESSION_END_INVALID,
    SELF_TRADE,
    RISK_MAX_QTY,
    RISK_MAX_NOTIONAL,
    RISK_PRICE_BAND,
    RISK_OTR,
    RISK_OTR_OWNER
};

// Why an accepted order's remaining quantity was eliminated rather than rested.
enum class CancelReason {
    NONE,
    NO_LIQUIDITY // IOC/FOK/MARKET remainder killed for want of a counterparty
};

const char* toString(RejectReason r);
const char* toString(CancelReason r);

using Price = int64_t; // integer price ticks

// Admission and execution are separate outcomes.
enum class ExecStatus : uint8_t {
    Rejected,        // pre-book validation failed; book untouched, no fills
    Accepted,        // cancel/modify applied successfully
    Resting,         // add: remainder (possibly after partial fill) is on the book
    Filled,          // add: fully filled, nothing rests
    CanceledUnfilled // add: accepted, remainder eliminated -- see cancel reason
};

const char* toString(ExecStatus s);

struct Order {
    int id{0};
    std::string timestamp; // free-form; used for logs
    OrderSide side{OrderSide::BUY};
    OrderType type{OrderType::LIMIT};
    TimeInForce tif{TimeInForce::GTC};
    Price priceTicks{0}; // integer ticks (e.g., cents)
    int quantity{0};
    int displayQty{0}; // iceberg peak (0 = disabled)
    int hiddenQty{0};  // iceberg reserve (internal)
    PegType pegType{PegType::NONE};
    int pegOffsetTicks{0};
    std::string owner;         // optional owner/trader id (for STP)
    int64_t expirySeconds{-1}; // session seconds, -1 = no expiry

    Order() = default;

    // Member order matches declaration order (avoids -Wreorder-ctor).
    Order(int id_, const std::string& ts_, OrderSide side_, OrderType type_, TimeInForce tif_,
          Price priceTicks_, int quantity_, const std::string& owner_ = "", int64_t expirySeconds_ = -1,
          int displayQty_ = 0, PegType pegType_ = PegType::NONE, int pegOffsetTicks_ = 0)
        : id(id_), timestamp(ts_), side(side_), type(type_), tif(tif_), priceTicks(priceTicks_),
          quantity(quantity_), displayQty(displayQty_), hiddenQty(0), pegType(pegType_),
          pegOffsetTicks(pegOffsetTicks_), owner(owner_), expirySeconds(expirySeconds_) {}
};

struct Trade {
    std::string timestamp;
    Price priceTicks{0}; // integer ticks; converted to dollars only at output
    int quantity{0};
    int buyId{0};
    int sellId{0};
};

#endif // ORDER_H
