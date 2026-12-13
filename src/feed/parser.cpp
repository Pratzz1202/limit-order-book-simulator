#include "feed/parser.h"
#include <charconv>
#include <limits>
#include <sstream>
#include <string_view>
#include <vector>

namespace {
bool parseInt(std::string_view s, int& out) {
    auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), out);
    return error == std::errc{} && end == s.data() + s.size();
}
// Keep the exact input timestamp on events. Expiry deadlines are whole seconds.
int64_t eventSeconds(const std::string& timestamp) {
    const auto dot = timestamp.find('.');
    if (dot == std::string::npos) return EventParser::parseTimeSeconds(timestamp).value_or(-1);
    const auto digits = std::string_view(timestamp).substr(dot + 1);
    if (digits.empty() || digits.size() > 9 ||
        digits.find_first_not_of("0123456789") != std::string_view::npos)
        return -1;
    return EventParser::parseTimeSeconds(timestamp.substr(0, dot)).value_or(-1);
}
} // namespace

EventParser::EventParser(int64_t tickScale) : tickScale_(tickScale) {}

// Convert decimal input directly to ticks. Exact half ticks round away from zero.
bool EventParser::parseTicks(std::string_view s, Price& ticks) const {
    if (s.empty() || tickScale_ <= 0) return false;
    const bool negative = s.front() == '-';
    if (negative || s.front() == '+') s.remove_prefix(1);
    bool dot = false;
    unsigned digits = 0;
    uint64_t mantissa = 0, divisor = 1;
    for (char c : s) {
        if (c == '.' && !dot) {
            dot = true;
            continue;
        }
        if (c < '0' || c > '9' || ++digits > 18) return false;
        mantissa = mantissa * 10 + static_cast<unsigned>(c - '0');
        if (dot) divisor *= 10;
    }
    if (digits == 0) return false;
    const auto scaled = (static_cast<__int128_t>(mantissa) * tickScale_ + divisor / 2) / divisor;
    if (scaled > std::numeric_limits<Price>::max() / 2) return false;
    ticks = static_cast<Price>(negative ? -scaled : scaled);
    return true;
}

bool EventParser::parseOffset(std::string_view s, int& offset) const {
    Price ticks;
    if (!parseTicks(s, ticks) || ticks < INT32_MIN || ticks > INT32_MAX) return false;
    offset = static_cast<int>(ticks);
    return true;
}

std::optional<int64_t> EventParser::parseTimeSeconds(const std::string& ts) {
    int h = 0, m = 0, s = 0;
    char c1 = ':', c2 = ':';
    std::istringstream iss(ts);
    if (!(iss >> h >> c1 >> m >> c2 >> s)) return std::nullopt;
    if (!iss.eof() || c1 != ':' || c2 != ':') return std::nullopt;
    if (h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) return std::nullopt;
    return static_cast<int64_t>(h * 3600 + m * 60 + s);
}

std::optional<OrderSide> EventParser::parseSide(const std::string& s) {
    if (s == "BUY") return OrderSide::BUY;
    if (s == "SELL") return OrderSide::SELL;
    return std::nullopt;
}
std::optional<OrderType> EventParser::parseType(const std::string& s) {
    if (s == "LIMIT") return OrderType::LIMIT;
    if (s == "MARKET") return OrderType::MARKET;
    return std::nullopt;
}
std::optional<TimeInForce> EventParser::parseTif(const std::string& s) {
    if (s == "GTC") return TimeInForce::GTC;
    if (s == "IOC") return TimeInForce::IOC;
    if (s == "FOK") return TimeInForce::FOK;
    if (s == "DAY") return TimeInForce::DAY;
    if (s == "GTD") return TimeInForce::GTD;
    return std::nullopt;
}

std::optional<PegType> EventParser::parsePeg(const std::string& s) {
    if (s == "NONE") return PegType::NONE;
    if (s == "MID") return PegType::MID;
    if (s == "PRIMARY") return PegType::PRIMARY;
    return std::nullopt;
}

ParseResult EventParser::parseLine(const std::string& line, uint64_t seq,
                                   const std::string& defaultSymbol) const {
    if (line.empty()) return {false, RejectReason::NONE, {}};
    size_t pos = line.find_first_not_of(" \t\r\n");
    if (pos == std::string::npos) return {false, RejectReason::NONE, {}};
    if (line[pos] == '#') return {false, RejectReason::NONE, {}};

    if (line.back() == '\r')
        return parseLine(line.substr(0, line.find_last_not_of("\r") + 1), seq, defaultSymbol);
    auto result = (line.size() > 1 && line[1] == ',') ? parseCompactCsvLine(line, seq, defaultSymbol)
                                                      : parseHumanLine(line, seq, defaultSymbol);
    if (!result.ok) return result;
    const auto& ev = result.event;
    if (ev.symbol.empty() || ev.symbol.find_first_of(",\"\r\n") != std::string::npos ||
        ev.timestampSeconds < 0)
        return {false, RejectReason::MALFORMED, {}};
    if (ev.order.tif == TimeInForce::GTD && ev.order.expirySeconds < 0)
        return {false, RejectReason::INVALID_GTD, {}};
    return result;
}

ParseResult EventParser::parseHumanLine(const std::string& line, uint64_t seq,
                                        const std::string& defaultSymbol) const {
    std::istringstream iss(line);
    std::string ts;
    if (!(iss >> ts)) return {false, RejectReason::MALFORMED, {}};
    std::string word;
    if (!(iss >> word)) return {false, RejectReason::MALFORMED, {}};

    EngineEvent ev;
    ev.seq = seq;
    ev.timestamp = ts;
    ev.timestampSeconds = eventSeconds(ts);
    ev.symbol = defaultSymbol;

    if (word == "CANCEL") {
        std::string tok;
        bool haveId = false;
        while (iss >> tok) {
            if (tok.rfind("id=", 0) == 0) {
                std::string v = tok.substr(3);
                int idv = 0;
                if (!v.empty() && parseInt(v, idv)) {
                    ev.targetId = idv;
                    haveId = true;
                } else
                    return {false, RejectReason::MALFORMED, {}};
            } else if (tok.rfind("symbol=", 0) == 0) {
                ev.symbol = tok.substr(7);
            } else
                return {false, RejectReason::MALFORMED, {}};
        }
        if (!haveId) return {false, RejectReason::MISSING_FIELD, {}};
        ev.type = EventType::CANCEL;
        return {true, RejectReason::NONE, ev};
    }

    if (word == "MODIFY") {
        std::string tok;
        bool haveId = false, havePx = false, haveQty = false;
        Price px = 0;
        int q = 0;
        int idv = 0;
        while (iss >> tok) {
            if (tok.rfind("id=", 0) == 0) {
                std::string v = tok.substr(3);
                if (!v.empty() && parseInt(v, idv))
                    haveId = true;
                else
                    return {false, RejectReason::MALFORMED, {}};
            } else if (tok.rfind("price=", 0) == 0) {
                std::string v = tok.substr(6);
                if (!v.empty() && parseTicks(v, px))
                    havePx = true;
                else
                    return {false, RejectReason::MALFORMED, {}};
            } else if (tok.rfind("qty=", 0) == 0) {
                std::string v = tok.substr(4);
                if (!v.empty() && parseInt(v, q))
                    haveQty = true;
                else
                    return {false, RejectReason::MALFORMED, {}};
            } else if (tok.rfind("symbol=", 0) == 0) {
                ev.symbol = tok.substr(7);
            } else
                return {false, RejectReason::MALFORMED, {}};
        }
        if (!(haveId && havePx && haveQty)) return {false, RejectReason::MISSING_FIELD, {}};
        if (px <= 0) return {false, RejectReason::INVALID_PRICE, {}};
        if (q <= 0) return {false, RejectReason::INVALID_QTY, {}};
        ev.type = EventType::MODIFY;
        ev.targetId = idv;
        ev.newPriceTicks = px;
        ev.newQty = q;
        return {true, RejectReason::NONE, ev};
    }

    if (word == "AUCTION_OPEN" || word == "AUCTION_CLOSE") {
        std::string tok;
        while (iss >> tok) {
            if (tok.rfind("symbol=", 0) == 0) {
                ev.symbol = tok.substr(7);
            } else
                return {false, RejectReason::MALFORMED, {}};
        }
        ev.type = (word == "AUCTION_OPEN") ? EventType::AUCTION_OPEN : EventType::AUCTION_CLOSE;
        return {true, RejectReason::NONE, ev};
    }

    auto maybeType = parseType(word);
    if (!maybeType) return {false, RejectReason::MALFORMED, {}};
    std::string sideStr;
    if (!(iss >> sideStr)) return {false, RejectReason::MALFORMED, {}};
    auto maybeSide = parseSide(sideStr);
    if (!maybeSide) return {false, RejectReason::MALFORMED, {}};

    Order o;
    o.timestamp = ts;
    o.type = *maybeType;
    o.side = *maybeSide;
    o.tif = TimeInForce::GTC;

    if (o.type == OrderType::LIMIT) {
        std::string pxStr, qtyStr;
        if (!(iss >> pxStr >> qtyStr)) return {false, RejectReason::MALFORMED, {}};
        Price px = 0;
        int q = 0;
        if (!parseTicks(pxStr, px) || !parseInt(qtyStr, q)) return {false, RejectReason::MALFORMED, {}};
        // Validate the price after reading the optional peg.
        if (px < 0) return {false, RejectReason::INVALID_PRICE, {}};
        if (q <= 0) return {false, RejectReason::INVALID_QTY, {}};
        o.priceTicks = px;
        o.quantity = q;
    } else {
        std::string qtyStr;
        if (!(iss >> qtyStr)) return {false, RejectReason::MALFORMED, {}};
        int q = 0;
        if (!parseInt(qtyStr, q)) return {false, RejectReason::MALFORMED, {}};
        if (q <= 0) return {false, RejectReason::INVALID_QTY, {}};
        o.quantity = q;
        o.priceTicks = 0;
    }

    std::string tok;
    std::optional<int64_t> gtdSeconds;
    while (iss >> tok) {
        if (tok.rfind("id=", 0) == 0) {
            std::string v = tok.substr(3);
            int idv = 0;
            if (v.empty() || !parseInt(v, idv)) return {false, RejectReason::MALFORMED, {}};
            o.id = idv;
        } else if (tok.rfind("tif=", 0) == 0) {
            auto maybeT = parseTif(tok.substr(4));
            if (maybeT)
                o.tif = *maybeT;
            else
                return {false, RejectReason::INVALID_TIF, {}};
        } else if (tok.rfind("gtd=", 0) == 0) {
            auto maybe = parseTimeSeconds(tok.substr(4));
            if (!maybe) return {false, RejectReason::INVALID_GTD, {}};
            gtdSeconds = *maybe;
        } else if (tok.rfind("peak=", 0) == 0 || tok.rfind("display=", 0) == 0) {
            std::string v = tok.substr(tok.find('=') + 1);
            int pv = 0;
            if (!v.empty() && parseInt(v, pv))
                o.displayQty = pv;
            else
                return {false, RejectReason::MALFORMED, {}};
        } else if (tok.rfind("peg=", 0) == 0) {
            auto maybeP = parsePeg(tok.substr(4));
            if (maybeP)
                o.pegType = *maybeP;
            else
                return {false, RejectReason::INVALID_PEG, {}};
        } else if (tok.rfind("peg_offset=", 0) == 0) {
            std::string v = tok.substr(11);
            if (!parseOffset(v, o.pegOffsetTicks)) return {false, RejectReason::MALFORMED, {}};
        } else if (tok.rfind("symbol=", 0) == 0) {
            ev.symbol = tok.substr(7);
        } else if (tok.rfind("owner=", 0) == 0) {
            o.owner = tok.substr(6);
        } else
            return {false, RejectReason::MALFORMED, {}};
    }

    if (o.tif == TimeInForce::GTD) {
        if (!gtdSeconds) return {false, RejectReason::INVALID_GTD, {}};
        o.expirySeconds = *gtdSeconds;
    }
    // Now that any peg= token has been seen, apply the deferred price rule.
    // MARKET orders are exempt: they carry no price by definition.
    if (o.type == OrderType::LIMIT && o.pegType == PegType::NONE && o.priceTicks <= 0) {
        return {false, RejectReason::INVALID_PRICE, {}};
    }

    ev.type = EventType::ADD;
    ev.order = o;
    return {true, RejectReason::NONE, ev};
}

ParseResult EventParser::parseCompactCsvLine(const std::string& line, uint64_t seq,
                                             const std::string& defaultSymbol) const {
    // Compact:
    // A,ts,id,side,price,qty[,tif[,symbol[,owner[,gtd]]]]
    // X,ts,id[,symbol]
    // M,ts,id,price,qty[,symbol]
    // O,ts[,symbol] (auction open)
    // C,ts[,symbol] (auction close)
    if (line.empty()) return {false, RejectReason::MALFORMED, {}};
    char tag = line[0];
    if (!(tag == 'A' || tag == 'X' || tag == 'M' || tag == 'O' || tag == 'C'))
        return {false, RejectReason::MALFORMED, {}};

    std::vector<std::string> parts;
    parts.reserve(10);
    std::string cur;
    cur.reserve(line.size());
    for (char c : line) {
        if (c == ',') {
            parts.push_back(cur);
            cur.clear();
        } else
            cur.push_back(c);
    }
    parts.push_back(cur);

    const bool auction = tag == 'O' || tag == 'C';
    const size_t maxFields = auction ? 3 : (tag == 'X' ? 4 : (tag == 'M' ? 6 : 13));
    if (parts.size() < (auction ? 2u : 3u) || parts.size() > maxFields)
        return {false, RejectReason::MALFORMED, {}};
    EngineEvent ev;
    ev.seq = seq;
    ev.timestamp = parts[1];
    ev.timestampSeconds = eventSeconds(parts[1]);
    ev.symbol = defaultSymbol;

    if (tag == 'X') {
        int idv = 0;
        if (!parseInt(parts[2], idv)) return {false, RejectReason::MALFORMED, {}};
        if (parts.size() >= 4 && !parts[3].empty()) ev.symbol = parts[3];
        ev.type = EventType::CANCEL;
        ev.targetId = idv;
        return {true, RejectReason::NONE, ev};
    }
    if (auction) {
        if (parts.size() >= 3 && !parts[2].empty()) ev.symbol = parts[2];
        ev.type = (tag == 'O') ? EventType::AUCTION_OPEN : EventType::AUCTION_CLOSE;
        return {true, RejectReason::NONE, ev};
    }
    if (tag == 'M') {
        if (parts.size() < 5) return {false, RejectReason::MALFORMED, {}};
        int idv = 0, q = 0;
        Price px = 0;
        if (!parseInt(parts[2], idv)) return {false, RejectReason::MALFORMED, {}};
        if (!parseTicks(parts[3], px)) return {false, RejectReason::MALFORMED, {}};
        if (!parseInt(parts[4], q)) return {false, RejectReason::MALFORMED, {}};
        if (px <= 0) return {false, RejectReason::INVALID_PRICE, {}};
        if (q <= 0) return {false, RejectReason::INVALID_QTY, {}};
        if (parts.size() >= 6 && !parts[5].empty()) ev.symbol = parts[5];
        ev.type = EventType::MODIFY;
        ev.targetId = idv;
        ev.newPriceTicks = px;
        ev.newQty = q;
        return {true, RejectReason::NONE, ev};
    }

    // 'A'
    if (parts.size() < 6) return {false, RejectReason::MALFORMED, {}};
    int idv = 0, q = 0;
    Price px = 0;
    if (!parseInt(parts[2], idv)) return {false, RejectReason::MALFORMED, {}};
    auto maybeSide = parseSide(parts[3]);
    if (!maybeSide) return {false, RejectReason::MALFORMED, {}};
    if (!parseTicks(parts[4], px)) return {false, RejectReason::MALFORMED, {}};
    if (!parseInt(parts[5], q)) return {false, RejectReason::MALFORMED, {}};
    if (px < 0) return {false, RejectReason::INVALID_PRICE, {}}; // see below for the >0 rule
    if (q <= 0) return {false, RejectReason::INVALID_QTY, {}};

    Order o;
    o.id = idv;
    o.timestamp = ev.timestamp;
    o.side = *maybeSide;
    o.type = OrderType::LIMIT;
    o.priceTicks = px;
    o.quantity = q;
    o.tif = TimeInForce::GTC;

    if (parts.size() >= 7 && !parts[6].empty()) {
        auto maybeT = parseTif(parts[6]);
        if (!maybeT) return {false, RejectReason::INVALID_TIF, {}};
        o.tif = *maybeT;
    }
    if (parts.size() >= 8 && !parts[7].empty()) ev.symbol = parts[7];
    if (parts.size() >= 9 && !parts[8].empty()) o.owner = parts[8];
    if (parts.size() >= 10 && !parts[9].empty()) {
        if (o.tif != TimeInForce::GTD) return {false, RejectReason::INVALID_GTD, {}};
        auto maybe = parseTimeSeconds(parts[9]);
        if (!maybe) return {false, RejectReason::INVALID_GTD, {}};
        o.expirySeconds = *maybe;
    }
    if (parts.size() >= 11 && !parts[10].empty()) {
        int pv = 0;
        if (!parseInt(parts[10], pv)) return {false, RejectReason::MALFORMED, {}};
        o.displayQty = pv;
    }
    if (parts.size() >= 12 && !parts[11].empty()) {
        auto maybeP = parsePeg(parts[11]);
        if (!maybeP) return {false, RejectReason::INVALID_PEG, {}};
        o.pegType = *maybeP;
    }
    if (parts.size() >= 13 && !parts[12].empty()) {
        if (!parseOffset(parts[12], o.pegOffsetTicks)) return {false, RejectReason::MALFORMED, {}};
    }

    // Deferred until the peg column (11) has been read.
    if (o.pegType == PegType::NONE && o.priceTicks <= 0) {
        return {false, RejectReason::INVALID_PRICE, {}};
    }

    ev.type = EventType::ADD;
    ev.order = o;
    return {true, RejectReason::NONE, ev};
}
