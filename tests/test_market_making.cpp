#include "flow.h"
#include <iostream>
#include <random>

namespace {
using namespace mm;
constexpr Money mid = 10'000'500;

void accounting() {
    Ledger l(0, 20, mid, {-100, 300});
    l.fill(0, 10, 10'000'000, Role::Maker);
    l.mark(second, 10'001'500);
    l.fill(2 * second, -10, 10'002'000, Role::Exit);
    require(l.cash() == 18000 && l.mtm == 10000 && l.makerEdge == 5000 && l.exitEdge == 5000 &&
                l.fees == 2000 && l.squareNs == 200 * second,
            "round trip");
    Ledger shortBook(-10, 10, mid, {});
    shortBook.mark(second, mid + cent);
    shortBook.mark(2 * second, 0);
    shortBook.mark(3 * second, mid);
    require(shortBook.drawdown == 10 * cent && shortBook.equity() == 0 &&
                shortBook.capNs == 3 * second && shortBook.invalidNs == second &&
                shortBook.inventoryNs == -30 * second,
            "risk durations");
    shortBook.fill(3 * second, 10, mid + 500, Role::Taker);
    require(shortBook.takerEdge == -5000 && shortBook.cash() == -8000, "taker accounting");
    auto m = markouts(l.fills, {{0, mid}, {second, mid - cent}, {second, mid + cent}, {2 * second, 0}},
                      9 * second);
    require(m[0].gross == 15000 && m[0].edge == 5000 && !m[1].shares && !m[2].shares,
            "markout horizons");
    bool caught = false;
    try {
        l.fill(2 * second, 21, mid, Role::Maker);
    } catch (const std::logic_error&) {
        caught = true;
    }
    require(caught, "overfill not rejected");
}
void scheduler() {
    Clock c;
    std::vector<int> seen;
    c.at(1, Phase::Decision, [&] {
        seen.push_back(4);
        c.after(0, Phase::Arrival, [&] { seen.push_back(5); });
    });
    c.at(1, Phase::Feed, [&] { seen.push_back(3); });
    c.at(1, Phase::External, [&] { seen.push_back(1); });
    c.at(1, Phase::External, [&] { seen.push_back(2); });
    c.run(1);
    require(seen == std::vector<int>({1, 2, 3, 4, 5}), "unstable causal clock");
}
void refreshMarks(BookBackend backend) {
    // Empty both best queues. Restoring the bid first must not introduce
    // an artificial half-tick mark between the two sides of one refresh.
    const Tape events{{10, Kind::Take, sell, 40}, {20, Kind::Take, buy, 100}, {30, Kind::Refresh}};
    const auto tape = fixedTape(events, buy, 0);
    require(tape.size() > 3 && !tape[2].publish && tape.back().publish, "split refresh");
    const Delays instant{0, 0, 0, 0};
    auto live = episode(backend, instant, {}, events, buy, 0, 40, Action::Pull);
    auto fixed = episode(backend, instant, {}, tape, buy, 0, 40, Action::Pull);
    require(live.ledger.cash() == fixed.ledger.cash() && live.ledger.drawdown == fixed.ledger.drawdown &&
                live.ledger.mtm == fixed.ledger.mtm,
            "refresh changed the reference path");
}
void races(BookBackend b) {
    for (int s : {buy, sell}) {
        Price px = s == buy ? 10000 : 10001;
        Session x(b, {20, 10, 100, 30}, s * 10, 30, mid);
        x.seed(s, px, 20);
        x.venue.post(1, s, px, 20);
        x.venue.post(2, -s, 20001 - px, 40);
        x.publish(true);
        require(x.edit(s, Action::Keep, 10) && !x.submit(s, px, 10), "pending reservation");
        x.clock.at(80, Phase::External, [&] {
            x.venue.market(-s, 15);
            x.publish();
        });
        x.clock.run(100);
        require(x.view().inventory == s * 10 && x.ledger.position() == s * 25 &&
                    x.venue.leaves(x.active(s)) == 5 && x.stats.clamped == 1,
                "partial fill race");
        x.clock.run(130);
        require(x.view().quotes[s == buy ? 0 : 1].remaining == 5, "stale client leaves");
        x.venue.market(-s, 25);
        x.clock.run(160);
        require(x.ledger.position() == s * 30 && !x.submit(s, px, 1) && x.stats.late == 15, "hard cap");
        x.close();
        x.settle();
        require(x.ledger.position() == s * 30, "missing exit depth concealed");

        bool repeated = false;
        try {
            x.settle();
        } catch (const std::logic_error&) {
            repeated = true;
        }
        require(repeated, "reused closeout liquidity");
        Session y(b, {9, 10, 20, 100}, 0, 30, mid);
        y.seed(s, px, 20);
        y.edit(s, Action::Rejoin, 10);
        y.venue.market(-s, 20);
        y.clock.run(200);
        require(!y.active(s) && y.stats.stale == 1 && y.view().inventory == s * 20, "resurrected order");

        Session z(b, {10, 10, 20, 100}, 0, 30, mid);
        require(z.submit(s, px, 20), "new quote");
        z.clock.run(11);
        z.venue.market(-s, 7);
        z.close(); // before new ack, then before fill report
        z.clock.run(300);
        require(z.view().inventory == s * 7 && !z.active(s), "shutdown race");
        z.settle();
    }
    Session y(b, {20, 10, 20, 30}, 0, 30, mid);
    y.venue.post(1, buy, 9999, 20);
    y.venue.post(2, sell, 10001, 20);
    y.publish(true);
    y.submit(buy, 10000, 20);
    y.venue.post(3, sell, 10000, 20);
    y.publish();
    y.clock.run(10);
    require(y.stats.rejected == 1 && y.view().market.ask == 10001, "post-only or lookahead");
    y.clock.run(40);
    require(y.view().market.ask == 10000 && y.submit(buy, 9999, 30), "rejected reservation leak");
    y.close();
    y.clock.run(300);
    y.settle();
}
void latency(BookBackend backend) {
    Session x(backend, {5, 10, 20, 100}, 0, 30, mid);
    x.venue.post(1, buy, 10000, 7);
    x.venue.post(2, sell, 10001, 10);
    x.publish(true);
    require(x.submit(buy, 10000, 20), "admit");
    x.clock.run(20);
    require(!x.view().queues[0].id, "rank before acknowledgement");
    x.clock.run(111);
    require(x.view().queues[0].ahead == 7, "missing seeded rank");
    x.venue.cancel(1);
    x.publish();
    x.clock.run(115);
    require(x.view().queues[0].ahead == 7, "future cancellation");
    x.clock.run(116);
    require(x.view().queues[0].ahead == 0, "missed feed delivery");
    x.edit(buy, Action::Reset, 10);
    x.clock.run(137);
    x.venue.market(sell, 10);
    x.publish();
    x.clock.run(150);
    require(x.view().inventory == 0 && x.ledger.position() == 10, "early private fill");
    x.clock.run(250);
    require(x.view().inventory == 10 && !x.view().quotes[0].id, "reset report ordering");
    x.close();
    x.settle();
}
void priority(BookBackend backend) {
    constexpr Time us = 1000;
    for (int delay : {0, 1, 50, 100, 199, 200, 201, 500}) {
        for (bool peer : {true, false}) {
            for (Action a :
                 {Action::Keep, Action::Reset, Action::Rejoin, Action::Pull, Action::Unchanged}) {
                Session x(backend, {0, 100 * us, 100 * us, 100 * us}, 10, 30, mid);
                x.seed(buy, 10000, 20);
                x.venue.post(1, buy, peer ? 10000 : 9999, 20);
                x.venue.post(2, sell, 10001, 30);
                x.publish(true);
                x.edit(buy, a, 10);
                x.clock.at((100 + delay) * us, Phase::External, [&] {
                    x.venue.market(sell, 10);
                    x.publish();
                });
                x.clock.run(800 * us);
                bool hit = delay == 0 || a == Action::Keep || a == Action::Unchanged ||
                           (!peer && (a == Action::Reset || (a == Action::Rejoin && delay > 200)));
                require(x.ledger.position() == (hit ? 20 : 10), "rank or re-entry gap");
                if (a == Action::Rejoin) require(x.stats.gap == 200 * us, "replacement latency");
                x.venue.verify();
            }
        }
    }
    Session x(backend, {0, 0, 0, 0}, 20, 30, mid);
    x.venue.post(1, buy, 10000, 5);
    x.venue.post(2, buy, 9999, 40);
    x.venue.post(3, sell, 10001, 10);
    x.publish(true);
    x.close();
    x.settle();
    require(x.ledger.position() == 0 && x.ledger.cash() == -31000 && x.ledger.exitEdge == -25000 &&
                x.venue.depth(buy, 10000) == 5,
            "multilevel exit");
}

struct Row {
    int q;
    Money cash;
    Snapshot top;
    std::array<int, 2> remaining;
    bool operator==(const Row&) const = default;
};
struct Trace {
    std::vector<mm::Trade> trades;
    std::vector<Row> states;
    bool operator==(const Trace&) const = default;
};
// Independent signed-flow ledger and exact, ordered cross-backend comparison.
Trace exercise(BookBackend b, unsigned seed) {
    Session x(b, {5, 9, 11, 13}, 0, 100, mid, {-50, 300});
    std::mt19937 rng(seed);
    int q = 0;
    Money cash = 0;
    Trace trace;
    auto onFill = x.venue.onFill;
    x.venue.onFill = [&](mm::Trade f) {
        trace.trades.push_back(f);
        if (f.maker >= firstOwn) {
            int signedQty = (x.active(buy) == f.maker ? 1 : -1) * f.qty;
            q += signedQty;
            cash += 50 * f.qty - f.price * cent * signedQty;
        }
        onFill(f);
    };
    int next = 0;
    for (int i = 0; i < 10000; ++i) {
        x.clock.run(i * 7);
        int s = (rng() % 2) ? buy : sell;
        int qty = 1 + int(rng() % 40);
        Price px = s == buy ? 10000 : 10001;
        switch (rng() % 6) {
        case 0:
            if (x.venue.depth(s, px) < 120) x.venue.post(++next, s, px, qty);
            break;
        case 1:
            x.venue.market(s, qty);
            break;
        case 2:
            x.submit(s, px, qty);
            break;
        case 3:
            x.edit(s, Action::Keep, qty);
            break;
        case 4:
            x.edit(s, Action::Rejoin, qty);
            break;
        default:
            x.edit(s, Action::Pull, 0);
        }
        x.publish();
        require(q == x.ledger.position() && cash == x.ledger.cash() && std::abs(q) <= 100,
                "external ledger");
        trace.states.push_back({q,
                                cash,
                                x.venue.external(),
                                {x.venue.leaves(x.active(buy)), x.venue.leaves(x.active(sell))}});
        if (i % 101 == 0) x.venue.verify();
    }
    x.close();
    x.clock.run(71000);
    x.venue.verify();
    require(x.view().inventory == q && !x.active(buy) && !x.active(sell), "report drain");
    return trace;
}
} // namespace
int main() {
    try {
        accounting();
        scheduler();
        for (auto b : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER}) {
            refreshMarks(b);
            races(b);
            latency(b);
            priority(b);
        }
        for (unsigned seed = 0; seed < 10; ++seed) {
            auto ref = exercise(BookBackend::MAP, seed);
            require(ref == exercise(BookBackend::FLAT, seed) &&
                        ref == exercise(BookBackend::LADDER, seed),
                    "backend divergence");
        }
        std::cout << "300000 randomized actions plus accounting, exposure and race fixtures passed\n";
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
