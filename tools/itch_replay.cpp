// Binary Nasdaq TotalView-ITCH 5.0 historical book reconstruction driver.
//
// Decodes 2-byte big-endian length-prefixed ITCH 5.0 binary frames into
// OrderBook instances at ITCH's native 4-decimal fixed-point tick scale (10000).
//
// Historical reconstruction semantics (strict by default):
//   - Fails loudly on truncated frame headers, zero-length frames, truncated
//     payloads, invalid (undersized or oversized) fixed-length message bodies,
//     out-of-day timestamps (>= 24h in ns), inconsistent stock_locate or
//     directory stock symbols, duplicate or self-replacing order references,
//     unknown execution/cancel/delete/replace references, and over-executions/cancels.
//   - Rejects crossing displayed-order additions/replacements rather than
//     generating simulated matches: executions come exclusively from exchange
//     E/C messages.
//   - Preserves 6-byte big-endian nanosecond timestamps on every decoded frame
//     and reports book_ops/s separately from total msgs/s.
#include "domain/orderbook.h"
#include "domain/price_format.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

uint16_t be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint64_t be48(const uint8_t* p) {
    return (static_cast<uint64_t>(be16(p)) << 32) | static_cast<uint64_t>(be32(p + 2));
}

uint64_t be64(const uint8_t* p) {
    return (static_cast<uint64_t>(be32(p)) << 32) | static_cast<uint64_t>(be32(p + 4));
}

std::string trimStock(const uint8_t* p) {
    size_t len = 8;
    while (len > 0 && p[len - 1] == ' ') --len;
    return std::string(reinterpret_cast<const char*>(p), len);
}

uint16_t expectedFixedLength(char type) {
    switch (type) {
    case 'S': return 12;
    case 'R': return 39;
    case 'A': return 36;
    case 'F': return 40;
    case 'E': return 31;
    case 'C': return 36;
    case 'X': return 23;
    case 'D': return 19;
    case 'U': return 35;
    default: return 0;
    }
}

constexpr uint64_t kNsPerDay = 86'400'000'000'000ULL;

struct Args {
    std::string inputPath;
    std::string symbolFilter;
    std::string backend{"flat"};
    Price ladderMinTicks{0};
    Price ladderMaxTicks{0};
    size_t checkEvery{0};
    uint64_t limit{0};
    size_t orderPoolOrders{0};
    bool strictUniqueRefs{false};
};

void usage(const char* prog) {
    std::cerr << "Usage: " << prog << " <itch50.bin> [--symbol SYM] [--backend map|flat|ladder]\n"
              << "  [--ladder-min PX] [--ladder-max PX] [--order-pool-orders N]\n"
              << "  [--check-invariants-every N] [--limit N]\n"
              << "  [--strict-unique-refs] (enforce day-wide order_ref uniqueness; O(total orders) RAM)\n";
}

Args parseArgs(int argc, char* argv[]) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        std::string s(argv[i]);
        auto need = [&](const char* flag) -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument(std::string("missing value for ") + flag);
            return argv[++i];
        };
        if (s == "-h" || s == "--help") {
            usage(argv[0]);
            std::exit(0);
        } else if (s == "--symbol") {
            a.symbolFilter = need("--symbol");
        } else if (s == "--backend") {
            a.backend = need("--backend");
        } else if (s == "--ladder-min") {
            a.ladderMinTicks = toTicks(std::stod(need("--ladder-min")), 10000);
        } else if (s == "--ladder-max") {
            a.ladderMaxTicks = toTicks(std::stod(need("--ladder-max")), 10000);
        } else if (s == "--order-pool-orders") {
            a.orderPoolOrders = std::stoull(need("--order-pool-orders"));
        } else if (s == "--check-invariants-every") {
            a.checkEvery = std::stoull(need("--check-invariants-every"));
        } else if (s == "--limit") {
            a.limit = std::stoull(need("--limit"));
        } else if (s == "--strict-unique-refs") {
            a.strictUniqueRefs = true;
        } else if (!s.empty() && s[0] == '-') {
            throw std::invalid_argument("unknown option: " + s);
        } else if (a.inputPath.empty()) {
            a.inputPath = s;
        } else {
            throw std::invalid_argument("unexpected positional argument: " + s);
        }
    }
    if (a.inputPath.empty()) {
        usage(argv[0]);
        std::exit(2);
    }
    return a;
}

struct LiveOrder {
    int localId{0};
    uint16_t locate{0};
    OrderSide side{OrderSide::BUY};
    Price priceTicks{0};
    int qty{0};
    uint64_t tsNs{0};
};

// Strict buffered reader over 2-byte big-endian length-prefixed ITCH 5.0 frames.
// Rejects truncated 1-byte headers, zero-length frames, and truncated payloads.
class FrameReader {
public:
    explicit FrameReader(std::ifstream& in, size_t chunkBytes = 1 << 20)
        : in_(in), buf_(chunkBytes) {}

    bool next(const uint8_t*& payload, uint16_t& len) {
        if (!ensure(2)) {
            if (end_ - pos_ > 0) {
                throw std::runtime_error("truncated ITCH 5.0 frame header at EOF");
            }
            return false;
        }
        len = be16(buf_.data() + pos_);
        pos_ += 2;
        if (len == 0) {
            throw std::runtime_error("invalid zero-length ITCH 5.0 frame");
        }
        if (!ensure(len)) {
            throw std::runtime_error("truncated ITCH 5.0 message payload");
        }
        payload = buf_.data() + pos_;
        pos_ += len;
        return true;
    }

private:
    bool ensure(size_t need) {
        if (end_ - pos_ >= need) return true;
        const size_t avail = end_ - pos_;
        if (avail > 0 && pos_ > 0) std::memmove(buf_.data(), buf_.data() + pos_, avail);
        pos_ = 0;
        end_ = avail;
        if (buf_.size() < need) buf_.resize(need);
        while (end_ < need) {
            in_.read(reinterpret_cast<char*>(buf_.data() + end_),
                     static_cast<std::streamsize>(buf_.size() - end_));
            const auto got = static_cast<size_t>(in_.gcount());
            if (got == 0) {
                if (in_.bad() || (!in_.eof() && in_.fail())) {
                    throw std::runtime_error("I/O error reading ITCH 5.0 stream");
                }
                return false;
            }
            end_ += got;
        }
        return true;
    }

    std::ifstream& in_;
    std::vector<uint8_t> buf_;
    size_t pos_{0};
    size_t end_{0};
};

} // namespace

int main(int argc, char* argv[]) try {
    const Args args = parseArgs(argc, argv);

    BookBackend backend = BookBackend::FLAT;
    if (args.backend == "map")
        backend = BookBackend::MAP;
    else if (args.backend == "flat")
        backend = BookBackend::FLAT;
    else if (args.backend == "ladder")
        backend = BookBackend::LADDER;
    else
        throw std::invalid_argument("invalid backend: " + args.backend);

    std::error_code fsEc;
    if (std::filesystem::is_directory(args.inputPath, fsEc)) {
        throw std::runtime_error("ITCH input path is a directory: " + args.inputPath);
    }
    std::ifstream fin(args.inputPath, std::ios::binary);
    if (!fin) throw std::runtime_error("cannot open ITCH file: " + args.inputPath);

    constexpr int64_t kItchTickScale = 10000;
    std::unordered_map<uint16_t, std::string> locateToSymbol;
    std::unordered_map<std::string, uint16_t> symbolToLocate;
    std::unordered_set<uint16_t> filteredLocates;
    std::unordered_map<uint16_t, std::unique_ptr<OrderBook>> books;
    std::unordered_map<uint64_t, LiveOrder> liveOrders;
    liveOrders.reserve(args.orderPoolOrders ? args.orderPoolOrders : 65536);
    std::unordered_set<uint64_t> seenOrderRefs;
    if (args.strictUniqueRefs) {
        seenOrderRefs.reserve(args.orderPoolOrders ? args.orderPoolOrders : 65536);
    }

    auto registerSymbolLocate = [&](uint16_t locate, const std::string& sym, char type) {
        if (sym.empty()) {
            throw std::runtime_error(std::string("empty ITCH '") + type +
                                     "' stock symbol for stock_locate " + std::to_string(locate));
        }
        auto [locIt, locInserted] = locateToSymbol.emplace(locate, sym);
        if (!locInserted && locIt->second != sym) {
            throw std::runtime_error(std::string("ITCH '") + type + "' stock symbol mismatch ('" +
                                     sym + "' vs directory '" + locIt->second +
                                     "') for stock_locate " + std::to_string(locate));
        }
        auto [symIt, symInserted] = symbolToLocate.emplace(sym, locate);
        if (!symInserted && symIt->second != locate) {
            throw std::runtime_error(std::string("ITCH '") + type + "' duplicate symbol '" + sym +
                                     "' assigned to stock_locate " + std::to_string(locate) +
                                     " (already assigned to " + std::to_string(symIt->second) + ")");
        }
    };

    // Validate new references across the entire consumed stream, including
    // orders whose symbols are excluded from book reconstruction.
    auto rememberRef = [&](uint64_t ref, bool replacement) {
        if (!args.strictUniqueRefs || seenOrderRefs.insert(ref).second) return;
        const char* message = replacement ? "reused retired replacement ITCH order_ref: "
                                          : "reused retired ITCH order_ref: ";
        if (liveOrders.contains(ref)) {
            message = replacement ? "duplicate replacement ITCH order_ref: "
                                  : "duplicate ITCH order_ref: ";
        }
        throw std::runtime_error(std::string(message) + std::to_string(ref));
    };

    auto getBook = [&](uint16_t locate) -> OrderBook& {
        auto it = books.find(locate);
        if (it != books.end()) return *it->second;
        auto book = std::make_unique<OrderBook>(kItchTickScale, backend, args.ladderMinTicks,
                                                args.ladderMaxTicks, 0, args.orderPoolOrders);
        auto [ins, ok] = books.emplace(locate, std::move(book));
        return *ins->second;
    };

    auto wouldCrossDisplayed = [&](const OrderBook& book, OrderSide side, Price pxTicks) -> bool {
        double oppPx = 0.0;
        int64_t oppQty = 0;
        if (side == OrderSide::BUY) {
            return book.bestAsk(oppPx, oppQty) && pxTicks >= toTicks(oppPx, kItchTickScale);
        }
        return book.bestBid(oppPx, oppQty) && pxTicks <= toTicks(oppPx, kItchTickScale);
    };

    auto isTrackedLocate = [&](uint16_t locate) -> bool {
        if (args.symbolFilter.empty()) return true;
        return filteredLocates.contains(locate);
    };

    int nextLocalId = 1;
    auto allocLocalId = [&]() -> int {
        if (nextLocalId == std::numeric_limits<int>::max()) {
            throw std::overflow_error("ITCH local order ID space exhausted (int32 limit)");
        }
        return nextLocalId++;
    };

    uint64_t totalMsgs = 0;
    uint64_t bookOps = 0;
    uint64_t adds = 0, execs = 0, cancels = 0, deletes = 0, replaces = 0, skipped = 0;
    bool hasTs = false;
    uint64_t firstTsNs = 0;
    uint64_t lastTsNs = 0;

    FrameReader reader(fin);
    const uint8_t* msg = nullptr;
    uint16_t len = 0;

    const auto t0 = std::chrono::steady_clock::now();
    while ((!args.limit || totalMsgs < args.limit) && reader.next(msg, len)) {
        ++totalMsgs;
        const char type = static_cast<char>(msg[0]);
        if (len < 11) {
            throw std::runtime_error(std::string("truncated ITCH 5.0 common header for '") + type +
                                     "' message: got " + std::to_string(len) + " bytes");
        }
        const uint16_t wantLen = expectedFixedLength(type);
        if (wantLen != 0 && len != wantLen) {
            throw std::runtime_error(std::string("invalid ITCH 5.0 '") + type +
                                     "' message length: got " + std::to_string(len) +
                                     ", expected " + std::to_string(wantLen));
        }
        const uint64_t tsNs = be48(msg + 5);
        if (tsNs >= kNsPerDay) {
            throw std::runtime_error("ITCH 5.0 timestamp outside trading day: " +
                                     std::to_string(tsNs) + " ns");
        }
        if (!hasTs) {
            firstTsNs = tsNs;
            hasTs = true;
        }
        lastTsNs = tsNs;

        if (type == 'R') {
            const uint16_t locate = be16(msg + 1);
            const std::string sym = trimStock(msg + 11);
            registerSymbolLocate(locate, sym, type);
            if (!args.symbolFilter.empty() && sym == args.symbolFilter) {
                filteredLocates.insert(locate);
            }
            continue;
        }

        if (type == 'A' || type == 'F') {
            const uint16_t locate = be16(msg + 1);
            const std::string sym = trimStock(msg + 24);
            registerSymbolLocate(locate, sym, type);
            const uint64_t ref = be64(msg + 11);
            rememberRef(ref, false);
            if (!args.symbolFilter.empty()) {
                if (sym != args.symbolFilter) {
                    ++skipped;
                    continue;
                }
                filteredLocates.insert(locate);
            }
            if (liveOrders.contains(ref)) {
                throw std::runtime_error("duplicate ITCH order_ref: " + std::to_string(ref));
            }
            const char sideChar = static_cast<char>(msg[19]);
            const uint32_t shares = be32(msg + 20);
            const uint32_t price4 = be32(msg + 32);
            if ((sideChar != 'B' && sideChar != 'S') || shares == 0 ||
                shares > static_cast<uint32_t>(std::numeric_limits<int>::max()) || price4 == 0) {
                throw std::runtime_error("invalid ITCH add fields for order_ref: " +
                                         std::to_string(ref));
            }
            const OrderSide side = (sideChar == 'B') ? OrderSide::BUY : OrderSide::SELL;
            const Price pxTicks = static_cast<Price>(price4);
            const int qty = static_cast<int>(shares);

            OrderBook& book = getBook(locate);
            if (wouldCrossDisplayed(book, side, pxTicks)) {
                throw std::runtime_error(
                    "crossing displayed ITCH add for order_ref " + std::to_string(ref) +
                    " (simulated matching is disabled during historical reconstruction)");
            }
            const int localId = allocLocalId();
            Order o(localId, "", side, OrderType::LIMIT, TimeInForce::GTC, pxTicks, qty);
            auto res = book.addOrder(o);
            if (!res.ok() || res.filledQty != 0 || !book.hasOrder(localId)) {
                throw std::runtime_error("historical ITCH add failed or generated simulated fill for "
                                         "order_ref: " +
                                         std::to_string(ref));
            }
            liveOrders.emplace(ref, LiveOrder{localId, locate, side, pxTicks, qty, tsNs});
            ++adds;
            ++bookOps;
            if (args.checkEvery > 0 && (bookOps % args.checkEvery) == 0) {
                std::string err;
                if (!book.checkInvariants(&err)) throw std::logic_error("invariant: " + err);
            }
            continue;
        }

        if (type == 'E' || type == 'C' || type == 'X') {
            const uint16_t locate = be16(msg + 1);
            const uint64_t ref = be64(msg + 11);
            const uint32_t delta = be32(msg + 19);
            auto it = liveOrders.find(ref);
            if (it == liveOrders.end()) {
                if (!isTrackedLocate(locate)) {
                    ++skipped;
                    continue;
                }
                throw std::runtime_error("unknown ITCH order_ref on " + std::string(1, type) +
                                         ": " + std::to_string(ref));
            }
            LiveOrder& lo = it->second;
            if (lo.locate != locate) {
                throw std::runtime_error("ITCH " + std::string(1, type) +
                                         " stock_locate mismatch (" + std::to_string(locate) +
                                         " vs resting " + std::to_string(lo.locate) +
                                         ") for order_ref " + std::to_string(ref));
            }
            if (delta == 0 || delta > static_cast<uint32_t>(lo.qty)) {
                throw std::runtime_error("ITCH " + std::string(1, type) + " qty (" +
                                         std::to_string(delta) + ") exceeds resting qty (" +
                                         std::to_string(lo.qty) + ") for order_ref " +
                                         std::to_string(ref));
            }
            OrderBook& book = getBook(lo.locate);
            const int remaining = lo.qty - static_cast<int>(delta);
            if (remaining == 0) {
                auto res = book.cancelOrder(lo.localId);
                if (!res.ok()) {
                    throw std::runtime_error("failed to remove exhausted ITCH order_ref: " +
                                             std::to_string(ref));
                }
                liveOrders.erase(it);
            } else {
                auto res = book.modifyOrder(lo.localId, lo.priceTicks, remaining);
                if (!res.ok() || res.filledQty != 0) {
                    throw std::runtime_error("failed to reduce ITCH order_ref: " +
                                             std::to_string(ref));
                }
                lo.qty = remaining;
                lo.tsNs = tsNs;
            }
            if (type == 'X')
                ++cancels;
            else
                ++execs;
            ++bookOps;
            if (args.checkEvery > 0 && (bookOps % args.checkEvery) == 0) {
                std::string err;
                if (!book.checkInvariants(&err)) throw std::logic_error("invariant: " + err);
            }
            continue;
        }

        if (type == 'D') {
            const uint16_t locate = be16(msg + 1);
            const uint64_t ref = be64(msg + 11);
            auto it = liveOrders.find(ref);
            if (it == liveOrders.end()) {
                if (!isTrackedLocate(locate)) {
                    ++skipped;
                    continue;
                }
                throw std::runtime_error("unknown ITCH order_ref on D: " + std::to_string(ref));
            }
            const LiveOrder lo = it->second;
            if (lo.locate != locate) {
                throw std::runtime_error("ITCH D stock_locate mismatch (" +
                                         std::to_string(locate) + " vs resting " +
                                         std::to_string(lo.locate) + ") for order_ref " +
                                         std::to_string(ref));
            }
            OrderBook& book = getBook(lo.locate);
            auto res = book.cancelOrder(lo.localId);
            if (!res.ok()) {
                throw std::runtime_error("failed to delete ITCH order_ref: " + std::to_string(ref));
            }
            liveOrders.erase(it);
            ++deletes;
            ++bookOps;
            if (args.checkEvery > 0 && (bookOps % args.checkEvery) == 0) {
                std::string err;
                if (!book.checkInvariants(&err)) throw std::logic_error("invariant: " + err);
            }
            continue;
        }

        if (type == 'U') {
            const uint16_t locate = be16(msg + 1);
            const uint64_t origRef = be64(msg + 11);
            const uint64_t newRef = be64(msg + 19);
            if (args.strictUniqueRefs && newRef == origRef) {
                throw std::runtime_error("ITCH 'U' reuses original order_ref: " +
                                         std::to_string(origRef));
            }
            rememberRef(newRef, true);
            const uint32_t shares = be32(msg + 27);
            const uint32_t price4 = be32(msg + 31);
            auto it = liveOrders.find(origRef);
            if (it == liveOrders.end()) {
                if (!isTrackedLocate(locate)) {
                    ++skipped;
                    continue;
                }
                throw std::runtime_error("unknown original ITCH order_ref on U: " +
                                         std::to_string(origRef));
            }
            const LiveOrder prev = it->second;
            if (prev.locate != locate) {
                throw std::runtime_error("ITCH U stock_locate mismatch (" +
                                         std::to_string(locate) + " vs resting " +
                                         std::to_string(prev.locate) + ") for order_ref " +
                                         std::to_string(origRef));
            }
            if (newRef == origRef) {
                throw std::runtime_error("ITCH 'U' reuses original order_ref: " +
                                         std::to_string(origRef));
            }
            if (liveOrders.contains(newRef)) {
                throw std::runtime_error("duplicate replacement ITCH order_ref: " +
                                         std::to_string(newRef));
            }
            if (shares == 0 || shares > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
                price4 == 0) {
                throw std::runtime_error("invalid ITCH replace fields for order_ref: " +
                                         std::to_string(newRef));
            }
            OrderBook& book = getBook(prev.locate);
            if (!book.cancelOrder(prev.localId).ok()) {
                throw std::runtime_error("failed to cancel original order on U: " +
                                         std::to_string(origRef));
            }
            liveOrders.erase(it);

            const Price pxTicks = static_cast<Price>(price4);
            const int qty = static_cast<int>(shares);
            if (wouldCrossDisplayed(book, prev.side, pxTicks)) {
                throw std::runtime_error(
                    "crossing displayed ITCH replace for order_ref " + std::to_string(newRef) +
                    " (simulated matching is disabled during historical reconstruction)");
            }
            const int localId = allocLocalId();
            Order o(localId, "", prev.side, OrderType::LIMIT, TimeInForce::GTC, pxTicks, qty);
            auto res = book.addOrder(o);
            if (!res.ok() || res.filledQty != 0 || !book.hasOrder(localId)) {
                throw std::runtime_error("historical ITCH replace failed or generated simulated "
                                         "fill for order_ref: " +
                                         std::to_string(newRef));
            }
            liveOrders.emplace(newRef, LiveOrder{localId, prev.locate, prev.side, pxTicks, qty, tsNs});
            ++replaces;
            ++bookOps;
            if (args.checkEvery > 0 && (bookOps % args.checkEvery) == 0) {
                std::string err;
                if (!book.checkInvariants(&err)) throw std::logic_error("invariant: " + err);
            }
            continue;
        }

        // Non-book ITCH 5.0 messages (S, H, Y, L, V, W, K, J, h, P, Q, B, I, N, etc.)
        ++skipped;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(t1 - t0).count();

    for (const auto& [locate, bookPtr] : books) {
        std::string err;
        if (!bookPtr->checkInvariants(&err)) {
            throw std::logic_error("final invariant failure for locate " + std::to_string(locate) +
                                   ": " + err);
        }
    }

    const double msgsPerSec = secs > 0.0 ? static_cast<double>(totalMsgs) / secs : 0.0;
    const double nsPerMsg = totalMsgs > 0 ? (secs * 1e9) / static_cast<double>(totalMsgs) : 0.0;
    const double opsPerSec = secs > 0.0 ? static_cast<double>(bookOps) / secs : 0.0;
    const double nsPerOp = bookOps > 0 ? (secs * 1e9) / static_cast<double>(bookOps) : 0.0;

    std::cout << "[itch] backend=" << args.backend << " messages=" << totalMsgs
              << " book_ops=" << bookOps << " adds=" << adds << " execs=" << execs
              << " cancels=" << cancels << " deletes=" << deletes << " replaces=" << replaces
              << " skipped=" << skipped << " books=" << books.size() << "\n";
    std::cout << std::fixed << std::setprecision(6) << "[itch] elapsed=" << secs << "s"
              << std::setprecision(1) << " book_ops/s=" << opsPerSec << " ns/book_op=" << nsPerOp
              << " msgs/s=" << msgsPerSec << " ns/msg=" << nsPerMsg;
    if (hasTs) {
        std::cout << " ts_range_ns=" << firstTsNs << ".." << lastTsNs;
    }
    std::cout << "\n";

    for (const auto& [locate, bookPtr] : books) {
        const auto symIt = locateToSymbol.find(locate);
        const std::string sym =
            (symIt != locateToSymbol.end()) ? symIt->second : ("LOC" + std::to_string(locate));
        double bid = 0.0, ask = 0.0;
        int64_t bq = 0, aq = 0;
        const bool hasBid = bookPtr->bestBid(bid, bq);
        const bool hasAsk = bookPtr->bestAsk(ask, aq);
        std::cout << "[itch] symbol=" << sym << " orders=" << bookPtr->orderCount() << " bestBid="
                  << (hasBid ? formatPrice(toTicks(bid, kItchTickScale), kItchTickScale, 4) : "NONE")
                  << " (" << bq << ")"
                  << " bestAsk="
                  << (hasAsk ? formatPrice(toTicks(ask, kItchTickScale), kItchTickScale, 4) : "NONE")
                  << " (" << aq << ")\n";
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "[itch] error: " << e.what() << "\n";
    return 1;
}
