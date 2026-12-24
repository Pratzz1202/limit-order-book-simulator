#include "app/checkpoint.h"

#include <algorithm>
#include <climits>
#include <iomanip>
#include <locale>
#include <sstream>

namespace {
void require(bool ok) {
    if (!ok) throw std::runtime_error("invalid or incompatible checkpoint");
}

template <class Map> auto sortedKeys(const Map& map) {
    std::vector<std::string> keys;
    for (const auto& entry : map)
        keys.push_back(entry.first);
    std::sort(keys.begin(), keys.end());
    return keys;
}

// Leave allocator capacity and output paths out of the matching contract.
std::string header(const EngineConfig& c, const RiskConfig& r) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "LOB2 " << c.tickScale << ' ' << std::quoted(c.defaultSymbol) << ' '
        << std::quoted(c.sessionEnd) << ' ' << c.quotesDepth << ' ' << static_cast<int>(c.backend) << ' '
        << c.ladderMinTicks << ' ' << c.ladderMaxTicks << ' ' << c.ladderRanges.size();
    for (const auto& symbol : sortedKeys(c.ladderRanges)) {
        const auto [lo, hi] = c.ladderRanges.at(symbol);
        out << ' ' << std::quoted(symbol) << ' ' << lo << ' ' << hi;
    }
    out << ' ' << std::setprecision(17) << r.maxQty << ' ' << r.maxNotional << ' ' << r.priceBandPct
        << ' ' << r.selfTradePrevention << ' ' << r.maxOtr << ' ' << r.maxOtrOwner << ' '
        << r.minTradesForOtr << '\n';
    return out.str();
}
} // namespace

// FNV-1a detects accidental changes. Only load trusted local sessions.
uint64_t Checkpoint::checksum(std::string_view data, uint64_t seed) {
    for (char c : data)
        seed = (seed ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    return seed;
}

std::string Checkpoint::save(const MatchingEngine& e) {
    const auto& s = e.stats_;
    require(e.nextSeq_ >= s.totalEvents);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << header(e.config_, e.risk_.cfg_) << e.nextSeq_ << ' ' << s.totalEvents << ' '
        << e.quoteOnEveryEvent_ << ' '
        << e.keepTrades_ << ' ' << s.parseRejects << ' ' << s.addAck << ' ' << s.addReject << ' '
        << s.cancelAck << ' ' << s.cancelReject << ' ' << s.modifyAck << ' ' << s.modifyReject << ' '
        << s.expiries << ' ' << s.selfTradeRejects << ' ' << s.riskRejects << ' ' << s.otrOwnerRejects
        << ' ' << s.canceledUnfilled << '\n';
    const auto& risk = e.risk_;
    out << risk.bookWide_.orders << ' ' << risk.bookWide_.trades << ' ' << risk.byOwner_.size() << '\n';
    for (const auto& owner : sortedKeys(risk.byOwner_)) {
        const auto& c = risk.byOwner_.at(owner);
        out << std::quoted(owner) << ' ' << c.orders << ' ' << c.trades << '\n';
    }
    out << e.books_.size() << '\n';
    for (const auto& symbol : sortedKeys(e.books_)) {
        const auto& sb = e.books_.at(symbol);
        const auto& b = *sb.book;
        const auto& q = sb.sink->csv();
        require(b.checkInvariants());
        out << std::quoted(symbol) << ' ' << b.nextOrderId_ << ' ' << b.tick_ << ' ' << b.auctionMode_
            << ' ' << b.lastTradePxTicks_.value_or(0) << ' ' << b.stats_.trades << ' ' << b.stats_.fills
            << ' ' << b.stats_.fullFills << ' ' << b.stats_.partialFills << '\n'
            << q.hadBid_ << ' ' << q.hadAsk_ << ' ' << q.lastBid_ << ' ' << q.lastAsk_ << ' '
            << q.lastBidQty_ << ' ' << q.lastAskQty_ << '\n'
            << b.orderCount() << '\n';
        const auto& a = b.store_;
        auto write = [&](const auto& side) {
            side.forEachLevel([&](Price px, const auto& level) {
                for (auto i = level.head; i != OrderBook::kNoOrder; i = a.next[i])
                    out << a.id[i] << ' ' << int(a.side[i]) << ' ' << px << ' ' << a.qty[i] << ' '
                        << a.hidden[i] << ' ' << a.peak[i] << ' ' << int(a.pegType[i]) << ' '
                        << a.pegOffset[i] << ' ' << std::quoted(a.ownerName(a.owner[i])) << '\n';
                return true;
            });
        };
        b.withSides([&](const auto& sides) {
            write(sides.bids);
            write(sides.asks);
        });
        out << b.expiryQueue_.size() << '\n';
        for (auto [when, id] : b.expiryQueue_)
            out << when << ' ' << id << '\n';
    }
    require(out.good());
    auto data = out.str();
    return std::to_string(checksum(data)) + "\n" + data;
}

std::unique_ptr<MatchingEngine> Checkpoint::load(const std::string& image, const EngineConfig& config,
                                                 const RiskConfig& limits) {
    const auto pos = image.find('\n');
    require(pos != std::string::npos);
    const auto data = std::string_view(image).substr(pos + 1);
    const auto expected = header(config, limits);
    require(image.substr(0, pos) == std::to_string(checksum(data)) && data.starts_with(expected));
    std::istringstream in(std::string(data.substr(expected.size())));
    in.imbue(std::locale::classic());
    in.exceptions(std::ios::badbit | std::ios::failbit);
    auto e = std::make_unique<MatchingEngine>(config, limits);
    auto& s = e->stats_;
    in >> e->nextSeq_ >> s.totalEvents >> e->quoteOnEveryEvent_ >> e->keepTrades_ >> s.parseRejects >>
        s.addAck >> s.addReject >> s.cancelAck >> s.cancelReject >> s.modifyAck >> s.modifyReject >>
        s.expiries >> s.selfTradeRejects >> s.riskRejects >> s.otrOwnerRejects >> s.canceledUnfilled;
    require(e->nextSeq_ >= s.totalEvents);
    auto& risk = e->risk_;
    size_t owners, symbols;
    in >> risk.bookWide_.orders >> risk.bookWide_.trades >> owners;
    std::string name;
    for (size_t i = 0; i < owners; ++i) {
        in >> std::quoted(name);
        auto& c = risk.byOwner_[name];
        in >> c.orders >> c.trades;
    }
    in >> symbols;
    for (size_t n = 0; n < symbols; ++n) {
        in >> std::quoted(name);
        require(!name.empty() && !e->findBook(name));
        auto& sb = e->bookFor(name);
        auto& b = *sb.book;
        auto& q = sb.sink->csv();
        Price last;
        size_t orders, expiries;
        in >> b.nextOrderId_ >> b.tick_ >> b.auctionMode_ >> last >> b.stats_.trades >> b.stats_.fills >>
            b.stats_.fullFills >> b.stats_.partialFills >> q.hadBid_ >> q.hadAsk_ >> q.lastBid_ >>
            q.lastAsk_ >> q.lastBidQty_ >> q.lastAskQty_ >> orders;
        require(b.nextOrderId_ > 0 && b.nextOrderId_ <= int64_t{INT_MAX} + 1);
        if (last) {
            require(b.priceInRange(last));
            b.lastTradePxTicks_ = last;
        }
        for (size_t i = 0; i < orders; ++i) {
            Order o;
            int side, peg;
            in >> o.id >> side >> o.priceTicks >> o.quantity >> o.hiddenQty >> o.displayQty >> peg >>
                o.pegOffsetTicks >> std::quoted(o.owner);
            require((side == 0 || side == 1) && peg >= 0 && peg <= int(PegType::PRIMARY));
            o.side = static_cast<OrderSide>(side);
            o.pegType = static_cast<PegType>(peg);
            b.restoreResting(o);
        }
        in >> expiries;
        require(expiries <= orders);
        for (size_t i = 0; i < expiries; ++i) {
            int64_t when;
            int id;
            in >> when >> id;
            require(when >= 0 && b.hasOrder(id) && !b.expiryIndex_.contains(id));
            b.store_.expiry[b.idIndex_.at(id)] = when;
            b.addExpiryIndex(id, when);
        }
    }
    require(save(*e) == image);
    return e;
}
