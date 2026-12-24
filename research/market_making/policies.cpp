#include "policies.h"
#include <cmath>

namespace mm {
Prices reservation(double mid, int inventory, double variance, double seconds, double gamma, double k) {
    require(variance >= 0 && seconds >= 0 && gamma >= 0 && k > 0, "invalid reservation inputs");
    const double risk = gamma * variance * std::min(30., seconds);
    return {mid - (inventory / 20.) * risk,
            risk / 2 + (gamma == 0 ? 1 / k : std::log1p(gamma / k) / gamma)};
}

void Volatility::sample(Money mid) {
    if (previous_ && mid) {
        const double move = double(mid - previous_) / cent;
        sum_ -= changes_[next_];
        changes_[next_] = move * move;
        sum_ += changes_[next_];
        next_ = (next_ + 1) % changes_.size();
        if (valid_ < changes_.size()) ++valid_;
    } else {
        // Never bridge a gap with a multi-second return.
        valid_ = next_ = 0;
        changes_.fill(0);
        sum_ = 0;
    }
    previous_ = mid;
}
std::optional<double> Volatility::variance() const {
    if (valid_ != changes_.size()) return {};
    return sum_ / changes_.size();
}

Decision Strategy::decide(const View& v, int side, Time remaining, std::optional<double> variance,
                          bool randomBlock) {
    const size_t i = side == buy ? 0 : 1;
    const auto& q = v.quotes[i];
    const auto& book = v.market;
    const int exposure = side * v.inventory;
    if (exposure >= 40) reduced_[i] = true;
    if (exposure <= 20) reduced_[i] = false;

    const bool valid = book.mid() && book.bidQty > 0 && book.askQty > 0;
    const bool model = policy_ == Policy::S3 || policy_ == Policy::Improve;
    const bool filter = policy_ == Policy::S5 || policy_ == Policy::Filter;
    if (valid && filter) {
        const int64_t imbalance = side * (int64_t(book.bidQty) - book.askQty);
        const int64_t total = int64_t(book.bidQty) + book.askQty;
        if (3 * imbalance <= -total) blocked_[i] = true;
        if (6 * imbalance > -total) blocked_[i] = false;
    }
    Decision d;
    d.withheld = (filter && blocked_[i]) || (policy_ == Policy::Random && randomBlock);
    if (policy_ == Policy::Background) return d;
    Price price = side == buy ? book.bid : book.ask;
    if (valid && !d.withheld && (!model || variance.has_value())) {
        const bool linear = policy_ != Policy::S1 && !model;
        d.target = std::min(100 - exposure, 20 - (linear ? std::max(exposure, 0) / 5 : 0));
        if (overlay_ && reduced_[i]) d.target = std::min(d.target, 5);
        if (model) {
            const auto p = reservation(double(book.mid()) / cent, v.inventory, *variance,
                                       double(remaining) / second);
            const double raw = p.reservation - side * p.halfSpread;
            const double tick = side == buy ? std::floor(raw) : std::ceil(raw);
            d.rounded = tick != raw;
            const Price bound =
                policy_ == Policy::Improve ? (side == buy ? book.ask - 1 : book.bid + 1) : price;
            const double clipped =
                side == buy ? std::min(tick, double(bound)) : std::max(tick, double(bound));
            d.clipped = clipped != tick;
            require(clipped >= lowPrice && clipped <= highPrice, "model price outside ladder");
            price = static_cast<Price>(clipped);
        }
    }

    if (q.pending) return d;
    if (!d.target) {
        if (q.id) d.order = {Command::Pull};
    } else if (!q.id) {
        d.order = {Command::Post, price, d.target};
    } else if (price != q.price) {
        d.order = {Command::Reprice, price, std::min(q.remaining, d.target)};
    } else if (d.target < q.remaining) {
        const auto& rank = v.queues[i];
        d.unknown = rank.id != q.id;
        const bool aware = policy_ == Policy::S4 || policy_ == Policy::S5 || policy_ == Policy::Random;
        const bool keep = policy_ == Policy::AlwaysKeep ||
                          (aware && !d.unknown && rank.ahead <= rank.behind && exposure < 60);
        d.order = {keep                       ? Command::Keep
                   : policy_ == Policy::Reset ? Command::Reset
                                              : Command::Rejoin,
                   price, d.target};
    }
    return d;
}

void execute(Session& x, int side, Instruction order) {
    bool ok = false;
    switch (order.command) {
    case Command::Idle:
        return;
    case Command::Post:
        ok = x.submit(side, order.price, order.qty);
        break;
    case Command::Pull:
        ok = x.edit(side, Action::Pull, 0);
        break;
    case Command::Reprice:
        ok = x.edit(side, Action::Rejoin, order.qty, order.price);
        break;
    case Command::Keep:
        ok = x.edit(side, Action::Keep, order.qty);
        break;
    case Command::Reset:
        ok = x.edit(side, Action::Reset, order.qty);
        break;
    case Command::Rejoin:
        ok = x.edit(side, Action::Rejoin, order.qty);
        break;
    }
    require(ok, "strategy issued an inadmissible instruction");
}
} // namespace mm
