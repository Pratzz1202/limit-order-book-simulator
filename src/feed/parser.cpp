#include "feed/parser.h"
#include <array>
#include <charconv>
#include <limits>
#include <string_view>

namespace {
bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

bool nextToken(std::string_view& rest, std::string_view& tok) {
    size_t i = 0;
    while (i < rest.size() && isSpace(rest[i])) ++i;
    if (i >= rest.size()) {
        rest = {};
        return false;
    }
    size_t j = i;
    while (j < rest.size() && !isSpace(rest[j])) ++j;
    tok = rest.substr(i, j - i);
    rest.remove_prefix(j);
    return true;
}

bool parseInt(std::string_view s, int& out) {
    if (s.empty()) return false;
    auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), out);
    return error == std::errc{} && end == s.data() + s.size();
}

bool parseUnsignedPart(std::string_view s, int& out) {
    if (s.empty() || s.front() < '0' || s.front() > '9') return false;
    auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), out);
    return error == std::errc{} && end == s.data() + s.size();
}

std::optional<int64_t> parseTimeSecondsView(std::string_view ts) {
    const size_t c1 = ts.find(':');
    if (c1 == std::string_view::npos) return std::nullopt;
    const size_t c2 = ts.find(':', c1 + 1);
    if (c2 == std::string_view::npos) return std::nullopt;
    if (ts.find(':', c2 + 1) != std::string_view::npos) return std::nullopt;
    int h = 0, m = 0, s = 0;
    if (!parseUnsignedPart(ts.substr(0, c1), h) ||
        !parseUnsignedPart(ts.substr(c1 + 1, c2 - c1 - 1), m) ||
        !parseUnsignedPart(ts.substr(c2 + 1), s))
        return std::nullopt;
    if (h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) return std::nullopt;
    return static_cast<int64_t>(h * 3600 + m * 60 + s);
}

// Keep the exact input timestamp on events. Expiry deadlines are whole seconds.
int64_t eventSeconds(std::string_view timestamp) {
    const auto dot = timestamp.find('.');
    if (dot == std::string_view::npos) return parseTimeSecondsView(timestamp).value_or(-1);
    const auto digits = timestamp.substr(dot + 1);
    if (digits.empty() || digits.size() > 9 ||
        digits.find_first_not_of("0123456789") != std::string_view::npos)
        return -1;
    return parseTimeSecondsView(timestamp.substr(0, dot)).value_or(-1);
}

std::optional<OrderSide> parseSideView(std::string_view s) {
    if (s == "BUY") return OrderSide::BUY;
    if (s == "SELL") return OrderSide::SELL;
    return std::nullopt;
}

std::optional<OrderType> parseTypeView(std::string_view s) {
    if (s == "LIMIT") return OrderType::LIMIT;
    if (s == "MARKET") return OrderType::MARKET;
    return std::nullopt;
}

std::optional<TimeInForce> parseTifView(std::string_view s) {
    if (s == "GTC") return TimeInForce::GTC;
    if (s == "IOC") return TimeInForce::IOC;
    if (s == "FOK") return TimeInForce::FOK;
    if (s == "DAY") return TimeInForce::DAY;
    if (s == "GTD") return TimeInForce::GTD;
    return std::nullopt;
}

std::optional<PegType> parsePegView(std::string_view s) {
    if (s == "NONE") return PegType::NONE;
    if (s == "MID") return PegType::MID;
    if (s == "PRIMARY") return PegType::PRIMARY;
    return std::nullopt;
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
    return parseTimeSecondsView(ts);
}

std::optional<OrderSide> EventParser::parseSide(const std::string& s) {
    return parseSideView(s);
}

std::optional<OrderType> EventParser::parseType(const std::string& s) {
    return parseTypeView(s);
}

std::optional<TimeInForce> EventParser::parseTif(const std::string& s) {
    return parseTifView(s);
}

std::optional<PegType> EventParser::parsePeg(const std::string& s) {
    return parsePegView(s);
}

ParseResult EventParser::parseLine(const std::string& line, uint64_t seq,
                                   const std::string& defaultSymbol) const {
    std::string_view sv(line);
    while (!sv.empty() && sv.back() == '\r') sv.remove_suffix(1);
    if (sv.empty()) return {false, RejectReason::NONE, {}};
    const size_t pos = sv.find_first_not_of(" \t\r\n");
    if (pos == std::string_view::npos) return {false, RejectReason::NONE, {}};
    if (sv[pos] == '#') return {false, RejectReason::NONE, {}};

    auto result = (sv.size() > 1 && sv[1] == ',') ? parseCompactCsvLine(sv, seq, defaultSymbol)
                                                  : parseHumanLine(sv, seq, defaultSymbol);
    if (!result.ok) return result;
    const auto& ev = result.event;
    if (ev.symbol.empty() || ev.symbol.find_first_of(",\"\r\n") != std::string::npos ||
        ev.timestampSeconds < 0)
        return {false, RejectReason::MALFORMED, {}};
    if (ev.order.tif == TimeInForce::GTD && ev.order.expirySeconds < 0)
        return {false, RejectReason::INVALID_GTD, {}};
    return result;
}

ParseResult EventParser::parseHumanLine(std::string_view line, uint64_t seq,
                                        const std::string& defaultSymbol) const {
    std::string_view rest = line;
    std::string_view ts, word;
    if (!nextToken(rest, ts)) return {false, RejectReason::MALFORMED, {}};
    if (!nextToken(rest, word)) return {false, RejectReason::MALFORMED, {}};

    EngineEvent ev;
    ev.seq = seq;
    ev.timestamp.assign(ts);
    ev.timestampSeconds = eventSeconds(ts);
    ev.symbol = defaultSymbol;

    if (word == "CANCEL") {
        std::string_view tok;
        bool haveId = false;
        while (nextToken(rest, tok)) {
            if (tok.starts_with("id=")) {
                const auto v = tok.substr(3);
                int idv = 0;
                if (!v.empty() && parseInt(v, idv)) {
                    ev.targetId = idv;
                    haveId = true;
                } else
                    return {false, RejectReason::MALFORMED, {}};
            } else if (tok.starts_with("symbol=")) {
                ev.symbol.assign(tok.substr(7));
            } else
                return {false, RejectReason::MALFORMED, {}};
        }
        if (!haveId) return {false, RejectReason::MISSING_FIELD, {}};
        ev.type = EventType::CANCEL;
        return {true, RejectReason::NONE, std::move(ev)};
    }

    if (word == "MODIFY") {
        std::string_view tok;
        bool haveId = false, havePx = false, haveQty = false;
        Price px = 0;
        int q = 0;
        int idv = 0;
        while (nextToken(rest, tok)) {
            if (tok.starts_with("id=")) {
                const auto v = tok.substr(3);
                if (!v.empty() && parseInt(v, idv))
                    haveId = true;
                else
                    return {false, RejectReason::MALFORMED, {}};
            } else if (tok.starts_with("price=")) {
                const auto v = tok.substr(6);
                if (!v.empty() && parseTicks(v, px))
                    havePx = true;
                else
                    return {false, RejectReason::MALFORMED, {}};
            } else if (tok.starts_with("qty=")) {
                const auto v = tok.substr(4);
                if (!v.empty() && parseInt(v, q))
                    haveQty = true;
                else
                    return {false, RejectReason::MALFORMED, {}};
            } else if (tok.starts_with("symbol=")) {
                ev.symbol.assign(tok.substr(7));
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
        return {true, RejectReason::NONE, std::move(ev)};
    }

    if (word == "AUCTION_OPEN" || word == "AUCTION_CLOSE") {
        std::string_view tok;
        while (nextToken(rest, tok)) {
            if (tok.starts_with("symbol=")) {
                ev.symbol.assign(tok.substr(7));
            } else
                return {false, RejectReason::MALFORMED, {}};
        }
        ev.type = (word == "AUCTION_OPEN") ? EventType::AUCTION_OPEN : EventType::AUCTION_CLOSE;
        return {true, RejectReason::NONE, std::move(ev)};
    }

    auto maybeType = parseTypeView(word);
    if (!maybeType) return {false, RejectReason::MALFORMED, {}};
    std::string_view sideStr;
    if (!nextToken(rest, sideStr)) return {false, RejectReason::MALFORMED, {}};
    auto maybeSide = parseSideView(sideStr);
    if (!maybeSide) return {false, RejectReason::MALFORMED, {}};

    Order o;
    o.timestamp = ev.timestamp;
    o.type = *maybeType;
    o.side = *maybeSide;
    o.tif = TimeInForce::GTC;

    if (o.type == OrderType::LIMIT) {
        std::string_view pxStr, qtyStr;
        if (!nextToken(rest, pxStr) || !nextToken(rest, qtyStr))
            return {false, RejectReason::MALFORMED, {}};
        Price px = 0;
        int q = 0;
        if (!parseTicks(pxStr, px) || !parseInt(qtyStr, q)) return {false, RejectReason::MALFORMED, {}};
        // Validate the price after reading the optional peg.
        if (px < 0) return {false, RejectReason::INVALID_PRICE, {}};
        if (q <= 0) return {false, RejectReason::INVALID_QTY, {}};
        o.priceTicks = px;
        o.quantity = q;
    } else {
        std::string_view qtyStr;
        if (!nextToken(rest, qtyStr)) return {false, RejectReason::MALFORMED, {}};
        int q = 0;
        if (!parseInt(qtyStr, q)) return {false, RejectReason::MALFORMED, {}};
        if (q <= 0) return {false, RejectReason::INVALID_QTY, {}};
        o.quantity = q;
        o.priceTicks = 0;
    }

    std::string_view tok;
    std::optional<int64_t> gtdSeconds;
    while (nextToken(rest, tok)) {
        if (tok.starts_with("id=")) {
            const auto v = tok.substr(3);
            int idv = 0;
            if (v.empty() || !parseInt(v, idv)) return {false, RejectReason::MALFORMED, {}};
            o.id = idv;
        } else if (tok.starts_with("tif=")) {
            auto maybeT = parseTifView(tok.substr(4));
            if (maybeT)
                o.tif = *maybeT;
            else
                return {false, RejectReason::INVALID_TIF, {}};
        } else if (tok.starts_with("gtd=")) {
            auto maybe = parseTimeSecondsView(tok.substr(4));
            if (!maybe) return {false, RejectReason::INVALID_GTD, {}};
            gtdSeconds = *maybe;
        } else if (tok.starts_with("peak=") || tok.starts_with("display=")) {
            const auto v = tok.substr(tok.find('=') + 1);
            int pv = 0;
            if (!v.empty() && parseInt(v, pv))
                o.displayQty = pv;
            else
                return {false, RejectReason::MALFORMED, {}};
        } else if (tok.starts_with("peg=")) {
            auto maybeP = parsePegView(tok.substr(4));
            if (maybeP)
                o.pegType = *maybeP;
            else
                return {false, RejectReason::INVALID_PEG, {}};
        } else if (tok.starts_with("peg_offset=")) {
            const auto v = tok.substr(11);
            if (!parseOffset(v, o.pegOffsetTicks)) return {false, RejectReason::MALFORMED, {}};
        } else if (tok.starts_with("symbol=")) {
            ev.symbol.assign(tok.substr(7));
        } else if (tok.starts_with("owner=")) {
            o.owner.assign(tok.substr(6));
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
    ev.order = std::move(o);
    return {true, RejectReason::NONE, std::move(ev)};
}

ParseResult EventParser::parseCompactCsvLine(std::string_view line, uint64_t seq,
                                             const std::string& defaultSymbol) const {
    // Compact:
    // A,ts,id,side,price,qty[,tif[,symbol[,owner[,gtd[,peak[,peg[,peg_offset]]]]]]]
    // X,ts,id[,symbol]
    // M,ts,id,price,qty[,symbol]
    // O,ts[,symbol] (auction open)
    // C,ts[,symbol] (auction close)
    if (line.empty()) return {false, RejectReason::MALFORMED, {}};
    const char tag = line[0];
    if (!(tag == 'A' || tag == 'X' || tag == 'M' || tag == 'O' || tag == 'C'))
        return {false, RejectReason::MALFORMED, {}};

    const bool auction = tag == 'O' || tag == 'C';
    const size_t maxFields = auction ? 3 : (tag == 'X' ? 4 : (tag == 'M' ? 6 : 13));

    std::array<std::string_view, 13> parts{};
    size_t nparts = 0;
    std::string_view sv(line);
    size_t start = 0;
    while (true) {
        if (nparts >= maxFields) return {false, RejectReason::MALFORMED, {}};
        const size_t comma = sv.find(',', start);
        if (comma == std::string_view::npos) {
            parts[nparts++] = sv.substr(start);
            break;
        }
        parts[nparts++] = sv.substr(start, comma - start);
        start = comma + 1;
    }

    if (nparts < (auction ? 2u : 3u)) return {false, RejectReason::MALFORMED, {}};
    EngineEvent ev;
    ev.seq = seq;
    ev.timestamp.assign(parts[1]);
    ev.timestampSeconds = eventSeconds(parts[1]);
    ev.symbol = defaultSymbol;

    if (tag == 'X') {
        int idv = 0;
        if (!parseInt(parts[2], idv)) return {false, RejectReason::MALFORMED, {}};
        if (nparts >= 4 && !parts[3].empty()) ev.symbol.assign(parts[3]);
        ev.type = EventType::CANCEL;
        ev.targetId = idv;
        return {true, RejectReason::NONE, std::move(ev)};
    }
    if (auction) {
        if (nparts >= 3 && !parts[2].empty()) ev.symbol.assign(parts[2]);
        ev.type = (tag == 'O') ? EventType::AUCTION_OPEN : EventType::AUCTION_CLOSE;
        return {true, RejectReason::NONE, std::move(ev)};
    }
    if (tag == 'M') {
        if (nparts < 5) return {false, RejectReason::MALFORMED, {}};
        int idv = 0, q = 0;
        Price px = 0;
        if (!parseInt(parts[2], idv)) return {false, RejectReason::MALFORMED, {}};
        if (!parseTicks(parts[3], px)) return {false, RejectReason::MALFORMED, {}};
        if (!parseInt(parts[4], q)) return {false, RejectReason::MALFORMED, {}};
        if (px <= 0) return {false, RejectReason::INVALID_PRICE, {}};
        if (q <= 0) return {false, RejectReason::INVALID_QTY, {}};
        if (nparts >= 6 && !parts[5].empty()) ev.symbol.assign(parts[5]);
        ev.type = EventType::MODIFY;
        ev.targetId = idv;
        ev.newPriceTicks = px;
        ev.newQty = q;
        return {true, RejectReason::NONE, std::move(ev)};
    }

    // 'A'
    if (nparts < 6) return {false, RejectReason::MALFORMED, {}};
    int idv = 0, q = 0;
    Price px = 0;
    if (!parseInt(parts[2], idv)) return {false, RejectReason::MALFORMED, {}};
    auto maybeSide = parseSideView(parts[3]);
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

    if (nparts >= 7 && !parts[6].empty()) {
        auto maybeT = parseTifView(parts[6]);
        if (!maybeT) return {false, RejectReason::INVALID_TIF, {}};
        o.tif = *maybeT;
    }
    if (nparts >= 8 && !parts[7].empty()) ev.symbol.assign(parts[7]);
    if (nparts >= 9 && !parts[8].empty()) o.owner.assign(parts[8]);
    if (nparts >= 10 && !parts[9].empty()) {
        if (o.tif != TimeInForce::GTD) return {false, RejectReason::INVALID_GTD, {}};
        auto maybe = parseTimeSecondsView(parts[9]);
        if (!maybe) return {false, RejectReason::INVALID_GTD, {}};
        o.expirySeconds = *maybe;
    }
    if (nparts >= 11 && !parts[10].empty()) {
        int pv = 0;
        if (!parseInt(parts[10], pv)) return {false, RejectReason::MALFORMED, {}};
        o.displayQty = pv;
    }
    if (nparts >= 12 && !parts[11].empty()) {
        auto maybeP = parsePegView(parts[11]);
        if (!maybeP) return {false, RejectReason::INVALID_PEG, {}};
        o.pegType = *maybeP;
    }
    if (nparts >= 13 && !parts[12].empty()) {
        if (!parseOffset(parts[12], o.pegOffsetTicks)) return {false, RejectReason::MALFORMED, {}};
    }

    // Deferred until the peg column (11) has been read.
    if (o.pegType == PegType::NONE && o.priceTicks <= 0) {
        return {false, RejectReason::INVALID_PRICE, {}};
    }

    ev.type = EventType::ADD;
    ev.order = std::move(o);
    return {true, RejectReason::NONE, std::move(ev)};
}
