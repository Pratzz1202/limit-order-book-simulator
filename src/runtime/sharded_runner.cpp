#include "runtime/sharded_runner.h"

#include "io/async_writer.h"
#include "io/buffered_writer.h"
#include "io/thread_safe_writer.h"
#include "runtime/spsc_queue.h"
#include "runtime/thread_utils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

std::string addSuffixPath(const std::string& path, const std::string& suffix) {
    if (path.empty()) return path;
    size_t slash = path.find_last_of("/\\");
    size_t dot = path.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        return path.substr(0, dot) + suffix + path.substr(dot);
    }
    return path + suffix;
}

struct TransparentSymbolHash {
    using is_transparent = void;
    size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
};

static size_t shardForSymbol(std::string_view symbol, size_t shards) {
    if (shards == 0) return 0;
    return std::hash<std::string_view>{}(symbol) % shards;
}

enum class QueuePolicy { BLOCK, DROP, THROTTLE };

// Use a monotonic clock in both execution modes.

// Both runners time processEvent after parsing and queueing.
long long measureTimerOverheadNs() {
    constexpr int kSamples = 4096;
    std::vector<long long> s;
    s.reserve(kSamples);
    for (int i = 0; i < kSamples; ++i) {
        auto a = LatencyClock::now();
        auto b = LatencyClock::now();
        s.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count());
    }
    std::sort(s.begin(), s.end());
    return s[s.size() / 2];
}

void reportProgress(uint64_t count, const std::chrono::steady_clock::time_point& start) {
    auto now = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration<double>(now - start).count();
    double rate = (elapsed > 0.0) ? (static_cast<double>(count) / elapsed) : 0.0;
    std::ios_base::fmtflags flags(std::cerr.flags());
    std::streamsize prec = std::cerr.precision();
    std::cerr << "[progress] events=" << count << " elapsed=" << std::fixed << std::setprecision(2)
              << elapsed << "s"
              << " rate=" << rate << " ev/s\n";
    std::cerr.flags(flags);
    std::cerr.precision(prec);
}

int runSharded(std::istream& fin, const Args& args, const EngineConfig& cfg, const RiskConfig& risk,
               const std::vector<int>& cpuList, bool pinCpus, int numaNode, bool ioSharded,
               RunSummary* summary, std::atomic<bool>* pauseWorkers) {
    QueuePolicy policy = QueuePolicy::BLOCK;
    if (args.queuePolicy == "drop")
        policy = QueuePolicy::DROP;
    else if (args.queuePolicy == "throttle")
        policy = QueuePolicy::THROTTLE;
    else if (args.queuePolicy == "block")
        policy = QueuePolicy::BLOCK;
    else {
        std::cerr << "Invalid --queue-policy: " << args.queuePolicy
                  << " (expected block|drop|throttle)\n";
        return 2;
    }

    // The startup gate is used to force queue overload in a controlled test.
    // With a blocking policy the producer could wait for a paused consumer.
    if (pauseWorkers && policy != QueuePolicy::DROP) {
        std::cerr << "Worker startup gate requires the drop queue policy\n";
        return 2;
    }

    struct Worker {
        size_t id{0};
        std::unique_ptr<MatchingEngine> engine;
        std::unique_ptr<SpscQueue<EngineEvent>> queue;
        std::thread thread;
        std::exception_ptr failure;
        EngineStats stats{};
        std::string latencyPath;
        uint64_t eventsRouted{0}; // written by the producer only
    };

    std::unique_ptr<ThreadSafeCsvWriter> sharedTrades;
    std::unique_ptr<ThreadSafeCsvWriter> sharedQuotes;
    std::unique_ptr<ThreadSafeCsvWriter> sharedEvents;
    std::unique_ptr<ThreadSafeCsvWriter> sharedLatency;
    if (!ioSharded) {
        auto makeSharedWriter = [&](bool async) -> std::unique_ptr<CsvWriter> {
            if (async) return std::make_unique<AsyncCsvWriter>(1 << 20, args.asyncIoCapacity);
            return std::make_unique<BufferedCsvWriter>();
        };
        if (!args.tradesCsv.empty()) {
            sharedTrades = std::make_unique<ThreadSafeCsvWriter>(makeSharedWriter(args.asyncIo));
            sharedTrades->open(args.tradesCsv, csv_schema::kTrades);
        }
        if (!args.quotesCsv.empty()) {
            sharedQuotes = std::make_unique<ThreadSafeCsvWriter>(makeSharedWriter(args.asyncIo));
            sharedQuotes->open(args.quotesCsv, csv_schema::quotes(cfg.quotesDepth));
        }
        if (!args.eventsCsv.empty()) {
            sharedEvents = std::make_unique<ThreadSafeCsvWriter>(std::make_unique<BufferedCsvWriter>());
            sharedEvents->open(args.eventsCsv, csv_schema::kEvents);
        }
        if (!args.latencyCsv.empty()) {
            sharedLatency = std::make_unique<ThreadSafeCsvWriter>(std::make_unique<BufferedCsvWriter>());
            sharedLatency->open(args.latencyCsv, csv_schema::kLatency);
        }
    }

    BufferedCsvWriter parseEventsCsv;
    if (ioSharded && !args.eventsCsv.empty()) {
        parseEventsCsv.open(addSuffixPath(args.eventsCsv, ".parse"), csv_schema::kEvents);
    }

    std::vector<std::unique_ptr<Worker>> workers;
    workers.reserve(args.threads);
    for (size_t i = 0; i < args.threads; ++i) {
        auto w = std::make_unique<Worker>();
        w->id = i;
        w->engine = std::make_unique<MatchingEngine>(cfg, risk);
        w->queue = std::make_unique<SpscQueue<EngineEvent>>(args.queueCapacity);

        if (ioSharded) {
            if (!args.tradesCsv.empty())
                w->engine->setTradesCsvPath(addSuffixPath(args.tradesCsv, ".t" + std::to_string(i)));
            if (!args.quotesCsv.empty())
                w->engine->setQuotesCsvPath(addSuffixPath(args.quotesCsv, ".t" + std::to_string(i)));
            if (!args.eventsCsv.empty())
                w->engine->setEventsCsvPath(addSuffixPath(args.eventsCsv, ".t" + std::to_string(i)));
            if (!args.latencyCsv.empty())
                w->latencyPath = addSuffixPath(args.latencyCsv, ".t" + std::to_string(i));
            if (args.snapshotEvery > 0) {
                std::string snapDir = args.snapshotDir + "/t" + std::to_string(i);
                std::filesystem::create_directories(snapDir);
                w->engine->setSnapshotCadence(args.snapshotEvery, snapDir);
            }
        } else {
            if (sharedTrades) w->engine->setTradesCsvWriter(sharedTrades.get());
            if (sharedQuotes) w->engine->setQuotesCsvWriter(sharedQuotes.get());
            if (sharedEvents) w->engine->setEventsCsvWriter(sharedEvents.get());
            if (args.snapshotEvery > 0)
                w->engine->setSnapshotCadence(args.snapshotEvery, args.snapshotDir);
        }

        w->engine->setKeepTrades(args.keepTrades);
        w->engine->setQuoteOnEveryEvent(args.quotesAll);
        workers.emplace_back(std::move(w));
    }

    // Close before joining, including when thread creation or input parsing fails.
    struct JoinWorkers {
        std::vector<std::unique_ptr<Worker>>& pool;
        void finish() {
            for (auto& w : pool)
                w->queue->close();
            for (auto& w : pool)
                if (w->thread.joinable()) w->thread.join();
        }
        ~JoinWorkers() { finish(); }
    };
    std::atomic<bool> pinWarned{false};
    std::atomic<bool> failed{false};
    JoinWorkers join{workers};
    for (auto& w : workers) {
        w->thread = std::thread([&, wptr = w.get()]() {
            try {
                if (pinCpus && wptr->id < cpuList.size()) {
                    std::string err;
                    if (!pinThreadToCpu(cpuList[wptr->id], &err)) {
                        if (!args.pinQuiet && !pinWarned.exchange(true)) {
                            std::cerr << "[pin] affinity not applied (" << err
                                      << "). Continuing without pinning.\n";
                            std::cerr << "[pin] tip: use --pin-quiet to silence this message.\n";
                        }
                    }
                }
                if (numaNode >= 0) {
                    std::string err;
                    if (!setNumaNode(numaNode, &err)) {
                        std::cerr << "[numa] worker " << wptr->id << ": " << err << "\n";
                    }
                }

                BufferedCsvWriter latencyCsv;
                CsvWriter* latencyWriter = nullptr;
                if (!ioSharded && sharedLatency) {
                    latencyWriter = sharedLatency.get();
                } else if (ioSharded && !wptr->latencyPath.empty()) {
                    latencyCsv.open(wptr->latencyPath, csv_schema::kLatency);
                    latencyWriter = &latencyCsv;
                }

                if (pauseWorkers) {
                    while (pauseWorkers->load(std::memory_order_acquire) && !wptr->queue->closed()) {
                        std::this_thread::yield();
                    }
                }
                EngineEvent ev;
                while (true) {
                    // Read close first. Observing the release synchronizes with all
                    // prior pushes, including a final item arriving during shutdown.
                    const bool closed = wptr->queue->closed();
                    if (wptr->queue->tryPop(ev)) {
                        auto t0 = LatencyClock::now();
                        (void)wptr->engine->processEvent(ev);
                        auto t1 = LatencyClock::now();
                        long long ns =
                            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
                        if (latencyWriter && latencyWriter->isOpen()) {
                            latencyWriter->writeLine(std::to_string(ev.seq) + "," + std::to_string(ns));
                        }
                    } else if (closed) {
                        break;
                    } else {
                        std::this_thread::yield();
                    }
                }
                wptr->stats = wptr->engine->stats();
            } catch (...) {
                wptr->failure = std::current_exception();
                failed.store(true);
            }
        });
    }

    EventParser parser(cfg.tickScale);
    uint64_t seq = 0;
    uint64_t dropped = 0;
    uint64_t throttled = 0;
    std::string line;
    uint64_t parseRejects = 0;
    std::unordered_set<std::string, TransparentSymbolHash, std::equal_to<>> symbolsSeen;
    std::string lastSymbol;
    auto start = std::chrono::steady_clock::now();
    while (!failed.load() && std::getline(fin, line)) {
        auto parsed = parser.parseLine(line, ++seq, cfg.defaultSymbol);
        if (!parsed.ok) {
            if (parsed.reason != RejectReason::NONE) {
                ++parseRejects;
                CsvWriter* writer = nullptr;
                if (sharedEvents)
                    writer = sharedEvents.get();
                else if (parseEventsCsv.isOpen())
                    writer = &parseEventsCsv;
                if (writer && writer->isOpen()) {
                    std::string log = std::to_string(seq) + ",,,PARSE,REJECT," +
                                      std::string(toString(parsed.reason)) + ",,,,,,";
                    writer->writeLine(log);
                }
            }
            continue;
        }
        EngineEvent ev = std::move(parsed.event);
        if (ev.symbol.empty()) ev.symbol = cfg.defaultSymbol;
        if (ev.symbol != lastSymbol) {
            if (!symbolsSeen.contains(std::string_view(ev.symbol))) {
                symbolsSeen.emplace(ev.symbol);
            }
            lastSymbol = ev.symbol;
        }
        size_t idx = shardForSymbol(ev.symbol, args.threads);
        ++workers[idx]->eventsRouted;
        auto& q = *workers[idx]->queue;
        while (true) {
            if (failed.load() || q.tryPush(std::move(ev))) break;
            if (policy == QueuePolicy::DROP) {
                ++dropped;
                CsvWriter* writer = nullptr;
                if (sharedEvents)
                    writer = sharedEvents.get();
                else if (parseEventsCsv.isOpen())
                    writer = &parseEventsCsv;
                if (writer && writer->isOpen()) {
                    int orderId = (ev.type == EventType::ADD) ? ev.order.id : ev.targetId;
                    std::string log = std::to_string(ev.seq) + "," + ev.timestamp + "," + ev.symbol +
                                      ",QUEUE,REJECT,OVERLOAD," + std::to_string(orderId) + ",,,,,";
                    writer->writeLine(log);
                }
                break;
            } else if (policy == QueuePolicy::THROTTLE) {
                ++throttled;
                if (args.queueBackoffUs > 0) {
                    std::this_thread::sleep_for(std::chrono::microseconds(args.queueBackoffUs));
                } else {
                    std::this_thread::yield();
                }
            } else {
                std::this_thread::yield();
            }
        }
        if (args.progressEvery > 0 && (seq % args.progressEvery) == 0) {
            reportProgress(seq, start);
        }
    }
    if (args.progressEvery > 0) {
        reportProgress(seq, start);
    }

    join.finish();
    for (const auto& w : workers)
        if (w->failure) std::rethrow_exception(w->failure);

    // Idle workers and uneven symbol volume limit parallel speedup.
    size_t busyShards = 0;
    for (const auto& w : workers) {
        if (w->eventsRouted > 0) ++busyShards;
    }
    const size_t distinctSymbols = symbolsSeen.size();
    if (busyShards < args.threads) {
        std::cerr << "[shard] warning: " << busyShards << " of " << args.threads
                  << " worker threads received events (" << distinctSymbols << " distinct symbol"
                  << (distinctSymbols == 1 ? "" : "s") << " in input).\n"
                  << "[shard] sharding is by symbol, so throughput is bounded by the busiest"
                     " symbol, not by --threads.\n";
    }
    if (!workers.empty()) {
        uint64_t maxRouted = 0, minRouted = UINT64_MAX;
        for (const auto& w : workers) {
            maxRouted = std::max(maxRouted, w->eventsRouted);
            minRouted = std::min(minRouted, w->eventsRouted);
        }
        if (maxRouted > 0 && maxRouted > minRouted * 2 && args.threads > 1) {
            std::cerr << "[shard] warning: load is uneven across shards (busiest " << maxRouted
                      << " events, quietest " << minRouted
                      << "); wall-clock scaling will be limited by the busiest shard.\n";
        }
    }

    EngineStats total{};
    total.totalEvents = seq;
    total.parseRejects = parseRejects;
    for (auto& w : workers) {
        total.canceledUnfilled += w->stats.canceledUnfilled;
        total.addAck += w->stats.addAck;
        total.addReject += w->stats.addReject;
        total.cancelAck += w->stats.cancelAck;
        total.cancelReject += w->stats.cancelReject;
        total.modifyAck += w->stats.modifyAck;
        total.modifyReject += w->stats.modifyReject;
        total.expiries += w->stats.expiries;
        total.selfTradeRejects += w->stats.selfTradeRejects;
        total.riskRejects += w->stats.riskRejects;
        total.otrOwnerRejects += w->stats.otrOwnerRejects;
    }

    if (dropped > 0 || throttled > 0) {
        std::cerr << "[queue] dropped=" << dropped << " throttled=" << throttled << "\n";
    }

    if (summary) {
        auto end = std::chrono::steady_clock::now();
        summary->totalEvents = seq;
        summary->parseRejects = parseRejects;
        summary->dropped = dropped;
        summary->throttled = throttled;
        summary->stats = total;
        summary->wallSeconds = std::chrono::duration<double>(end - start).count();
        summary->busyShards = busyShards;
        summary->distinctSymbols = distinctSymbols;
    }

    if (args.threads > 0) {
        size_t idx = shardForSymbol(cfg.defaultSymbol, args.threads);
        if (idx < workers.size()) {
            if (auto* book = workers[idx]->engine->findBook(cfg.defaultSymbol)) {
                double bid, ask;
                int64_t bq, aq;
                if (book->bestBidAsk(bid, bq, ask, aq)) {
                    std::cout << "Final BestBid " << bid << " (" << bq << "), BestAsk " << ask << " ("
                              << aq << ")\n";
                    std::cout << "Spread " << book->spread() << " Mid " << book->midPrice() << "\n";
                } else {
                    std::cout << "No full top-of-book at end.\n";
                }
            }
        }
    }
    return 0;
}
