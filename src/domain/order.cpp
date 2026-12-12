#include "domain/order.h"

const char* toString(RejectReason r) {
    switch (r) {
    case RejectReason::NONE:
        return "NONE";
    case RejectReason::MALFORMED:
        return "MALFORMED";
    case RejectReason::MISSING_FIELD:
        return "MISSING_FIELD";
    case RejectReason::INVALID_QTY:
        return "INVALID_QTY";
    case RejectReason::INVALID_PRICE:
        return "INVALID_PRICE";
    case RejectReason::DUPLICATE_ID:
        return "DUPLICATE_ID";
    case RejectReason::UNKNOWN_ID:
        return "UNKNOWN_ID";
    case RejectReason::INVALID_TIF:
        return "INVALID_TIF";
    case RejectReason::INVALID_GTD:
        return "INVALID_GTD";
    case RejectReason::INVALID_PEG:
        return "INVALID_PEG";
    case RejectReason::INVALID_AUCTION:
        return "INVALID_AUCTION";
    case RejectReason::SESSION_END_INVALID:
        return "SESSION_END_INVALID";
    case RejectReason::SELF_TRADE:
        return "SELF_TRADE";
    case RejectReason::RISK_MAX_QTY:
        return "RISK_MAX_QTY";
    case RejectReason::RISK_MAX_NOTIONAL:
        return "RISK_MAX_NOTIONAL";
    case RejectReason::RISK_PRICE_BAND:
        return "RISK_PRICE_BAND";
    case RejectReason::RISK_OTR:
        return "RISK_OTR";
    case RejectReason::RISK_OTR_OWNER:
        return "RISK_OTR_OWNER";
    }
    return "UNKNOWN";
}

const char* toString(CancelReason r) {
    switch (r) {
    case CancelReason::NONE:
        return "NONE";
    case CancelReason::NO_LIQUIDITY:
        return "NO_LIQUIDITY";
    }
    return "UNKNOWN";
}

const char* toString(ExecStatus s) {
    switch (s) {
    case ExecStatus::Rejected:
        return "REJECTED";
    case ExecStatus::Accepted:
        return "ACCEPTED";
    case ExecStatus::Resting:
        return "RESTING";
    case ExecStatus::Filled:
        return "FILLED";
    case ExecStatus::CanceledUnfilled:
        return "CANCELED_UNFILLED";
    }
    return "UNKNOWN";
}
