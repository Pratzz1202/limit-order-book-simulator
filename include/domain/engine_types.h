#ifndef ENGINE_TYPES_H
#define ENGINE_TYPES_H

// Shared feed messages and execution results.

#include "domain/order.h"
#include <cstdint>
#include <string>

enum class EventType { ADD, CANCEL, MODIFY, EXPIRE, AUCTION_OPEN, AUCTION_CLOSE };
enum class EventStatus { ACK, REJECT };

struct EngineEvent {
    uint64_t seq{0};
    std::string timestamp;
    int64_t timestampSeconds{-1}; // seconds from midnight, -1 if unknown
    std::string symbol{"DEFAULT"};
    EventType type{EventType::ADD};
    Order order{};          // for ADD
    int targetId{0};        // for CANCEL/MODIFY
    Price newPriceTicks{0}; // for MODIFY
    int newQty{0};          // for MODIFY
};

// Outcome of one input event.
//
// `status` is admission control only: did the venue accept the message. The
// execution outcome is separate -- an IOC that found no liquidity is ACK with
// exec == CanceledUnfilled, never a REJECT.
struct EventResult {
    EventStatus status{EventStatus::ACK};
    RejectReason reason{RejectReason::NONE};
    ExecStatus exec{ExecStatus::Accepted};
    CancelReason cancel{CancelReason::NONE};
    int filledQty{0};
    int canceledQty{0}; // quantity eliminated rather than rested
};

#endif // ENGINE_TYPES_H
