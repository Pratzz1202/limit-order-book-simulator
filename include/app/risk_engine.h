#ifndef RISK_ENGINE_H
#define RISK_ENGINE_H

#include "domain/order.h"
#include "domain/orderbook.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct RiskConfig {
    int maxQty{0};            // 0 = disabled
    double maxNotional{0.0};  // 0 = disabled
    double priceBandPct{0.0}; // 0 = disabled (0.05 = 5%)
    bool selfTradePrevention{false};
    double maxOtr{0.0};      // 0 = disabled (orders per trade)
    double maxOtrOwner{0.0}; // 0 = disabled (per-owner orders per trade)
    uint64_t minTradesForOtr{1};
};

// Admission checks and order-to-trade counters.
class RiskEngine {
public:
    RiskEngine(const RiskConfig& cfg, int64_t tickScale) : cfg_(cfg), tickScale_(tickScale) {}

    const RiskConfig& config() const { return cfg_; }

    // Counts a submitted order/cancel/modify against the book-wide and, when the
    // order names one, the per-owner order-to-trade ratio.
    void noteOrderAction(std::string_view owner);
    void noteTrades(std::string_view buyOwner, std::string_view sellOwner);

    // Returns the reason to refuse `o`, or NONE to admit it. `book` supplies the
    // reference price for notional and band checks and the resting orders for
    // self-trade prevention.
    RejectReason check(const OrderBook& book, const Order& o) const;

    struct Counters {
        uint64_t orders{0};
        uint64_t trades{0};
    };

private:
    friend class Checkpoint;
    struct StringHash {
        using is_transparent = void;
        size_t operator()(std::string_view sv) const noexcept {
            return std::hash<std::string_view>{}(sv);
        }
        size_t operator()(const std::string& s) const noexcept {
            return std::hash<std::string_view>{}(s);
        }
    };

    // Price used to value an order. Empty when a market order faces an empty
    // book and therefore cannot be valued -- which is not a rejection.
    std::optional<double> referencePrice(const OrderBook& book, const Order& o) const;

    RiskConfig cfg_;
    int64_t tickScale_{100};

    Counters bookWide_;
    std::unordered_map<std::string, Counters, StringHash, std::equal_to<>> byOwner_;
};

#endif // RISK_ENGINE_H
