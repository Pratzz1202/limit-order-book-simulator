#include "domain/orderbook.h"
#include "domain/price_format.h" // toTicks
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__APPLE__) && defined(__clang__)
#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>

// Task counters cover the whole benchmark loop, including its clock reads.
static rusage_info_v4 counters() {
    rusage_info_v4 value{};
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t*>(&value)) != 0)
        return {};
    return value;
}
#endif

struct Args {
    size_t events = 1000000;
    size_t warmup = 100000;
    size_t maxActive = 200000;
    int64_t tickScale = 100;
    std::string backend = "map";
    double priceMin = 99.0;
    double priceMax = 101.0;
    int maxQty = 100;
    double cancelPct = 0.20;
    double modifyPct = 0.10;
    double aggressivePct = 0.20;
    double ladderMin = 0.0;
    double ladderMax = 0.0;
    bool ladderMinSet = false;
    bool ladderMaxSet = false;
    size_t orderPoolBytes = 0;
    size_t orderPoolOrders = 0;
    unsigned int seed = 42;
};

static void usage(const char* prog) {
    std::cerr << "Usage: " << prog << " [--events N] [--warmup N] [--max-active N] [--tick-scale N]\n"
              << "  [--backend map|flat|ladder] [--price-min PX] [--price-max PX]\n"
              << "  [--ladder-min PX] [--ladder-max PX] [--order-pool-mb N] [--order-pool-orders N]\n"
              << "  [--max-qty N] [--cancel-pct X] [--modify-pct X] [--aggressive-pct X]\n"
              << "  [--seed N]\n";
}

template <class T> static T number(const std::string& value) {
    T result{};
    auto end = value.data() + value.size();
    auto parsed = std::from_chars(value.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        throw std::invalid_argument("invalid number: " + value);
    return result;
}

static Args parseArgs(int argc, char* argv[]) {
    Args a;
    auto next_is_value = [&](int i) { return (i + 1 < argc) && argv[i + 1][0] != '-'; };

    for (int i = 1; i < argc; ++i) {
        std::string s(argv[i]);
        std::string key = s, val;
        auto eq = s.find('=');
        if (eq != std::string::npos) {
            key = s.substr(0, eq);
            val = s.substr(eq + 1);
        } else if (next_is_value(i)) {
            val = argv[++i];
        }

        auto need = [&](const char* k) {
            if (val.empty()) {
                std::cerr << "Missing value for " << k << "\n";
                std::exit(2);
            }
        };

        if (key == "--events") {
            need("--events");
            a.events = number<size_t>(val);
        } else if (key == "--warmup") {
            need("--warmup");
            a.warmup = number<size_t>(val);
        } else if (key == "--max-active") {
            need("--max-active");
            a.maxActive = number<size_t>(val);
        } else if (key == "--tick-scale") {
            need("--tick-scale");
            a.tickScale = number<int64_t>(val);
        } else if (key == "--backend") {
            need("--backend");
            a.backend = val;
        } else if (key == "--price-min") {
            need("--price-min");
            a.priceMin = number<double>(val);
        } else if (key == "--price-max") {
            need("--price-max");
            a.priceMax = number<double>(val);
        } else if (key == "--ladder-min") {
            need("--ladder-min");
            a.ladderMin = number<double>(val);
            a.ladderMinSet = true;
        } else if (key == "--ladder-max") {
            need("--ladder-max");
            a.ladderMax = number<double>(val);
            a.ladderMaxSet = true;
        } else if (key == "--order-pool-mb") {
            need("--order-pool-mb");
            double mb = number<double>(val);
            if (!std::isfinite(mb) || mb < 0.0 || mb >= static_cast<double>(SIZE_MAX) / 1048576.0) {
                std::cerr << "--order-pool-mb must be >= 0\n";
                std::exit(2);
            }
            a.orderPoolBytes = static_cast<size_t>(mb * 1024.0 * 1024.0);
        } else if (key == "--order-pool-orders") {
            need("--order-pool-orders");
            a.orderPoolOrders = number<size_t>(val);
        } else if (key == "--max-qty") {
            need("--max-qty");
            a.maxQty = number<int>(val);
        } else if (key == "--cancel-pct") {
            need("--cancel-pct");
            a.cancelPct = number<double>(val);
        } else if (key == "--modify-pct") {
            need("--modify-pct");
            a.modifyPct = number<double>(val);
        } else if (key == "--aggressive-pct") {
            need("--aggressive-pct");
            a.aggressivePct = number<double>(val);
        } else if (key == "--seed") {
            need("--seed");
            a.seed = number<unsigned int>(val);
        } else if (key == "-h" || key == "--help") {
            usage(argv[0]);
            std::exit(0);
        } else {
            std::cerr << "Unknown option: " << key << "\n";
            usage(argv[0]);
            std::exit(2);
        }
    }

    if (!a.events || a.events >= INT32_MAX || a.warmup >= INT32_MAX - a.events || a.tickScale <= 0 ||
        a.maxQty < 1 || !a.maxActive || !std::isfinite(a.priceMin) || !std::isfinite(a.priceMax) ||
        a.priceMin <= 0 || a.aggressivePct > 1.0 ||
        !std::isfinite(a.aggressivePct + a.cancelPct + a.modifyPct)) {
        throw std::invalid_argument("invalid benchmark settings");
    }
    if (a.priceMax < a.priceMin) {
        std::cerr << "Invalid price range: max < min\n";
        std::exit(2);
    }
    if (a.cancelPct < 0.0 || a.modifyPct < 0.0 || a.aggressivePct < 0.0) {
        std::cerr << "Percentages must be >= 0\n";
        std::exit(2);
    }
    if (a.cancelPct + a.modifyPct > 1.0) {
        std::cerr << "cancel+modify pct must be <= 1.0\n";
        std::exit(2);
    }
    return a;
}

int main(int argc, char* argv[]) try {
    Args args = parseArgs(argc, argv);

    BookBackend backend = BookBackend::MAP;
    if (args.backend == "map")
        backend = BookBackend::MAP;
    else if (args.backend == "flat")
        backend = BookBackend::FLAT;
    else if (args.backend == "ladder")
        backend = BookBackend::LADDER;
    else {
        std::cerr << "Invalid backend: " << args.backend << "\n";
        return 2;
    }

    auto toTicks = [&](double px) { return ::toTicks(px, args.tickScale); };

    Price ladderMinTicks = 0;
    Price ladderMaxTicks = 0;
    if (backend == BookBackend::LADDER) {
        double minPx = args.ladderMinSet ? args.ladderMin : args.priceMin;
        double maxPx = args.ladderMaxSet ? args.ladderMax : args.priceMax;
        ladderMinTicks = toTicks(minPx);
        ladderMaxTicks = toTicks(maxPx);
        if (ladderMaxTicks < ladderMinTicks) {
            std::cerr << "Invalid ladder range\n";
            return 2;
        }
    }

    OrderBook book(args.tickScale, backend, ladderMinTicks, ladderMaxTicks, args.orderPoolBytes,
                   args.orderPoolOrders);

    std::mt19937 rng(args.seed);
    std::uniform_real_distribution<double> priceDist(args.priceMin, args.priceMax);
    std::uniform_int_distribution<int> qtyDist(1, std::max(1, args.maxQty));
    std::uniform_real_distribution<double> prob(0.0, 1.0);
    std::uniform_int_distribution<int> sideDist(0, 1);

    // Generate random operations outside the timed loop.
    enum class OpKind : uint8_t { ADD, CANCEL, MODIFY };
    struct Op {
        OpKind kind{OpKind::ADD};
        Price pxTicks{0};
        int qty{0};
        OrderSide side{OrderSide::BUY};
        bool aggressive{false};
        double slot{0.0}; // fraction into the active list, for cancel/modify
    };

    const size_t totalOps = args.warmup + args.events;
    std::vector<Op> ops;
    ops.reserve(totalOps);
    for (size_t i = 0; i < totalOps; ++i) {
        Op op;
        const double r = prob(rng);
        if (r < args.cancelPct)
            op.kind = OpKind::CANCEL;
        else if (r < args.cancelPct + args.modifyPct)
            op.kind = OpKind::MODIFY;
        else
            op.kind = OpKind::ADD;
        op.pxTicks = toTicks(priceDist(rng));
        op.qty = qtyDist(rng);
        op.side = (sideDist(rng) == 0) ? OrderSide::BUY : OrderSide::SELL;
        op.aggressive = prob(rng) < args.aggressivePct;
        op.slot = prob(rng);
        ops.push_back(op);
    }

    std::vector<int> activeIds;
    activeIds.reserve(std::min(args.maxActive, totalOps));
    int nextId = 1;

    std::vector<uint64_t> samples;
    samples.reserve(args.events);

    auto applyOp = [&](const Op& op, bool timed) {
        // Filled makers may still be in the candidate list. Discard them before
        // timing so a fast UNKNOWN_ID rejection never counts as a modification.
        size_t idx = 0;
        if (op.kind != OpKind::ADD) {
            while (!activeIds.empty()) {
                idx = static_cast<size_t>(op.slot * static_cast<double>(activeIds.size())) %
                      activeIds.size();
                if (book.hasOrder(activeIds[idx])) break;
                activeIds[idx] = activeIds.back();
                activeIds.pop_back();
            }
        }
        auto t0 = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};

        if (op.kind == OpKind::CANCEL && !activeIds.empty()) {
            if (!book.cancelOrder(activeIds[idx]).ok()) throw std::logic_error("cancel rejected");
            activeIds[idx] = activeIds.back();
            activeIds.pop_back();
        } else if (op.kind == OpKind::MODIFY && !activeIds.empty()) {
            if (!book.modifyOrder(activeIds[idx], op.pxTicks, op.qty).ok())
                throw std::logic_error("modify rejected");
        } else {
            Price pxTicks = op.pxTicks;
            if (op.aggressive) {
                double bestPx = 0.0;
                int64_t bestQty = 0;
                if (op.side == OrderSide::BUY) {
                    if (book.bestAsk(bestPx, bestQty)) pxTicks = toTicks(bestPx);
                } else {
                    if (book.bestBid(bestPx, bestQty)) pxTicks = toTicks(bestPx);
                }
            }
            Order o(nextId++, "", op.side, OrderType::LIMIT, TimeInForce::GTC, pxTicks, op.qty);
            auto res = book.addOrder(o);
            if (!res.ok()) throw std::logic_error("add rejected");
            if (book.hasOrder(o.id)) activeIds.push_back(o.id);
        }

        if (timed) {
            auto t1 = std::chrono::steady_clock::now();
            samples.push_back(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()));
        }

        // Trim outside the timed span so eviction cost is not attributed to the
        // operation that happened to overflow the cap.
        while (book.orderCount() > args.maxActive) {
            book.cancelOrder(activeIds.back(), "");
            activeIds.pop_back();
        }
    };

    for (size_t i = 0; i < args.warmup; ++i)
        applyOp(ops[i], /*timed=*/false);

    const auto statsBeforeTimed = book.stats();
#if defined(__APPLE__) && defined(__clang__)
    const auto before = counters();
#endif
    auto t0 = std::chrono::steady_clock::now();
    for (size_t i = args.warmup; i < totalOps; ++i)
        applyOp(ops[i], /*timed=*/true);
    auto t1 = std::chrono::steady_clock::now();

#if defined(__APPLE__) && defined(__clang__)
    const auto after = counters();
    if (before.ri_cycles && before.ri_instructions && after.ri_cycles > before.ri_cycles &&
        after.ri_instructions > before.ri_instructions)
        std::cout << "[bench] instructions=" << (after.ri_instructions - before.ri_instructions)
                  << " cycles=" << (after.ri_cycles - before.ri_cycles) << '\n';
#endif
    std::string invariant;
    if (!book.checkInvariants(&invariant)) throw std::logic_error(invariant);
    const double secs = std::chrono::duration<double>(t1 - t0).count();
    const double opsPerSec = secs > 0 ? static_cast<double>(args.events) / secs : 0.0;
    const double nsPerOp = secs > 0 ? (secs * 1e9) / static_cast<double>(args.events) : 0.0;

    auto pct = [&](double q) -> uint64_t {
        if (samples.empty()) return 0;
        size_t i = static_cast<size_t>(q * static_cast<double>(samples.size() - 1));
        return samples[i];
    };
    std::sort(samples.begin(), samples.end());

    // Overhead of the two clock reads that bracket each sample.
    std::vector<long long> probe;
    probe.reserve(4096);
    for (int i = 0; i < 4096; ++i) {
        auto a = std::chrono::steady_clock::now();
        auto b = std::chrono::steady_clock::now();
        probe.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
    }
    std::sort(probe.begin(), probe.end());

    double bid = 0, ask = 0;
    int64_t bq = 0, aq = 0;
    bool hasTop = book.bestBidAsk(bid, bq, ask, aq);

    std::cout << "[bench] backend=" << args.backend << " events=" << args.events
              << " warmup=" << args.warmup << " maxActive=" << args.maxActive << " seed=" << args.seed
              << "\n";
    std::cout << "[bench] elapsed=" << secs << "s ops/s=" << opsPerSec << " ns/op=" << nsPerOp << "\n";
    std::cout << "[bench] per-op ns: p50=" << pct(0.50) << " p95=" << pct(0.95) << " p99=" << pct(0.99)
              << " p999=" << pct(0.999) << " max=" << (samples.empty() ? 0u : samples.back()) << "\n";
    std::cout << "[bench] timer overhead ns (p50)=" << probe[probe.size() / 2] << "\n";
    // Warm-up activity is excluded so the reported counts describe the measured
    // window only.
    std::cout << "[bench] trades=" << (book.stats().trades - statsBeforeTimed.trades)
              << " fills=" << (book.stats().fills - statsBeforeTimed.fills)
              << " activeOrders=" << book.orderCount() << "\n";
    if (hasTop) {
        std::cout << "[bench] bestBid=" << bid << " (" << bq << ") bestAsk=" << ask << " (" << aq
                  << ") spread=" << book.spread() << "\n";
    } else {
        std::cout << "[bench] no top-of-book\n";
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "benchmark failed: " << error.what() << "\n";
    return 2;
}
