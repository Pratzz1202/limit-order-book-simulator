#include "app/engine.h"
#include "runtime/cli_args.h"
#include "runtime/run_meta.h"
#include "runtime/sharded_runner.h"

#include "io/buffered_writer.h"
#include "io/csv_schema.h"
#include "runtime/thread_utils.h"

#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

static bool detectLadderRanges(std::istream& in, int64_t tickScale, const std::string& defaultSymbol,
                               std::unordered_map<std::string, std::pair<Price, Price>>& outRanges,
                               Price& outMin, Price& outMax) {
    EventParser parser(tickScale);
    uint64_t seq = 0;
    Price minPx = std::numeric_limits<Price>::max();
    Price maxPx = std::numeric_limits<Price>::min();
    bool found = false;
    std::string line;
    while (std::getline(in, line)) {
        auto res = parser.parseLine(line, ++seq, defaultSymbol);
        if (!res.ok) continue;
        const auto& ev = res.event;
        auto update = [&](const std::string& symbol, Price px) {
            minPx = std::min(minPx, px);
            maxPx = std::max(maxPx, px);
            auto it = outRanges.find(symbol);
            if (it == outRanges.end()) {
                outRanges.emplace(symbol, std::make_pair(px, px));
            } else {
                it->second.first = std::min(it->second.first, px);
                it->second.second = std::max(it->second.second, px);
            }
            found = true;
        };
        if (ev.type == EventType::ADD) {
            if (ev.order.type == OrderType::LIMIT && ev.order.priceTicks > 0) {
                update(ev.symbol, ev.order.priceTicks);
            }
        } else if (ev.type == EventType::MODIFY) {
            if (ev.newPriceTicks > 0) {
                update(ev.symbol, ev.newPriceTicks);
            }
        }
    }
    if (!found) return false;
    outMin = minPx;
    outMax = maxPx;
    return true;
}

static Price clampMinPrice(Price px) {
    return (px < 1) ? 1 : px;
}

static Price safeAddPrice(Price px, Price delta) {
    if (delta <= 0) return px;
    if (px > std::numeric_limits<Price>::max() - delta) {
        return std::numeric_limits<Price>::max();
    }
    return px + delta;
}

static void applyPadding(Price& minPx, Price& maxPx, Price pad) {
    if (pad <= 0) {
        minPx = clampMinPrice(minPx);
        return;
    }
    if (minPx > pad)
        minPx = minPx - pad;
    else
        minPx = 1;
    maxPx = safeAddPrice(maxPx, pad);
    if (maxPx < minPx) maxPx = minPx;
}

namespace {
// Everything below main's try block. Construction failures -- an unusable ladder
// range is the realistic one -- throw, and the runtime layer is the only layer
// allowed to turn that into an exit code. Without this the process aborted with
// a raw `libc++abi: terminating due to uncaught exception`, burying an error
// message that was already precise and actionable.
int run(int argc, char* argv[]);
} // namespace

int main(int argc, char* argv[]) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 2;
    } catch (...) {
        std::cerr << "error: unknown failure\n";
        return 2;
    }
}

namespace {
int run(int argc, char* argv[]) {
    auto args = parseArgs(argc, argv);

    EngineConfig cfg;
    cfg.tickScale = args.tickScale;
    cfg.sessionEnd = args.sessionEnd;
    cfg.defaultSymbol = "DEFAULT";
    cfg.invariantCheckEvery = args.checkInvariantsEvery;
    cfg.quotesDepth = args.quotesDepth;
    if (args.backend == "map")
        cfg.backend = BookBackend::MAP;
    else if (args.backend == "flat")
        cfg.backend = BookBackend::FLAT;
    else if (args.backend == "ladder")
        cfg.backend = BookBackend::LADDER;
    else {
        std::cerr << "Invalid --backend: " << args.backend << " (expected map|flat|ladder)\n";
        return 2;
    }
    cfg.orderPoolBytes = args.orderPoolBytes;
    cfg.orderPoolOrders = args.orderPoolOrders;
    cfg.asyncTradesQuotes = args.asyncIo;
    cfg.asyncIoCapacity = args.asyncIoCapacity;
    if (cfg.orderPoolBytes > 0 && cfg.orderPoolOrders > 0) {
        std::cerr << "[pool] both --order-pool-bytes and --order-pool-orders set; using orders\n";
    }

    std::ifstream fin(args.inputFile);
    if (!fin) {
        std::cerr << "Failed to open input: " << args.inputFile << "\n";
        return 1;
    }

    if (cfg.backend == BookBackend::LADDER) {
        Price padTicks = 0;
        if (args.ladderPadTicksSet && args.ladderPadSet) {
            std::cerr << "[ladder] both --ladder-pad and --ladder-pad-ticks provided; using ticks\n";
        }
        if (args.ladderPadTicksSet) {
            padTicks = static_cast<Price>(args.ladderPadTicks);
        } else if (args.ladderPadSet) {
            padTicks = toTicks(args.ladderPad, cfg.tickScale);
        }

        bool useAuto = args.ladderAuto;
        if ((args.ladderMinSet || args.ladderMaxSet) && args.ladderAuto) {
            std::cerr << "[ladder] both auto-range and manual min/max provided; using manual range\n";
            useAuto = false;
        }
        if (useAuto) {
            Price minPx = 0;
            Price maxPx = 0;
            std::unordered_map<std::string, std::pair<Price, Price>> ranges;
            if (!detectLadderRanges(fin, cfg.tickScale, cfg.defaultSymbol, ranges, minPx, maxPx)) {
                std::cerr << "Auto-range failed: no limit prices detected in input\n";
                return 2;
            }
            applyPadding(minPx, maxPx, padTicks);
            for (auto& [sym, r] : ranges) {
                applyPadding(r.first, r.second, padTicks);
            }
            cfg.ladderMinTicks = minPx;
            cfg.ladderMaxTicks = maxPx;
            cfg.ladderRanges = std::move(ranges);
            fin.clear();
            fin.seekg(0);
        } else {
            if (!args.ladderMinSet || !args.ladderMaxSet) {
                std::cerr
                    << "Ladder backend requires --ladder-min and --ladder-max (prices in dollars)\n";
                return 2;
            }
            cfg.ladderMinTicks = toTicks(args.ladderMin, cfg.tickScale);
            cfg.ladderMaxTicks = toTicks(args.ladderMax, cfg.tickScale);
            applyPadding(cfg.ladderMinTicks, cfg.ladderMaxTicks, padTicks);
            if (cfg.ladderMaxTicks < cfg.ladderMinTicks) {
                std::cerr << "Invalid ladder range: max < min\n";
                return 2;
            }
        }
    }

    RiskConfig risk;
    risk.maxQty = args.maxQty;
    risk.maxNotional = args.maxNotional;
    risk.priceBandPct = args.priceBandPct;
    risk.selfTradePrevention = args.selfTradePrevention;
    risk.maxOtr = args.maxOtr;
    risk.maxOtrOwner = args.maxOtrOwner;
    risk.minTradesForOtr = args.otrMinTrades;

    bool pinCpus = false;
    std::vector<int> cpuList;
    if (!args.pinCpuList.empty()) {
        std::string err;
        cpuList = parseCpuList(args.pinCpuList, &err);
        if (cpuList.empty()) {
            std::cerr << "Invalid --pin-cpu list: " << err << "\n";
            return 2;
        }
        pinCpus = true;
    } else if (args.pinModeSet) {
        bool spread = false;
        if (args.pinMode == "compact")
            spread = false;
        else if (args.pinMode == "spread")
            spread = true;
        else {
            std::cerr << "Invalid --pin-mode: " << args.pinMode << " (expected compact|spread)\n";
            return 2;
        }
        cpuList = defaultCpuList(args.threads, spread);
        pinCpus = !cpuList.empty();
    }

    if (pinCpus && cpuList.size() < args.threads) {
        std::cerr << "--pin-cpu list has fewer entries than --threads\n";
        return 2;
    }

    // Measured once, before any work, and recorded alongside the percentiles.
    const long long timerOverheadNs = measureTimerOverheadNs();

    if (args.threads > 1) {
        bool ioSharded = false;
        if (args.ioModeSet) {
            if (args.ioMode == "sharded")
                ioSharded = true;
            else if (args.ioMode == "single")
                ioSharded = false;
            else {
                std::cerr << "Invalid --io-mode: " << args.ioMode << " (expected single|sharded)\n";
                return 2;
            }
        } else {
            // Default to sharded I/O for multi-thread performance.
            ioSharded = true;
        }
        RunSummary summary;
        std::string startIso = isoTimeNow();
        summary.timerOverheadNs = timerOverheadNs;
        int rc = runSharded(fin, args, cfg, risk, cpuList, pinCpus, args.numaNode, ioSharded, &summary);
        summary.timerOverheadNs = timerOverheadNs;
        std::string endIso = isoTimeNow();
        writeRunMeta(args, cfg, risk, summary, args.inputFile, startIso, endIso);
        return rc;
    }

    if (pinCpus && !cpuList.empty()) {
        std::string err;
        if (!pinThreadToCpu(cpuList[0], &err)) {
            if (!args.pinQuiet) {
                std::cerr << "[pin] affinity not applied (" << err << "). Continuing without pinning.\n";
                std::cerr << "[pin] tip: use --pin-quiet to silence this message.\n";
            }
        }
    }
    if (args.numaNode >= 0) {
        std::string err;
        if (!setNumaNode(args.numaNode, &err)) {
            std::cerr << "[numa] main: " << err << "\n";
        }
    }

    MatchingEngine engine(cfg, risk);
    if (!args.tradesCsv.empty()) engine.setTradesCsvPath(args.tradesCsv);
    if (!args.quotesCsv.empty()) engine.setQuotesCsvPath(args.quotesCsv);
    if (!args.eventsCsv.empty()) engine.setEventsCsvPath(args.eventsCsv);
    if (args.snapshotEvery > 0) engine.setSnapshotCadence(args.snapshotEvery, args.snapshotDir);
    engine.setKeepTrades(args.keepTrades);
    engine.setQuoteOnEveryEvent(args.quotesAll);

    BufferedCsvWriter latencyCsv;
    if (!args.latencyCsv.empty()) {
        latencyCsv.open(args.latencyCsv, csv_schema::kLatency);
    }

    std::string line;
    uint64_t seq = 0;
    auto start = std::chrono::steady_clock::now();
    std::string startIso = isoTimeNow();

    // Parse outside the timed region so latency.csv means the same thing here
    // as it does in sharded mode: engine service time for one event.
    EventParser parser(cfg.tickScale);
    while (std::getline(fin, line)) {
        ++seq;
        auto parsed = parser.parseLine(line, seq, cfg.defaultSymbol);
        if (!parsed.ok) {
            engine.recordParseReject(seq, parsed.reason);
            continue;
        }
        auto t0 = LatencyClock::now();
        (void)engine.processEvent(parsed.event);
        auto t1 = LatencyClock::now();
        long long ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
        if (latencyCsv.isOpen()) {
            latencyCsv.writeLine(std::to_string(seq) + "," + std::to_string(ns));
        }
        if (args.progressEvery > 0 && (seq % args.progressEvery) == 0) {
            reportProgress(seq, start);
        }
    }
    if (args.progressEvery > 0) {
        reportProgress(seq, start);
    }
    std::string endIso = isoTimeNow();
    RunSummary summary;
    summary.totalEvents = seq;
    summary.parseRejects = engine.stats().parseRejects;
    summary.stats = engine.stats();
    summary.wallSeconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    summary.timerOverheadNs = timerOverheadNs;
    summary.busyShards = 1; // single-threaded: one shard by definition
    summary.distinctSymbols = engine.symbolCount();
    writeRunMeta(args, cfg, risk, summary, args.inputFile, startIso, endIso);

    if (auto* book = engine.findBook(cfg.defaultSymbol)) {
        double bid, ask;
        int64_t bq, aq;
        if (book->bestBidAsk(bid, bq, ask, aq)) {
            std::cout << "Final BestBid " << bid << " (" << bq << "), BestAsk " << ask << " (" << aq
                      << ")\n";
            std::cout << "Spread " << book->spread() << " Mid " << book->midPrice() << "\n";
        } else {
            std::cout << "No full top-of-book at end.\n";
        }
    }
    return 0;
}
} // namespace
