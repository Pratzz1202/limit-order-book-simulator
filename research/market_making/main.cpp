#include "build_revision.h"
#include "flow.h"
#include <charconv>
#include <iostream>
#include <string_view>

namespace {
using namespace mm;

int number(std::string_view arg, int lo, int hi) {
    int n = 0;
    auto [end, error] = std::from_chars(arg.data(), arg.data() + arg.size(), n);
    if (error != std::errc() || end != arg.data() + arg.size() || n < lo || n > hi)
        throw std::invalid_argument("invalid integer: " + std::string(arg));
    return n;
}
void header() {
    std::cout
        << "seed,regime,side,ahead,inventory,arm,cash,position,equity,exit_shares,maker_edge,exit_edge,"
           "mtm,fees,drawdown,"
           "peak,inventory_ns,absolute_ns,square_ns,cap_ns,high_ns,invalid_ns,accepted,filled,late,"
           "requests,rejected,stale,cuts,clamped,canceled_unfilled,uptime_ns,gap_ns,first_fill_ns,"
           "wait1_ns,wait2_ns,missing,crossed,gap_takers";
    for (auto h : horizons)
        std::cout << ",shares_" << h / second << ",gross_" << h / second << ",edge_" << h / second;
    std::cout << "\n";
}
void row(int seed, int regime, int side, int ahead, int inventory, int arm, const Result& result) {
    auto& l = result.ledger;
    auto& s = result.stats;
    auto wait = [&](size_t i) { return i < s.waits.size() ? s.waits[i] : -1; };
    std::cout << seed << ',' << std::array{"calm", "volatile", "up", "down"}[regime] << ',' << side
              << ',' << ahead << ',' << inventory << ',' << "KZRPU"[arm] << ',' << l.cash() << ','
              << l.position() << ',' << l.equity() << ','
              << (inventory + s.filled - std::abs(l.position())) << ',' << l.makerEdge << ','
              << l.exitEdge << ',' << l.mtm << ',' << l.fees << ',' << l.drawdown << ',' << l.peak << ','
              << l.inventoryNs << ',' << l.absoluteNs << ',' << l.squareNs << ',' << l.capNs << ','
              << l.highNs << ',' << l.invalidNs << ',' << s.accepted << ',' << s.filled << ',' << s.late
              << ',' << s.requests << ',' << s.rejected << ',' << s.stale << ',' << s.cuts << ','
              << s.clamped << ',' << s.canceledBeforeFill << ',' << s.uptime << ',' << s.gap << ','
              << s.firstFill << ',' << wait(0) << ',' << wait(1) << ',' << result.missing << ','
              << result.crossed << ',' << result.gapTakers;
    for (auto& m : result.horizons)
        std::cout << ',' << m.shares << ',' << m.gross << ',' << m.edge;
    std::cout << "\n";
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--version") {
            std::cout << ORDERBOOK_BUILD_GIT_SHA << " " << __VERSION__ << "\n";
            return 0;
        }
        if (argc != 13)
            throw std::invalid_argument(
                "usage: market_making_study BACKEND MODE FIRST COUNT FEED_US ENTRY_US EDIT_US REPORT_US "
                "MAKER_COST TAKER_COST ADVERSE PRIMARY_ONLY");
        std::string_view backendName = argv[1], mode = argv[2];
        require(backendName == "map" || backendName == "flat" || backendName == "ladder",
                "unknown backend");
        auto backend = backendName == "map"
                           ? BookBackend::MAP
                           : (backendName == "flat" ? BookBackend::FLAT : BookBackend::LADDER);
        require(mode == "fixed" || mode == "interactive", "unknown mode");
        int first = number(argv[3], 0, 1000000), count = number(argv[4], 1, 100000);
        auto us = [](const char* s) { return Time(number(s, 0, 10000)) * 1000; };
        Delays d{us(argv[5]), us(argv[6]), us(argv[7]), us(argv[8])};
        Fees fees{number(argv[9], -10000, 10000), number(argv[10], -10000, 10000)};
        bool adverse = number(argv[11], 0, 1), primary = number(argv[12], 0, 1);
        std::ios::sync_with_stdio(false);
        header();
        for (int seed = first; seed < first + count; ++seed) {
            for (int r = 0; r < (primary ? 1 : 4); ++r)
                for (int side : {buy, sell}) {
                    auto flow =
                        shocks(static_cast<unsigned>(seed), static_cast<Regime>(r), side, adverse);
                    for (int ahead : {0, 40}) {
                        if (primary && ahead) continue;
                        Tape tape;
                        if (mode == "fixed") tape = fixedTape(flow, side, ahead);
                        for (int q : {0, 40, 80}) {
                            if (primary && q != 40) continue;
                            for (int a = 0; a < 5; ++a)
                                row(seed, r, side, ahead, q, a,
                                    episode(backend, d, fees, mode == "fixed" ? tape : flow, side, ahead,
                                            q, static_cast<Action>(a)));
                        }
                    }
                }
        }
        std::cout.flush();
        require(std::cout.good(), "trial output failed");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
