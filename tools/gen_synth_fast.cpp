#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

struct Rng {
    uint64_t s{0x123456789abcdefULL};
    explicit Rng(uint64_t seed) : s(seed ? seed : 0x123456789abcdefULL) {}
    uint64_t next() {
        // xorshift64*
        uint64_t x = s;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        s = x;
        return x * 2685821657736338717ULL;
    }
    uint32_t nextU32() { return static_cast<uint32_t>(next() >> 32); }
    double next01() { return (next() >> 11) * (1.0 / 9007199254740992.0); }
    int uniformInt(int lo, int hi) {
        if (hi <= lo) return lo;
        uint32_t r = nextU32();
        return lo + static_cast<int>(r % (static_cast<uint32_t>(hi - lo + 1)));
    }
};

static int decimalsFromTickScale(int64_t tickScale) {
    int decimals = 0;
    int64_t t = tickScale;
    while (t > 1 && (t % 10) == 0) {
        ++decimals;
        t /= 10;
    }
    if (t != 1) return 6;
    return std::max(0, decimals);
}

static std::vector<std::string> splitCsv(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i <= s.size(); ++i) {
        char c = (i < s.size()) ? s[i] : ',';
        if (c == ',') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (out.empty()) out.push_back("DEFAULT");
    return out;
}

static uint64_t parseSizeBytes(const std::string& s) {
    if (s.empty()) return 0;
    auto fail = [&]() -> uint64_t {
        std::cerr << "Invalid size: " << s << " (expected e.g. 100, 64M, 2G)\n";
        std::exit(2);
    };
    char last = s.back();
    uint64_t mult = 1;
    std::string num = s;
    if (last == 'K' || last == 'k') {
        mult = 1024ULL;
        num = s.substr(0, s.size() - 1);
    } else if (last == 'M' || last == 'm') {
        mult = 1024ULL * 1024ULL;
        num = s.substr(0, s.size() - 1);
    } else if (last == 'G' || last == 'g') {
        mult = 1024ULL * 1024ULL * 1024ULL;
        num = s.substr(0, s.size() - 1);
    } else if (last == 'T' || last == 't') {
        mult = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
        num = s.substr(0, s.size() - 1);
    }
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return fail();
    try {
        size_t pos = 0;
        uint64_t v = std::stoull(num, &pos);
        if (pos != num.size()) return fail();
        if (mult != 0 && v > std::numeric_limits<uint64_t>::max() / mult) return fail();
        return v * mult;
    } catch (...) {
        return fail();
    }
}

static std::string chunkPath(const std::string& base, uint64_t idx) {
    size_t slash = base.find_last_of("/\\");
    size_t dot = base.find_last_of('.');
    std::string suffix = ".part";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%05llu", static_cast<unsigned long long>(idx));
    suffix += buf;
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        return base.substr(0, dot) + suffix + base.substr(dot);
    }
    return base + suffix;
}

int main(int argc, char* argv[]) {
    uint64_t n = 200000;
    bool nSet = false;
    std::string outPath = "data/synth_orders_big.txt";
    uint64_t seed = 42;
    int64_t tickScale = 100;
    double basePrice = 100.0;
    int priceRangeTicks = 5;
    double modifyProb = 0.08;
    double cancelProb = 0.10;
    double marketProb = 0.02;
    int minQty = 10;
    int maxQty = 200;
    int warmup = 500;
    int activeWindow = 20000;
    int halfSpreadTicks = 1;
    double aggressiveProb = 0.15;
    std::string symbols = "DEFAULT";
    uint64_t targetBytes = 0;
    uint64_t progressEvery = 0;
    uint64_t chunkSize = 0;

    uint64_t targetId = 0;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto need = [&](const char* key) {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << key << "\n";
                std::exit(2);
            }
            return std::string(argv[++i]);
        };
        auto asU64 = [&](const std::string& v, const char* key) -> uint64_t {
            try {
                size_t p = 0;
                uint64_t r = std::stoull(v, &p);
                if (p == v.size() && v.find_first_not_of("0123456789") == std::string::npos) return r;
            } catch (...) {
            }
            std::cerr << "Invalid number for " << key << ": " << v << "\n";
            std::exit(2);
        };
        auto asI64 = [&](const std::string& v, const char* key) -> int64_t {
            try {
                size_t p = 0;
                int64_t r = std::stoll(v, &p);
                if (p == v.size()) return r;
            } catch (...) {
            }
            std::cerr << "Invalid number for " << key << ": " << v << "\n";
            std::exit(2);
        };
        auto asInt = [&](const std::string& v, const char* key) -> int {
            int64_t r = asI64(v, key);
            if (r < INT32_MIN || r > INT32_MAX) {
                std::cerr << "Out of range for " << key << ": " << v << "\n";
                std::exit(2);
            }
            return static_cast<int>(r);
        };
        auto asDouble = [&](const std::string& v, const char* key) -> double {
            try {
                size_t p = 0;
                double r = std::stod(v, &p);
                if (p == v.size() && std::isfinite(r)) return r;
            } catch (...) {
            }
            std::cerr << "Invalid number for " << key << ": " << v << "\n";
            std::exit(2);
        };
        if (arg == "--n") {
            n = asU64(need("--n"), "--n");
            nSet = true;
        } else if (arg == "--out")
            outPath = need("--out");
        else if (arg == "--seed")
            seed = asU64(need("--seed"), "--seed");
        else if (arg == "--tick-scale")
            tickScale = asI64(need("--tick-scale"), "--tick-scale");
        else if (arg == "--base-price")
            basePrice = asDouble(need("--base-price"), "--base-price");
        else if (arg == "--price-range")
            priceRangeTicks = asInt(need("--price-range"), "--price-range");
        else if (arg == "--modify-prob")
            modifyProb = asDouble(need("--modify-prob"), "--modify-prob");
        else if (arg == "--cancel-prob")
            cancelProb = asDouble(need("--cancel-prob"), "--cancel-prob");
        else if (arg == "--market-prob")
            marketProb = asDouble(need("--market-prob"), "--market-prob");
        else if (arg == "--min-qty")
            minQty = asInt(need("--min-qty"), "--min-qty");
        else if (arg == "--max-qty")
            maxQty = asInt(need("--max-qty"), "--max-qty");
        else if (arg == "--warmup")
            warmup = asInt(need("--warmup"), "--warmup");
        else if (arg == "--active-window")
            activeWindow = asInt(need("--active-window"), "--active-window");
        else if (arg == "--half-spread")
            halfSpreadTicks = asInt(need("--half-spread"), "--half-spread");
        else if (arg == "--aggressive-prob")
            aggressiveProb = asDouble(need("--aggressive-prob"), "--aggressive-prob");
        else if (arg == "--symbols")
            symbols = need("--symbols");
        else if (arg == "--target-bytes")
            targetBytes = parseSizeBytes(need("--target-bytes"));
        else if (arg == "--progress-every")
            progressEvery = asU64(need("--progress-every"), "--progress-every");
        else if (arg == "--chunk-size")
            chunkSize = asU64(need("--chunk-size"), "--chunk-size");
        else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: " << argv[0] << " [options]\n"
                      << "  --n N --out PATH --seed N --tick-scale N\n"
                      << "  --base-price PX --price-range TICKS\n"
                      << "  --modify-prob P --cancel-prob P --market-prob P\n"
                      << "  --min-qty N --max-qty N --warmup N --active-window N\n"
                      << "  --half-spread TICKS (resting distance from mid, default 1)\n"
                      << "  --aggressive-prob P (fraction of orders that cross, default 0.15)\n"
                      << "  --symbols SYM1,SYM2,...\n"
                      << "  --target-bytes BYTES(K/M/G/T suffix ok)\n"
                      << "  --chunk-size N (events per file)\n"
                      << "  --progress-every N\n";
            return 0;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            return 2;
        }
    }

    if (tickScale <= 0) {
        std::cerr << "--tick-scale must be > 0\n";
        return 2;
    }
    if (n == 0 || n > INT32_MAX || warmup < 0 || activeWindow < 1) {
        std::cerr << "Require 1 <= --n <= 2147483647, --warmup >= 0 and --active-window > 0\n";
        return 2;
    }
    if (priceRangeTicks < 0 || priceRangeTicks > INT32_MAX / 2) {
        std::cerr << "Invalid --price-range\n";
        return 2;
    }
    const double scaledPrice = basePrice * static_cast<double>(tickScale);
    if (scaledPrice < 0.5 || scaledPrice >= static_cast<double>(INT64_MAX) - 2.0 * INT32_MAX) {
        std::cerr << "Base price outside the representable tick range\n";
        return 2;
    }
    const auto baseTicks = static_cast<int64_t>(scaledPrice + 0.5);
    if (baseTicks <= std::max(halfSpreadTicks, priceRangeTicks)) {
        std::cerr << "The spread or price range would produce nonpositive orders\n";
        return 2;
    }
    if (minQty <= 0 || maxQty < minQty) {
        std::cerr << "Invalid qty range\n";
        return 2;
    }
    if (halfSpreadTicks < 1) {
        std::cerr << "--half-spread must be >= 1 (a zero spread means every order crosses)\n";
        return 2;
    }
    if (aggressiveProb < 0.0 || aggressiveProb > 1.0) {
        std::cerr << "--aggressive-prob must be in [0,1]\n";
        return 2;
    }
    if (modifyProb < 0.0 || cancelProb < 0.0 || marketProb < 0.0 || marketProb > 1.0 ||
        modifyProb + cancelProb > 1.0) {
        std::cerr << "Invalid probabilities: each must be in [0,1] and modify+cancel <= 1\n";
        return 2;
    }

    if (chunkSize > 0 && outPath == "-") {
        std::cerr << "--chunk-size cannot be used with --out -\n";
        return 2;
    }
    if (targetBytes > 0 && !nSet) {
        n = std::numeric_limits<uint64_t>::max();
    }

    std::ofstream outFile;
    std::ostream* outPtr = nullptr;
    uint64_t chunkIdx = 0;
    auto openOut = [&](uint64_t idx) -> bool {
        if (outPath == "-") {
            outPtr = &std::cout;
            return true;
        }
        std::string path = (chunkSize > 0) ? chunkPath(outPath, idx) : outPath;
        std::filesystem::path p(path);
        if (!p.parent_path().empty()) {
            std::error_code ec;
            std::filesystem::create_directories(p.parent_path(), ec);
        }
        if (outFile.is_open()) {
            outFile.close();
            if (!outFile) return false;
        }
        outFile.clear();
        outFile.open(path, std::ios::out);
        if (!outFile) {
            std::cerr << "Failed to open output: " << path << "\n";
            return false;
        }
        outPtr = &outFile;
        if (chunkSize > 0) {
            std::cerr << "[gen] writing " << path << "\n";
        }
        return true;
    };
    if (!openOut(chunkIdx)) return 1;
    std::ostream& out = *outPtr;

    Rng rng(seed);
    std::vector<std::string> syms = splitCsv(symbols);
    int decimals = decimalsFromTickScale(tickScale);

    // Track candidate cancel and modify IDs per symbol. A fill can make an ID stale.
    struct SymbolState {
        std::vector<uint64_t> live;
        size_t cursor{0};
    };
    std::vector<SymbolState> symState(syms.size());
    for (auto& st : symState)
        st.live.reserve(std::min<uint64_t>(activeWindow, n));

    auto rememberLive = [&](size_t s, uint64_t id) {
        auto& st = symState[s];
        if (st.live.size() < static_cast<size_t>(activeWindow)) {
            st.live.push_back(id);
        } else {
            st.live[st.cursor] = id; // evict oldest
            st.cursor = (st.cursor + 1) % st.live.size();
        }
    };
    // Take a live id for this symbol, removing it (a cancelled order is gone).
    auto takeLive = [&](size_t s, uint64_t& selectedId) -> bool {
        auto& st = symState[s];
        if (st.live.empty()) return false;
        size_t k = static_cast<size_t>(rng.nextU32() % st.live.size());
        selectedId = st.live[k];
        st.live[k] = st.live.back();
        st.live.pop_back();
        if (st.cursor >= st.live.size() && !st.live.empty()) st.cursor %= st.live.size();
        return true;
    };
    // Peek a live id without removing it (a modify leaves the order resting).
    auto peekLive = [&](size_t s, uint64_t& selectedId) -> bool {
        auto& st = symState[s];
        if (st.live.empty()) return false;
        selectedId = st.live[static_cast<size_t>(rng.nextU32() % st.live.size())];
        return true;
    };

    std::string buffer;
    buffer.reserve(1 << 20);
    char priceBuf[64];

    uint64_t bytesWritten = 0;
    auto start = std::chrono::steady_clock::now();
    for (uint64_t i = 1; i <= n; ++i) {
        if (i > INT32_MAX) {
            std::cerr << "Target exceeds the order ID range\n";
            return 2;
        }
        if (chunkSize > 0 && (i - 1) % chunkSize == 0 && i != 1) {
            if (!buffer.empty()) {
                out << buffer;
                bytesWritten += buffer.size();
                buffer.clear();
            }
            ++chunkIdx;
            if (!openOut(chunkIdx)) return 1;
        }

        // Distribute events monotonically across one trading session.
        constexpr int64_t kSessionStart = 9 * 3600 + 30 * 60; // 09:30:00
        constexpr int64_t kSessionEnd = 16 * 3600;            // 16:00:00
        constexpr int64_t kSessionSpan = kSessionEnd - kSessionStart;
        const int64_t denom =
            (n > 1 && n != std::numeric_limits<uint64_t>::max()) ? static_cast<int64_t>(n) : 1;
        int64_t t = kSessionStart + (kSessionSpan * static_cast<int64_t>(i - 1)) / denom;
        if (t >= kSessionEnd) t = kSessionEnd - 1;
        char ts[16];
        std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d", static_cast<int>(t / 3600),
                      static_cast<int>((t % 3600) / 60), static_cast<int>(t % 60));

        const size_t symIdx = (syms.size() == 1) ? 0 : (rng.nextU32() % syms.size());
        const std::string& sym = syms[symIdx];
        double r = rng.next01();

        if (i <= static_cast<uint64_t>(warmup)) {
            bool buy = (i % 2 == 1);
            int64_t px = buy ? (baseTicks - halfSpreadTicks) : (baseTicks + halfSpreadTicks);
            int qty = rng.uniformInt(minQty, maxQty);
            std::snprintf(priceBuf, sizeof(priceBuf), "%.*f", decimals,
                          static_cast<double>(px) / tickScale);
            buffer.append(ts).append(" LIMIT ").append(buy ? "BUY " : "SELL ");
            buffer.append(priceBuf).push_back(' ');
            buffer.append(std::to_string(qty)).append(" id=").append(std::to_string(i));
            if (sym != "DEFAULT") buffer.append(" symbol=").append(sym);
            buffer.push_back('\n');
            rememberLive(symIdx, i);
        } else if (r < modifyProb && peekLive(symIdx, targetId)) {
            int d = rng.uniformInt(-priceRangeTicks, priceRangeTicks);
            int qty = rng.uniformInt(minQty, maxQty);
            int64_t px = baseTicks + d;
            std::snprintf(priceBuf, sizeof(priceBuf), "%.*f", decimals,
                          static_cast<double>(px) / tickScale);
            buffer.append(ts).append(" MODIFY id=").append(std::to_string(targetId));
            buffer.append(" price=").append(priceBuf);
            buffer.append(" qty=").append(std::to_string(qty));
            if (sym != "DEFAULT") buffer.append(" symbol=").append(sym);
            buffer.push_back('\n');
        } else if (r < modifyProb + cancelProb && takeLive(symIdx, targetId)) {
            buffer.append(ts).append(" CANCEL id=").append(std::to_string(targetId));
            if (sym != "DEFAULT") buffer.append(" symbol=").append(sym);
            buffer.push_back('\n');
        } else {
            bool buy = (rng.nextU32() & 1) != 0;
            int qty = rng.uniformInt(minQty, maxQty);

            // Place passive quotes behind the touch and let aggressive orders cross.
            int64_t px;
            if (rng.next01() < aggressiveProb) {
                // Cross the spread by a tick or two.
                int over = rng.uniformInt(1, 2);
                px = buy ? (baseTicks + halfSpreadTicks + over) : (baseTicks - halfSpreadTicks - over);
            } else {
                int back = rng.uniformInt(0, priceRangeTicks);
                px = buy ? (baseTicks - halfSpreadTicks - back) : (baseTicks + halfSpreadTicks + back);
            }
            if (px < 1) px = 1;
            if (rng.next01() < marketProb) {
                buffer.append(ts).append(" MARKET ").append(buy ? "BUY " : "SELL ");
                buffer.append(std::to_string(qty)).append(" id=").append(std::to_string(i));
                // A market order never rests, so it is not a cancel target.
            } else {
                std::snprintf(priceBuf, sizeof(priceBuf), "%.*f", decimals,
                              static_cast<double>(px) / tickScale);
                buffer.append(ts).append(" LIMIT ").append(buy ? "BUY " : "SELL ");
                buffer.append(priceBuf).push_back(' ');
                buffer.append(std::to_string(qty)).append(" id=").append(std::to_string(i));
                rememberLive(symIdx, i);
            }
            if (sym != "DEFAULT") buffer.append(" symbol=").append(sym);
            buffer.push_back('\n');
        }

        if (buffer.size() >= (1 << 20)) {
            out << buffer;
            bytesWritten += buffer.size();
            buffer.clear();
        }

        if (!out) return 1;
        if (targetBytes > 0 && (bytesWritten + buffer.size()) >= targetBytes) {
            break;
        }
        if (progressEvery > 0 && (i % progressEvery) == 0) {
            auto now = std::chrono::steady_clock::now();
            double elapsed = std::chrono::duration<double>(now - start).count();
            double rate = (elapsed > 0.0) ? (static_cast<double>(i) / elapsed) : 0.0;
            std::cerr << "[gen] events=" << i << " elapsed=" << std::fixed << std::setprecision(2)
                      << elapsed << "s"
                      << " rate=" << std::setprecision(2) << rate << " ev/s\n";
        }
    }

    if (!buffer.empty()) {
        out << buffer;
        bytesWritten += buffer.size();
        buffer.clear();
    }

    return out.flush() ? 0 : 1;
}
