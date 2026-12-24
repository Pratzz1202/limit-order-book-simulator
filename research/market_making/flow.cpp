#include "flow.h"
#include <cmath>
#include <random>

namespace mm {
namespace {
// Independent clocks and marks prevent a policy or channel switch from
// advancing any other stream. Use the same random marks for mirrored sides.
double unit(std::mt19937_64& r) {
    return (static_cast<double>(r() >> 12) + 0.5) * 0x1p-52;
}
template <typename Fn>
void poisson(Tape& events, unsigned seed, unsigned stream, double rate, Time until, Fn make) {
    std::mt19937_64 times((uint64_t(seed) << 32) + stream);
    std::mt19937_64 marks((uint64_t(seed) << 32) + stream + 100);
    Time t = 0;
    for (;;) {
        t += 1 + static_cast<Time>(-std::log(unit(times)) * second / rate);
        if (t > until) break;
        events.push_back(make(t, marks));
    }
}
} // namespace
Tape shocks(unsigned seed, Regime regime, int side, bool adverse, Time until) {
    Tape events;
    double rate = regime == Regime::Calm ? 1 : (regime == Regime::Volatile ? 8 : 3);
    double drift = regime == Regime::Up ? 0.10 : (regime == Regime::Down ? -0.10 : 0);
    poisson(events, seed, 1, rate, until, [&](Time t, auto& r) {
        int sign = side * (unit(r) < 0.5 + side * drift ? buy : sell);
        bool informed = unit(r) < 0.5;
        return Event{t, Kind::Jump, sign, adverse && informed ? 20 : 0};
    });
    poisson(events, seed, 2, 20, until, [&](Time t, auto& r) {
        int sign = side * (unit(r) < 0.5 ? buy : sell);
        double u = unit(r);
        return Event{t, Kind::Take, sign, u < 0.4 ? 5 : u < 0.75 ? 20 : u < 0.95 ? 50 : 100};
    });
    poisson(events, seed, 3, 30, until,
            [](Time t, auto& r) { return Event{t, Kind::Pick, 0, 0, 0, 0, r()}; });
    for (Time t = 20'000'000; t <= until; t += 20'000'000)
        events.push_back({t, Kind::Refresh});
    std::stable_sort(events.begin(), events.end(), [](auto& a, auto& b) { return a.t < b.t; });
    return events;
}
void Flow::seed(Session* session, int ahead) {
    const Price px = side == buy ? 10000 : 10001;
    auto add = [&](int s, Price p, int n) {
        for (; n > 0; n -= 20)
            require(venue.post(++next, s, p, std::min(20, n)), "seed rejected");
    };
    add(side, px, ahead);
    if (session) session->seed(side, px, 20);
    add(side, px, 40);
    add(-side, px + side, 100);
    for (int i = 1; i <= 5; ++i) {
        add(side, px - i * side, 100);
        add(-side, px + (i + 1) * side, 100);
    }
    if (session) session->publish(true);
}
void Flow::refresh(Time t) {
    // External orders retain their original IDs until traded or canceled.
    // Never remove the experimental quote during a background refresh.
    for (auto it = venue.orders().begin(); it != venue.orders().end() && it->first < firstOwn;) {
        auto [id, o] = *it++;
        Price distance = o.sign == buy ? fairBid - o.price : o.price - (fairBid + 1);
        if (distance < 0 || distance >= 5) apply({t, Kind::Cancel, 0, 0, 0, id});
    }
    for (int s : {side, -side}) {
        for (int i = 0; i < 5; ++i) {
            Price px = s == buy ? fairBid - i : fairBid + 1 + i;
            for (int n = 100 - venue.depth(s, px); n > 0; n -= 20)
                apply({t, Kind::Add, s, std::min(20, n), px, ++next});
        }
    }
}
void Flow::apply(const Event& e) {
    switch (e.kind) {
    case Kind::Refresh: {
        const auto start = record ? record->size() : 0;
        refresh(e.t);
        // A refresh is one external event. Intermediate cancellations and
        // additions must not create extra marks or drawdowns in fixed replay.
        if (record)
            for (auto i = start; i + 1 < record->size(); ++i)
                (*record)[i].publish = false;
        return;
    }
    case Kind::Jump:
        fairBid += e.sign;
        if (e.qty) apply({e.t, Kind::Take, e.sign, e.qty});
        return;
    case Kind::Pick: {
        size_t count = venue.orders().size();
        for (auto it = venue.orders().rbegin(); it != venue.orders().rend() && it->first >= firstOwn;
             ++it)
            --count;
        if (count) {
            auto it = venue.orders().begin();
            std::advance(it, static_cast<std::ptrdiff_t>(e.choice % count));
            apply({e.t, Kind::Cancel, 0, 0, 0, it->first});
        }
        return;
    }
    case Kind::Add:
        if (!venue.post(e.id, e.sign, e.px, e.qty)) ++crossed;
        break;
    case Kind::Cancel:
        if (!venue.cancel(e.id)) ++missing;
        break;
    case Kind::Take:
        venue.market(e.sign, e.qty);
        break;
    }
    if (record) record->push_back(e);
}
Tape fixedTape(const Tape& events, int side, int ahead) {
    Tape tape;
    Venue baseline(BookBackend::MAP);
    Flow flow{baseline, side};
    flow.seed(nullptr, ahead);
    flow.record = &tape;
    for (auto& e : events)
        flow.apply(e);
    return tape;
}
Result episode(BookBackend backend, Delays delays, Fees fees, const Tape& events, int side, int ahead,
               int inventory, Action action) {
    Session x(backend, delays, side * inventory, 100, 10'000'500, fees);
    Flow flow{x.venue, side};
    flow.seed(&x, ahead);
    int gapTakers = 0;
    auto it = events.begin();
    for (; it != events.end() && it->t <= exitTime; ++it) {
        const Event e = *it;
        x.clock.at(e.t, Phase::External, [&, e] {
            // External events at the cancel timestamp precede it. Those at
            // replacement arrival also precede that arrival.
            if (action == Action::Rejoin && !x.stats.stale && e.t > delays.edit &&
                e.t <= delays.edit + delays.report + delays.entry &&
                (e.kind == Kind::Take || (e.kind == Kind::Jump && e.qty)))
                ++gapTakers;
            flow.apply(e);
            if (e.publish) x.publish();
        });
    }
    x.clock.at(0, Phase::Decision, [&] {
        if (action != Action::Unchanged) require(x.edit(side, action, 10), "missing initial decision");
    });
    x.clock.at(cutoff, Phase::Decision, [&] { x.close(); });
    x.clock.run(exitTime);
    x.settle();
    const int missing = flow.missing, crossed = flow.crossed;
    if (x.stats.filled) {
        // No further trading by the agent. Continue the pre-liquidation
        // exchange, without changing the already closed ledger.
        Time until = 0;
        for (auto& f : x.ledger.fills)
            if (f.role == Role::Maker) until = f.time + horizons.back();
        for (; it != events.end() && it->t <= until; ++it) {
            flow.apply(*it);
            if (!it->publish) continue;
            Money mid = x.venue.external().mid();
            if (mid != x.marks.back().mid) x.marks.push_back({it->t, mid});
        }
    }
    auto values = markouts(x.ledger.fills, x.marks, endTime);
    return {std::move(x.ledger), std::move(x.stats), values, missing, crossed, gapTakers};
}
} // namespace mm
