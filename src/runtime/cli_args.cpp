#include "runtime/cli_args.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

Args parseArgs(int argc, char* argv[]) {
    Args a;
    auto usage = [&](std::ostream& os) {
        os << "Usage: " << argv[0]
           << " <input_file> [options]\n"
              "\n"
              "Output (pass '-' to disable an output):\n"
              "  --trades-csv PATH        --quotes-csv PATH\n"
              "  --events-csv PATH        --latency-csv PATH\n"
              "  --quotes-all             emit a quote on every event, not only on TOB change\n"
              "  --quotes-depth N         append levels 2..N to quotes.csv\n"
              "  --keep-trades            retain trades in memory\n"
              "  --snapshot-every N       --snap-dir DIR\n"
              "  --run-meta PATH          JSON run metadata ('-' to disable)\n"
              "  --progress-every N       --check-invariants-every N\n"
              "\n"
              "Book and pricing:\n"
              "  --backend map|flat|ladder    (default map)\n"
              "  --tick-scale N               ticks per $1.00 (default 100)\n"
              "  --session-end HH:MM:SS       (default 16:00:00)\n"
              "  --ladder-min PX              --ladder-max PX\n"
              "  --ladder-auto                derive the range by pre-scanning the input\n"
              "  --ladder-pad PX              --ladder-pad-ticks N\n"
              "  --order-pool-mb N            --order-pool-bytes N   --order-pool-orders N\n"
              "\n"
              "Risk:\n"
              "  --max-qty N                  --max-notional X\n"
              "  --price-band-pct X           fraction, e.g. 0.1 = +/-10%\n"
              "  --self-trade-prevention\n"
              "  --max-otr X                  --max-otr-owner X      --otr-min-trades N\n"
              "\n"
              "Threading (work is sharded by symbol; see README for the implications):\n"
              "  --threads N                  --io-mode single|sharded\n"
              "  --queue-capacity N           --queue-policy block|drop|throttle\n"
              "  --queue-backoff-us N\n"
              "  --pin-cpu LIST               --pin-mode compact|spread   --pin-quiet\n"
              "  --numa-node N                (Linux + libnuma only)\n"
              "  --async-io                   --async-io-capacity N\n"
              "\n"
              "Options accept either '--flag value' or '--flag=value'.\n";
    };

    for (int i = 1; i < argc; ++i) {
        const std::string a1(argv[i]);
        if (a1 == "-h" || a1 == "--help") {
            usage(std::cout);
            std::exit(0);
        }
    }
    if (argc < 2) {
        usage(std::cerr);
        std::exit(1);
    }
    if (argv[1][0] == '-') {
        std::cerr << "First argument must be <input_file>, got option: " << argv[1] << "\n";
        usage(std::cerr);
        std::exit(2);
    }
    a.inputFile = argv[1];

    auto next_is_value = [&](int i) {
        return (i + 1 < argc) && (argv[i + 1][0] != '-' || std::string(argv[i + 1]) == "-");
    };

    for (int i = 2; i < argc; ++i) {
        std::string s(argv[i]);
        std::string key = s, val;

        auto eq = s.find('=');
        if (eq != std::string::npos) {
            key = s.substr(0, eq);
            val = s.substr(eq + 1);
        } else {
            key = s;
            if (key == "--self-trade-prevention" || key == "--keep-trades" || key == "--quotes-all" ||
                key == "--ladder-auto" || key == "--async-io" || key == "--pin-quiet") {
                // flags, no value
            } else if (next_is_value(i)) {
                val = argv[++i];
            }
        }

        auto need = [&](const char* k) -> const std::string& {
            if (val.empty()) {
                std::cerr << "Missing value for " << k << "\n";
                std::exit(2);
            }
            return val;
        };
        auto normalizePath = [&](std::string& path) {
            if (path == "-" || path == "none" || path == "NONE") path.clear();
        };

        // Reject trailing characters in numeric options.
        auto bad = [&](const char* k) {
            std::cerr << "Invalid value for " << k << ": " << val << "\n";
            std::exit(2);
        };
        auto asU64 = [&](const char* k) -> uint64_t {
            const std::string& v = need(k);
            if (v.find_first_not_of("0123456789") != std::string::npos) bad(k);
            try {
                size_t p = 0;
                uint64_t r = std::stoull(v, &p);
                if (p == v.size()) return r;
            } catch (...) {
            }
            bad(k);
            return 0;
        };
        auto asI64 = [&](const char* k) -> int64_t {
            const std::string& v = need(k);
            try {
                size_t p = 0;
                int64_t r = std::stoll(v, &p);
                if (p == v.size()) return r;
            } catch (...) {
            }
            bad(k);
            return 0;
        };
        auto asDouble = [&](const char* k) -> double {
            const std::string& v = need(k);
            try {
                size_t p = 0;
                double r = std::stod(v, &p);
                if (p == v.size() && std::isfinite(r)) return r;
            } catch (...) {
            }
            bad(k);
            return 0.0;
        };
        auto asSize = [&](const char* k) -> size_t { return static_cast<size_t>(asU64(k)); };
        auto asPositiveDouble = [&](const char* k) -> double {
            double d = asDouble(k);
            if (d < 0.0) {
                std::cerr << k << " must be >= 0\n";
                std::exit(2);
            }
            return d;
        };
        auto asPositiveI64 = [&](const char* k) -> int64_t {
            int64_t v = asI64(k);
            if (v < 0) {
                std::cerr << k << " must be >= 0\n";
                std::exit(2);
            }
            return v;
        };
        auto asPath = [&](const char* k) -> std::string {
            std::string p = need(k);
            normalizePath(p);
            return p;
        };

        if (key == "--snapshot-every")
            a.snapshotEvery = asSize(key.c_str());
        else if (key == "--snap-dir")
            a.snapshotDir = need(key.c_str());
        else if (key == "--trades-csv")
            a.tradesCsv = asPath(key.c_str());
        else if (key == "--quotes-csv")
            a.quotesCsv = asPath(key.c_str());
        else if (key == "--latency-csv")
            a.latencyCsv = asPath(key.c_str());
        else if (key == "--events-csv")
            a.eventsCsv = asPath(key.c_str());
        else if (key == "--session-end")
            a.sessionEnd = need(key.c_str());
        else if (key == "--backend")
            a.backend = need(key.c_str());
        else if (key == "--pin-cpu")
            a.pinCpuList = need(key.c_str());
        else if (key == "--pin-mode") {
            a.pinMode = need(key.c_str());
            a.pinModeSet = true;
        } else if (key == "--io-mode") {
            a.ioMode = need(key.c_str());
            a.ioModeSet = true;
        } else if (key == "--queue-policy")
            a.queuePolicy = need(key.c_str());
        else if (key == "--run-meta") {
            a.runMeta = need(key.c_str());
            normalizePath(a.runMeta);
        } else if (key == "--tick-scale") {
            a.tickScale = asI64(key.c_str());
            if (a.tickScale <= 0) {
                std::cerr << "--tick-scale must be > 0\n";
                std::exit(2);
            }
        } else if (key == "--quotes-depth") {
            a.quotesDepth = asSize(key.c_str());
            if (a.quotesDepth < 1) {
                std::cerr << "--quotes-depth must be >= 1\n";
                std::exit(2);
            }
        } else if (key == "--ladder-min") {
            a.ladderMin = asDouble(key.c_str());
            a.ladderMinSet = true;
        } else if (key == "--ladder-max") {
            a.ladderMax = asDouble(key.c_str());
            a.ladderMaxSet = true;
        } else if (key == "--ladder-auto")
            a.ladderAuto = true;
        else if (key == "--ladder-pad") {
            a.ladderPad = asPositiveDouble(key.c_str());
            a.ladderPadSet = true;
        } else if (key == "--ladder-pad-ticks") {
            a.ladderPadTicks = asPositiveI64(key.c_str());
            a.ladderPadTicksSet = true;
        } else if (key == "--order-pool-mb") {
            double mb = asPositiveDouble(key.c_str());
            if (mb >= static_cast<double>(SIZE_MAX) / 1048576.0) bad(key.c_str());
            a.orderPoolBytes = static_cast<size_t>(mb * 1024.0 * 1024.0);
        } else if (key == "--order-pool-bytes")
            a.orderPoolBytes = asSize(key.c_str());
        else if (key == "--order-pool-orders")
            a.orderPoolOrders = asSize(key.c_str());
        else if (key == "--async-io")
            a.asyncIo = true;
        else if (key == "--async-io-capacity")
            a.asyncIoCapacity = asSize(key.c_str());
        else if (key == "--max-qty") {
            int64_t v = asPositiveI64(key.c_str());
            if (v > INT32_MAX) {
                std::cerr << "--max-qty too large\n";
                std::exit(2);
            }
            a.maxQty = static_cast<int>(v);
        } else if (key == "--max-notional")
            a.maxNotional = asPositiveDouble(key.c_str());
        else if (key == "--price-band-pct")
            a.priceBandPct = asPositiveDouble(key.c_str());
        else if (key == "--max-otr")
            a.maxOtr = asPositiveDouble(key.c_str());
        else if (key == "--max-otr-owner")
            a.maxOtrOwner = asPositiveDouble(key.c_str());
        else if (key == "--otr-min-trades")
            a.otrMinTrades = asU64(key.c_str());
        else if (key == "--self-trade-prevention")
            a.selfTradePrevention = true;
        else if (key == "--keep-trades")
            a.keepTrades = true;
        else if (key == "--quotes-all")
            a.quotesAll = true;
        else if (key == "--pin-quiet")
            a.pinQuiet = true;
        else if (key == "--check-invariants-every")
            a.checkInvariantsEvery = asSize(key.c_str());
        else if (key == "--progress-every")
            a.progressEvery = asSize(key.c_str());
        else if (key == "--threads") {
            a.threads = asSize(key.c_str());
            if (a.threads < 1) {
                std::cerr << "--threads must be >= 1\n";
                std::exit(2);
            }
        } else if (key == "--numa-node") {
            int64_t v = asPositiveI64(key.c_str());
            if (v > INT32_MAX) bad(key.c_str());
            a.numaNode = static_cast<int>(v);
        } else if (key == "--queue-capacity") {
            a.queueCapacity = asSize(key.c_str());
            if (a.queueCapacity < 2) {
                std::cerr << "--queue-capacity must be >= 2\n";
                std::exit(2);
            }
        } else if (key == "--queue-backoff-us") {
            int64_t v = asPositiveI64(key.c_str());
            if (v > INT32_MAX) {
                std::cerr << "--queue-backoff-us too large\n";
                std::exit(2);
            }
            a.queueBackoffUs = static_cast<int>(v);
        } else {
            std::cerr << "Unknown option: " << s << "\n";
            std::cerr << "Run with --help for the full list.\n";
            std::exit(2);
        }
    }
    if (a.tickScale > INT64_MAX / 2) throw std::invalid_argument("tick scale too large");
    if (a.threads > 1 && (a.maxOtr > 0 || a.maxOtrOwner > 0))
        throw std::invalid_argument(
            "order-to-trade limits require a single global event order, use --threads 1");
    return a;
}
