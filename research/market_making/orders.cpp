#include "orders.h"

namespace mm {
Session::Session(BookBackend backend, Delays delays, int q, int limit, Money initialMid, Fees costs)
    : delays_(delays), venue(backend), ledger(q, limit, initialMid, costs) {
    require(delays.feed >= 0 && delays.entry >= 0 && delays.edit >= 0 && delays.report >= 0,
            "negative delay");
    view_.inventory = q;
    venue.onFill = [this](Trade f) {
        if (f.maker >= firstOwn) fill(f);
    };
}
void Session::check() const {
    for (int s : {buy, sell}) {
        auto i = index(s);
        // Each side has one slot. While an edit is pending the whole prior
        // quantity stays reserved until execution reports or the ack release it.
        require(int64_t(s) * view_.inventory + view_.quotes[i].remaining <= ledger.limit(),
                "client exposure");
        require(int64_t(s) * ledger.position() + venue.leaves(live_[i].id) <= ledger.limit(),
                "exchange exposure");
    }
}
void Session::report(std::function<void()> apply) {
    const auto sequence = ++nextReport_;
    clock.after(delays_.report, Phase::Report, [this, sequence, apply = std::move(apply)] {
        if (sequence <= received_) return;
        require(sequence == received_ + 1, "out of order report");
        received_ = sequence;
        apply();
        check();
    });
}
void Session::opened(int s, int id, int qty) {
    live_[index(s)] = {id, clock.now(), false, stats.admissions.size()};
    stats.admissions.push_back({s, clock.now(), view_.market, {}});
    stats.accepted += qty;
    if (gapStart_[index(s)] >= 0) {
        stats.gap = clock.now() - gapStart_[index(s)];
        gapStart_[index(s)] = -1;
    }
    check();
}
void Session::retire(int s) {
    auto& l = live_[index(s)];
    require(l.id != 0, "retiring absent quote");
    stats.uptime += clock.now() - l.since;
    if (!l.filled) ++stats.canceledBeforeFill;
    l = {};
}
void Session::seed(int s, Price px, int qty) {
    auto& quote = view_.quotes[index(s)];
    require(clock.now() == 0 && !quote.id && !quote.pending && !closing_ && qty > 0 &&
                int64_t(s) * view_.inventory + qty <= ledger.limit(),
            "invalid starting quote");
    int id = venue.freshId();
    require(venue.post(id, s, px, qty), "crossing starting quote");
    quote = {id, qty, px, 0};
    opened(s, id, qty);
}
void Session::publish(bool initial) {
    require(!initial || clock.now() == 0, "only seed snapshots bypass latency");
    auto b = venue.external();
    auto t = clock.now();
    if (marks.empty() || b.mid() != marks.back().mid) {
        marks.push_back({t, b.mid()});
        ledger.mark(t, b.mid());
    }
    // The feed represents the public FIFO book only. An order's rank is
    // usable by the client only after its ID is confirmed.
    std::array<Rank, 2> ranks{venue.rank(active(buy)), venue.rank(active(sell))};
    auto deliver = [this, b, ranks] {
        view_.market = b;
        view_.queues = ranks;
    };
    if (initial)
        deliver();
    else
        clock.after(delays_.feed, Phase::Feed, deliver);
}
void Session::fill(Trade f) {
    const int s = f.maker == active(buy) ? buy : sell;
    auto& l = live_[index(s)];
    require(l.id == f.maker, "untracked own fill");
    ledger.fill(clock.now(), s * f.qty, f.price * cent, Role::Maker);
    if (!l.filled) {
        stats.admissions[l.admission].firstFill = ledger.fills.size() - 1;
        stats.waits.push_back(clock.now() - l.since);
        l.filled = true;
    }
    if (stats.firstFill < 0) stats.firstFill = clock.now();
    stats.filled += f.qty;
    if (view_.quotes[index(s)].pending && view_.quotes[index(s)].id == f.maker) stats.late += f.qty;
    if (!venue.leaves(f.maker)) retire(s);
    report([this, s, f] {
        auto& q = view_.quotes[index(s)];
        require(q.id == f.maker && q.remaining >= f.qty, "unmatched fill report");
        view_.inventory += s * f.qty;
        q.remaining -= f.qty;
        if (!q.remaining && !q.pending) q = {};
    });
    check();
}
bool Session::submit(int s, Price px, int qty) {
    auto& q = view_.quotes[index(s)];
    if (closing_ || q.pending || q.id || qty <= 0 || qty > 100000 || px < lowPrice || px > highPrice ||
        int64_t(s) * view_.inventory + qty > ledger.limit())
        return false;
    const int token = ++nextRequest_;
    q = {0, qty, px, token};
    ++stats.requests;
    check();
    clock.after(delays_.entry, Phase::Arrival, [this, s, px, qty, token] {
        int id = venue.freshId();
        const bool ok =
            int64_t(s) * ledger.position() + qty <= ledger.limit() && venue.post(id, s, px, qty);
        if (ok)
            opened(s, id, qty);
        else
            ++stats.rejected;
        report([this, s, px, qty, token, id, ok] {
            auto& quote = view_.quotes[index(s)];
            if (quote.pending != token) return;
            quote = ok ? Quote{id, qty, px, 0} : Quote{};
            if (closing_) closeSide(s);
        });
        publish();
    });
    return true;
}
bool Session::edit(int s, Action action, int target, Price replacement) {
    auto& q = view_.quotes[index(s)];
    if ((closing_ && action != Action::Pull) || action == Action::Unchanged || q.pending || !q.id ||
        target < 0 || target > q.remaining)
        return false;
    if (replacement && (action != Action::Rejoin || replacement < lowPrice || replacement > highPrice))
        return false;
    if (!target) action = Action::Pull;
    const int id = q.id, token = ++nextRequest_;
    q.pending = token;
    ++stats.requests;
    clock.after(delays_.edit, Phase::Arrival, [this, s, id, token, action, target, replacement] {
        arriveEdit(s, id, token, action, target, replacement);
    });
    return true;
}
void Session::arriveEdit(int s, int id, int token, Action action, int target, Price replacement) {
    const int live = venue.leaves(id);
    const int desired = std::min(live, target);
    const Price px = live ? venue.orders().at(id).price : 0;
    int successor = 0;
    if (!live)
        ++stats.stale;
    else {
        require(id == active(s), "stale edit generation");
        if (action != Action::Pull) {
            stats.clamped += target > live;
            stats.cuts += desired < live;
        }
        if (action == Action::Keep) {
            venue.reduce(id, desired);
            successor = id;
        } else {
            require(venue.cancel(id), "cancel lost live quote");
            retire(s);
            if (action == Action::Reset) {
                successor = venue.freshId();
                require(venue.post(successor, s, px, desired), "reset failed");
                opened(s, successor, desired);
            } else if (action == Action::Rejoin)
                gapStart_[index(s)] = clock.now();
        }
    }
    report([this, s, id, token, px, desired, successor, action, replacement] {
        auto& q = view_.quotes[index(s)];
        if (q.id != id || q.pending != token) return;
        q = successor ? Quote{successor, desired, px, 0} : Quote{};
        if (closing_)
            closeSide(s);
        else if (action == Action::Rejoin && desired) {
            if (!submit(s, replacement ? replacement : px, desired)) ++stats.rejected;
        }
    });
    publish();
}
void Session::closeSide(int s) {
    auto& q = view_.quotes[index(s)];
    if (q.id && !q.pending) require(edit(s, Action::Pull, 0), "failed to close quote");
}
void Session::close() {
    closing_ = true;
    for (int s : {buy, sell})
        closeSide(s);
}
void Session::settle() {
    require(!settled_ && closing_ && view_.inventory == ledger.position() && received_ == nextReport_,
            "exit before reports");
    for (int s : {buy, sell}) {
        auto& q = view_.quotes[index(s)];
        require(!q.pending && !q.id && !active(s), "exit before drain");
    }
    settled_ = true;
    venue.liquidate(ledger, clock.now());
}
} // namespace mm
