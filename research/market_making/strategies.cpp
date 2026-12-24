#include "flow.h"
#include "policies.h"
#include <charconv>
#include <iostream>
#include <random>
#include <string>
#include <string_view>

namespace {
using namespace mm;
constexpr Time warmup = 60 * second, step = second / 100, drain = second / 20;
constexpr std::array names{"S1",    "S2",     "S3",     "S4",      "S5",        "keep",
                           "reset", "filter", "random", "improve", "background"};
using Series = std::vector<Instruction>;
using Fields = std::map<std::string, int64_t>;

int number(std::string_view text, int lo, int hi) {
    int n = 0;
    auto [end, err] = std::from_chars(text.data(), text.data() + text.size(), n);
    require(err == std::errc() && end == text.data() + text.size() && n >= lo && n <= hi,
            "bad argument");
    return n;
}
struct Scenario {
    BookBackend backend;
    unsigned seed;
    Time stop;
    bool overlay;
    Delays delays;
    std::array<int, 2> chance;
    bool trace;
};

// Label admissions only after the session ends. A cancel or expiry without
// a first fill is a miss, never a zero-return fill.
void outcomes(Fields& out, const Session& x) {
    struct Group {
        int orders = 0, filled = 0, moves = 0, favorable = 0, driftCount = 0;
        Money drift = 0;
    };
    std::array<Group, 2> groups{};
    auto after = [&](Time t) {
        return std::upper_bound(x.marks.begin(), x.marks.end(), t,
                                [](Time time, const Mark& m) { return time < m.time; });
    };
    for (const auto& a : x.stats.admissions) {
        const auto& b = a.delivered;
        if (!b.mid()) continue;
        auto& g = groups[3LL * a.side * (b.bidQty - b.askQty) <= -(b.bidQty + b.askQty)];
        ++g.orders;
        const auto next = after(a.time);
        if (next != x.marks.begin() && next != x.marks.end() && next->mid && (next - 1)->mid) {
            ++g.moves;
            g.favorable += a.side * (next->mid - (next - 1)->mid) > 0;
        }
        if (!a.firstFill) continue;
        const auto& f = x.ledger.fills.at(*a.firstFill);
        if (f.time > a.time + second) continue;
        ++g.filled;
        const auto later = after(f.time + second);
        if (f.reference && later != x.marks.begin() && (later - 1)->mid) {
            ++g.driftCount;
            g.drift += a.side * ((later - 1)->mid - f.reference);
        }
    }
    for (size_t i = 0; i < 2; ++i) {
        const auto& g = groups[i];
        std::string prefix = i ? "adverse_" : "other_";
        out[prefix + "orders"] = g.orders;
        out[prefix + "moves"] = g.moves;
        out[prefix + "favorable"] = g.favorable;
        out[prefix + "first_fills"] = g.filled;
        out[prefix + "drifts"] = g.driftCount;
        out[prefix + "drift_sum"] = g.drift;
    }
}

struct Counts {
    std::array<int, 2> withheld{};
    int clipped = 0, rounded = 0, unknown = 0, invalid = 0, unready = 0;
    int cuts = 0, keep = 0, reset = 0, rejoin = 0, reprice = 0, posts = 0, pulls = 0;
    int64_t desired = 0, remaining = 0, depth = 0, spread = 0, moves = 0, squareMoves = 0;
    void record(size_t side, const Decision& d, const Quote& q) {
        withheld[side] += d.withheld;
        desired += d.target;
        remaining += q.remaining;
        clipped += d.clipped;
        rounded += d.rounded;
        unknown += d.unknown;
        switch (d.order.command) {
        case Command::Idle:
            break;
        case Command::Post:
            ++posts;
            break;
        case Command::Pull:
            ++pulls;
            break;
        case Command::Reprice:
            ++reprice;
            break;
        case Command::Keep:
            ++keep;
            ++cuts;
            break;
        case Command::Reset:
            ++reset;
            ++cuts;
            break;
        case Command::Rejoin:
            ++rejoin;
            ++cuts;
            break;
        }
    }
};

Fields run(const Scenario& cfg, const Tape& tape, Policy policy, Series& actions) {
    Session x(cfg.backend, cfg.delays, 0, 100, 10'000'500);
    Flow flow{x.venue, buy};
    flow.refresh(0);
    x.publish(true);
    Strategy rule(policy, cfg.overlay);
    Volatility vol;
    std::mt19937_64 random((uint64_t(cfg.seed) << 32) + 700);
    std::array<bool, 2> blocked{};
    Counts counts;
    auto event = tape.begin();
    // Keep only one timer interval in the heap. External events win timestamp ties.
    auto advance = [&](Time t, auto decide) {
        while (event != tape.end() && event->t <= t) {
            const Event e = *event++;
            x.clock.at(e.t, Phase::External, [&, e] {
                flow.apply(e);
                x.publish();
            });
        }
        x.clock.at(t, Phase::Decision, decide);
        x.clock.run(t);
    };
    for (Time t = 0; t < warmup; t += second)
        advance(t, [&] { vol.sample(x.view().market.mid()); });
    const Time exit = cfg.stop + drain;
    const Time end = exit + horizons.back();
    actions.reserve(2 * ((cfg.stop - warmup) / step));
    Money previous = 0;
    Time invalidAtStart = 0;
    for (Time t = warmup; t < cfg.stop; t += step) {
        advance(t, [&] {
            const View v = x.view();
            if (t == warmup) {
                x.ledger.advance(t);
                invalidAtStart = x.ledger.invalidNs;
                flow.crossed = 0;
            }
            const auto& b = v.market;
            if (t % second == 0) vol.sample(b.mid());
            if (!b.mid())
                ++counts.invalid;
            else {
                counts.depth += b.bidQty + b.askQty;
                counts.spread += b.ask - b.bid;
                if (previous && previous != b.mid()) {
                    const auto halfTicks = (b.mid() - previous) / (cent / 2);
                    ++counts.moves;
                    counts.squareMoves += halfTicks * halfTicks;
                }
            }
            previous = b.mid();
            if (!vol.variance()) ++counts.unready;
            for (size_t i = 0; i < 2; ++i) {
                const int s = i == 0 ? buy : sell;
                if (t % (second / 10) == 0) blocked[i] = int(random() % 1000000) < cfg.chance[i];
                const auto d = rule.decide(v, s, cfg.stop - t, vol.variance(), blocked[i]);
                counts.record(i, d, v.quotes[i]);
                actions.push_back(d.order);
                if (cfg.trace)
                    std::cerr << names[static_cast<size_t>(policy)] << ',' << t << ',' << s << ','
                              << v.inventory << ',' << v.quotes[i].remaining << ',' << d.target << ','
                              << int(d.order.command) << ',' << d.order.price << ',' << d.order.qty
                              << ',' << d.withheld << '\n';
                execute(x, s, d.order);
            }
        });
    }
    advance(cfg.stop, [&] { x.close(); });
    advance(exit, [] {});
    x.settle();
    x.venue.verify();
    const auto& l = x.ledger;
    const auto& st = x.stats;
    int sold = 0, bought = 0, liquidated = 0;
    Money cash = 0;
    for (const auto& f : l.fills) {
        if (cfg.trace)
            std::cerr << "fill," << names[static_cast<size_t>(policy)] << ',' << f.time << ','
                      << f.shares << ',' << f.price << ',' << int(f.role) << '\n';
        cash -= int64_t(f.shares) * f.price;
        if (f.role == Role::Exit)
            liquidated += std::abs(f.shares);
        else if (f.shares > 0)
            bought += f.shares;
        else
            sold -= f.shares;
    }
    require(cash - l.fees == l.cash() && bought + sold == st.filled &&
                std::abs(bought - sold) == liquidated + std::abs(l.position()),
            "session accounting");
    Fields out{{"cash", l.cash()},
               {"equity", l.equity()},
               {"position", l.position()},
               {"maker", l.makerEdge},
               {"exit", l.exitEdge},
               {"mtm", l.mtm},
               {"fees", l.fees},
               {"liquidated", liquidated},
               {"bought", bought},
               {"sold", sold},
               {"peak", l.peak},
               {"drawdown", l.drawdown},
               {"q_ns", l.inventoryNs},
               {"abs_ns", l.absoluteNs},
               {"square_ns", l.squareNs},
               {"cap_ns", l.capNs},
               {"high_ns", l.highNs},
               {"invalid_ns", l.invalidNs - invalidAtStart},
               {"filled", st.filled},
               {"accepted", st.accepted},
               {"uptime_ns", st.uptime},
               {"late", st.late},
               {"requests", st.requests},
               {"rejected", st.rejected},
               {"crossed", flow.crossed},
               {"stale", st.stale},
               {"venue_cuts", st.cuts},
               {"clamped", st.clamped},
               {"decisions", int64_t(actions.size())},
               {"withheld_bid", counts.withheld[0]},
               {"withheld_ask", counts.withheld[1]},
               {"desired", counts.desired},
               {"remaining", counts.remaining},
               {"unknown", counts.unknown},
               {"cuts", counts.cuts},
               {"keep", counts.keep},
               {"reset", counts.reset},
               {"rejoin", counts.rejoin},
               {"reprice", counts.reprice},
               {"posts", counts.posts},
               {"pulls", counts.pulls},
               {"clipped", counts.clipped},
               {"rounded", counts.rounded},
               {"invalid", counts.invalid},
               {"unready", counts.unready},
               {"depth", counts.depth},
               {"spread", counts.spread},
               {"moves", counts.moves},
               {"squared_half_ticks", counts.squareMoves}};
    auto waits = st.waits;
    std::sort(waits.begin(), waits.end());
    out["wait_p50_ns"] = waits.empty() ? -1 : waits[(waits.size() - 1) / 2];
    out["wait_p90_ns"] = waits.empty() ? -1 : waits[(waits.size() * 9 - 1) / 10];
    out["unfilled"] = st.canceledBeforeFill;
    for (; event != tape.end() && event->t <= end; ++event) {
        flow.apply(*event);
        auto mid = x.venue.external().mid();
        if (mid != x.marks.back().mid) x.marks.push_back({event->t, mid});
    }
    const auto stats = markouts(l.fills, x.marks, end);
    for (size_t i = 0; i < horizons.size(); ++i) {
        auto h = std::to_string(horizons[i] / second);
        out["shares_" + h] = stats[i].shares;
        out["gross_" + h] = stats[i].gross;
        out["drift_" + h] = stats[i].gross - stats[i].edge;
    }
    outcomes(out, x);
    return out;
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc >= 15, "usage: strategy_study BACKEND REGIME SEED SECONDS OVERLAY ADVERSE FEED_US "
                            "ENTRY_US EDIT_US REPORT_US BID_PPM ASK_PPM TRACE POLICY...");
        const std::string_view backend = argv[1];
        require(backend == "map" || backend == "flat" || backend == "ladder", "bad backend");
        auto us = [&](int i) { return Time(number(argv[i], 0, 10000)) * 1000; };
        Scenario cfg{backend == "map"    ? BookBackend::MAP
                     : backend == "flat" ? BookBackend::FLAT
                                         : BookBackend::LADDER,
                     unsigned(number(argv[3], 0, 1000000)),
                     warmup + number(argv[4], 1, 600) * second,
                     bool(number(argv[5], 0, 1)),
                     {us(7), us(8), us(9), us(10)},
                     {number(argv[11], 0, 1000000), number(argv[12], 0, 1000000)},
                     bool(number(argv[13], 0, 1))};
        auto tape = shocks(cfg.seed, static_cast<Regime>(number(argv[2], 0, 3)), buy,
                           number(argv[6], 0, 1), cfg.stop + drain + horizons.back());
        std::map<std::string, Series> histories;
        for (int i = 14; i < argc; ++i) {
            std::string name = argv[i];
            auto it = std::find(names.begin(), names.end(), name);
            require(it != names.end() && !histories.contains(name), "unknown or repeated policy");
            Series actions;
            auto fields = run(cfg, tape, static_cast<Policy>(it - names.begin()), actions);
            for (const auto& [other, series] : histories) {
                int differences = 0;
                for (size_t k = 0; k < series.size(); ++k)
                    differences += series[k] != actions[k];
                fields["vs_" + other] = differences;
            }
            histories.emplace(name, std::move(actions));
            std::cout << "{\"policy\":\"" << name << "\"";
            for (const auto& [field, value] : fields)
                std::cout << ",\"" << field << "\":" << value;
            std::cout << "}\n";
        }
        std::cout.flush();
        require(std::cout.good(), "output failed");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
