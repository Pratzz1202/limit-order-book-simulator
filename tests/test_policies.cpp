#include "policies.h"
#include <cmath>
#include <iostream>

namespace {
using namespace mm;
constexpr Money mid = 10'000'500;

void inventory() {
    for (int s : {buy, sell}) {
        const size_t i = s == buy ? 0 : 1;
        const Price price = s == buy ? 10000 : 10001;
        View v;
        v.market = {10000, 10001, 100, 100};
        auto& q = v.quotes[i];
        auto& rank = v.queues[i];
        Strategy aware(Policy::S4, true);
        auto decide = [&] { return aware.decide(v, s, second, 1., false); };
        require(decide().order == Instruction{Command::Post, price, 20}, "opening order");
        q = {1, 10, price, 0};
        v.inventory = s * 10;
        require(decide().target == 18 && decide().order == Instruction{}, "automatic top-up");
        v.inventory = s * 40;
        require(decide().order == Instruction{Command::Rejoin, price, 5} && decide().unknown,
                "unknown rank");
        rank = {1, 10, 10};
        require(decide().order.command == Command::Keep, "equal queue");
        rank = {1, 11, 10};
        require(decide().order.command == Command::Rejoin, "inferior queue");
        rank = {2, 0, 20};
        require(decide().unknown && decide().order.command == Command::Rejoin, "old generation");
        rank = {1, 0, 20};
        v.inventory = s * 60;
        require(decide().order.command == Command::Rejoin, "high inventory");
        v.inventory = s * 21;
        require(decide().target == 5, "overlay released too early");
        v.inventory = s * 20;
        require(decide().target == 16, "overlay failed to release");
        v.inventory = s * 40;
        for (auto policy : {Policy::S1, Policy::S2, Policy::S3, Policy::S4, Policy::S5,
                            Policy::AlwaysKeep, Policy::Reset, Policy::Filter, Policy::Random}) {
            auto d = Strategy(policy, true).decide(v, s, second, 0., false);
            require(d.target == 5, "missing shared overlay");
        }
        require(Strategy(Policy::S4, false).decide(v, s, second, 1., false).order == Instruction{},
                "disabled overlay");
        require(Strategy(Policy::Reset, true).decide(v, s, second, 1., false).order.command ==
                    Command::Reset,
                "instant reset control");
        q.pending = 42;
        require(decide().order == Instruction{}, "duplicate request");
        q.pending = 0;
        v.market.ask = 0;
        require(decide().order.command == Command::Pull, "invalid feed");
    }
}

void model() {
    const auto limit = reservation(10000.5, 40, 3, 5, 0);
    require(limit.reservation == 10000.5 && std::abs(limit.halfSpread - 1. / 1.5) < 1e-12,
            "gamma limit");
    const auto a = reservation(10000.5, 40, 2, 45), b = reservation(10000.5, -40, 2, 30);
    require(a.reservation == 9994.5 && a.reservation + b.reservation == 20001 &&
                a.halfSpread == b.halfSpread,
            "reflection or rolling horizon");
    Volatility vol;
    for (int i = 0; i < 60; ++i)
        vol.sample(mid + i * cent);
    require(!vol.variance(), "lookahead volatility");
    vol.sample(mid + 60 * cent);
    require(vol.variance() == 1., "one-second variance");
    vol.sample(mid + 60 * cent);
    require(vol.variance() == 59. / 60., "old return retained");
    vol.sample(0);
    require(!vol.variance(), "gap return");
    View v;
    v.market = {9997, 10004, 100, 100};
    Strategy base(Policy::S3, true), improve(Policy::Improve, true);
    require(base.decide(v, buy, second, {}, false).order.command == Command::Idle,
            "missing model inputs");
    for (int s : {buy, sell}) {
        auto d = base.decide(v, s, second, 0., false);
        require(d.clipped && d.rounded && d.order.price == (s == buy ? 9997 : 10004),
                "passive price cap");
        require(improve.decide(v, s, second, 0., false).order.price == (s == buy ? 9999 : 10002),
                "spread improvement");
    }
}

void filter() {
    Strategy rule(Policy::S5, true);
    View v;
    v.market = {10000, 10001, 50, 100};
    v.quotes[0] = {1, 20, 10000, 0};
    auto bid = [&] { return rule.decide(v, buy, second, 1., false); };
    require(bid().withheld && bid().order.command == Command::Pull, "entry threshold");
    require(!rule.decide(v, sell, second, 1., false).withheld, "wrong side withheld");
    v.market.bidQty = 50;
    v.market.askQty = 70;
    require(bid().withheld, "strict release threshold");
    ++v.market.bidQty;
    require(!bid().withheld, "stuck filter");
    Strategy random(Policy::Random, true);
    require(random.decide(v, buy, second, 1., true).withheld &&
                !random.decide(v, buy, second, 1., false).withheld,
            "withholding control");
}

void replace(BookBackend backend) {
    for (int fill : {0, 15, 20}) {
        Session x(backend, {1, 10, 20, 30}, 0, 100, mid);
        x.seed(buy, 10000, 20);
        x.venue.post(1, buy, 9999, 30);
        x.venue.post(2, sell, 10001, 30);
        x.publish(true);
        const auto id = x.active(buy);
        execute(x, buy, {Command::Reprice, 9999, 10});
        if (fill)
            x.clock.at(20, Phase::External, [&] {
                x.venue.market(sell, fill);
                x.publish();
            });
        x.clock.run(59);
        require(!x.active(buy), "reprice skipped acknowledgement or entry latency");
        x.clock.run(60);
        require(x.venue.leaves(x.active(buy)) == std::min(10, 20 - fill) && !x.venue.leaves(id),
                "reprice grew or resurrected leaves");
        if (fill < 20) require(x.venue.rank(x.active(buy)).ahead == 30, "wrong price or rank");
        x.clock.run(90);
        require(x.view().inventory == fill, "stale confirmation");
        x.close();
        x.clock.run(150);
        x.settle();
        require(!x.ledger.position(), "reprice exit");
    }
}

// Alter both the book and the fill path after a boundary, with future
// events already queued. Every earlier timer must produce the same action.
std::vector<Instruction> prefix(bool change) {
    Session x(BookBackend::MAP, {5, 2, 2, 9}, 0, 100, mid);
    x.venue.post(1, buy, 10000, 100);
    x.venue.post(2, sell, 10001, 100);
    x.publish(true);
    Strategy rule(Policy::S5, true);
    std::vector<Instruction> decisions;
    for (Time t : {10, 20, 30, 40})
        x.clock.at(t, Phase::Decision, [&] {
            auto d = rule.decide(x.view(), buy, second, 1., false);
            decisions.push_back(d.order);
            execute(x, buy, d.order);
        });
    x.clock.at(31, Phase::External, [&] {
        x.venue.market(change ? sell : buy, change ? 110 : 10);
        x.publish();
    });
    x.clock.run(40);
    return decisions;
}
} // namespace
int main() {
    try {
        inventory();
        model();
        filter();
        for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER})
            replace(backend);
        auto a = prefix(false), b = prefix(true);
        require(a.back() != b.back() && std::equal(a.begin(), a.begin() + 3, b.begin()),
                "future leakage");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
