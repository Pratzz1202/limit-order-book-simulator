#ifndef CLI_ARGS_H
#define CLI_ARGS_H

#include <cstdint>
#include <string>

struct Args {
    std::string inputFile;
    std::string tradesCsv = "data/trades.csv";
    std::string quotesCsv = "data/quotes.csv";
    std::string latencyCsv = "data/latency.csv";
    std::string eventsCsv = "data/events.csv";
    std::string snapshotDir = "data/snapshots";
    size_t snapshotEvery = 0;
    int64_t tickScale = 100; // ticks per $1.00 (default: cents)
    std::string sessionEnd = "16:00:00";
    std::string backend = "map";
    size_t quotesDepth = 1;
    double ladderMin = 0.0;
    double ladderMax = 0.0;
    bool ladderMinSet = false;
    bool ladderMaxSet = false;
    bool ladderAuto = false;
    double ladderPad = 0.0;
    bool ladderPadSet = false;
    int64_t ladderPadTicks = 0;
    bool ladderPadTicksSet = false;
    size_t orderPoolBytes = 0;
    size_t orderPoolOrders = 0;
    bool asyncIo = false;
    size_t asyncIoCapacity = 1 << 16;
    int maxQty = 0;
    double maxNotional = 0.0;
    double priceBandPct = 0.0;
    bool selfTradePrevention = false;
    double maxOtr = 0.0;
    double maxOtrOwner = 0.0;
    uint64_t otrMinTrades = 1;
    bool keepTrades = false;
    bool quotesAll = false;
    size_t checkInvariantsEvery = 0;
    size_t threads = 1;
    std::string pinCpuList;
    std::string pinMode;
    bool pinModeSet = false;
    bool pinQuiet = false;
    std::string ioMode = "single";
    bool ioModeSet = false;
    int numaNode = -1;
    size_t queueCapacity = 1 << 16;
    size_t progressEvery = 0;
    std::string queuePolicy = "block";
    int queueBackoffUs = 50;
    std::string runMeta;
};

// Parses argv, or exits with a diagnostic. --help prints usage and exits 0.
Args parseArgs(int argc, char* argv[]);

#endif // CLI_ARGS_H
