#include "ledger.h"
#include <algorithm>
#include <cstdlib>
#include <limits>

namespace mm {
namespace {
int64_t narrow(__int128_t x) {
    if (x < std::numeric_limits<int64_t>::min() || x > std::numeric_limits<int64_t>::max())
        throw std::overflow_error("ledger overflow");
    return static_cast<int64_t>(x);
}
int64_t addProduct(int64_t base, int64_t x, int64_t y) {
    return narrow(base + static_cast<__int128_t>(x) * y);
}
} // namespace
Ledger::Ledger(int initial, int limit, Money midpoint, Fees costs)
    : q_(initial), limit_(limit), costs_(costs), mid_(midpoint), cash_(0) {
    require(limit > 0 && initial >= -limit && initial <= limit && midpoint > 0,
            "invalid initial endowment");
    peak = std::abs(q_);
    cash_ = addProduct(0, -q_, mid_);
}
Money Ledger::equity() const {
    return addProduct(cash_, q_, mid_);
}
void Ledger::check() {
    const Money value = equity();
    require(value == static_cast<__int128_t>(makerEdge) + takerEdge + exitEdge + mtm - fees,
            "unreconciled equity");
    high_ = std::max(high_, value);
    drawdown = std::max(drawdown, narrow(static_cast<__int128_t>(high_) - value));
}
void Ledger::advance(Time t) {
    require(t >= last_, "ledger time reversal");
    Time dt = t - last_;
    inventoryNs = addProduct(inventoryNs, q_, dt);
    absoluteNs = addProduct(absoluteNs, std::abs(q_), dt);
    squareNs = addProduct(squareNs, int64_t(q_) * q_, dt);
    if (std::abs(q_) == limit_) capNs += dt;
    if (5LL * std::abs(q_) > 4LL * limit_) highNs += dt;
    if (!valid_) invalidNs += dt;
    last_ = t;
}
void Ledger::mark(Time t, Money midpoint) {
    require(midpoint >= 0, "negative midpoint");
    advance(t);
    valid_ = midpoint > 0;
    if (!valid_) return;
    mtm = addProduct(mtm, q_, midpoint - mid_);
    mid_ = midpoint;
    check();
}
void Ledger::fill(Time t, int shares, Money execution, Role role) {
    const int64_t next = int64_t(q_) + shares;
    require(shares && next >= -limit_ && next <= limit_ && execution > 0, "invalid fill or cap breach");
    advance(t);
    const Money cost =
        addProduct(0, std::abs(int64_t(shares)), role == Role::Maker ? costs_.maker : costs_.taker);
    Money& edge = role == Role::Maker ? makerEdge : (role == Role::Exit ? exitEdge : takerEdge);
    edge = addProduct(edge, shares, mid_ - execution);
    cash_ = narrow(static_cast<__int128_t>(cash_) - static_cast<__int128_t>(shares) * execution - cost);
    fees = narrow(static_cast<__int128_t>(fees) + cost);
    q_ = static_cast<int>(next);
    peak = std::max(peak, std::abs(q_));
    fills.push_back({t, shares, execution, valid_ ? mid_ : 0, role});
    check();
}
std::array<Horizon, 3> markouts(const std::vector<Fill>& fills, const std::vector<Mark>& marks,
                                Time end) {
    std::array<Horizon, 3> out{};
    for (const auto& f : fills) {
        if (f.role != Role::Maker || !f.reference) continue;
        for (size_t i = 0; i < horizons.size(); ++i) {
            if (f.time > end - horizons[i]) continue;
            auto it = std::upper_bound(marks.begin(), marks.end(), f.time + horizons[i],
                                       [](Time t, const Mark& m) { return t < m.time; });
            if (it == marks.begin() || !(--it)->mid) continue;
            auto& h = out[i];
            h.shares += std::abs(f.shares);
            h.gross = addProduct(h.gross, f.shares, it->mid - f.price);
            h.edge = addProduct(h.edge, f.shares, f.reference - f.price);
        }
    }
    return out;
}
} // namespace mm
