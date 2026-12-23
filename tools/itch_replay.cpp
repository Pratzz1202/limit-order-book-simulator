// Binary Nasdaq TotalView-ITCH 5.0 replay driver.
// Decodes 2-byte big-endian length-prefixed ITCH 5.0 messages directly into
// OrderBook instances at ITCH's native 4-decimal fixed-point tick scale (10000).
#include "domain/orderbook.h"
#include "domain/price_format.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

uint16_t be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint64_t be64(const uint8_t* p) {
    return (static_cast<uint64_t>(be32(p)) << 32) | static_cast<uint64_t>(be32(p + 4));
}

std::string trimStock(const uint8_t* p) {
    size_t len = 8;
    while (len > 0 && p[len - 1] == ' ') --len;
    return std::string(reinterpret_cast<const char*>(p), len);
}

struct Args {
    std::string inputPath;
    std::string symbolFilter;
    std::string backend{"flat"};
    Price ladderMinTicks{0};
    Price ladderMaxTicks{0};
    size_t checkEvery{0};
    uint64_t limit{0};
    size_t orderPoolOrders{0};
};

void usage(const char* prog) {
    std::cerr << "Usage: " << prog << " <itch50.bin> [--symbol SYM] [--backend map|flat|ladder]\n"
              << "  [--ladder-min PX] [--ladder-max PX] [--order-pool-orders N]\n"
              << "  [--check-invariants-every N] [--limit N]\n";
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
};

// Buffered reader over 2-byte length-prefixed ITCH 5.0 binary frames.
class FrameReader {
public:
    explicit FrameReader(std::ifstream& in, size_t chunkBytes = 1 << 20)
        : in_(in), buf_(chunkBytes) {}

    bool next(const uint8_t*& payload, uint16_t& len) {
        if (!ensure(2)) return false;
        len = be16(buf_.data() + pos_);
        pos_ += 2;
        if (len == 0) return false;
        if (!ensure(len)) throw std::runtime_error("truncated ITCH 5.0 message payload");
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
            if (got == 0) return false;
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

    std::ifstream fin(args.inputPath, std::ios::binary);
    if (!fin) throw std::runtime_error("cannot open ITCH file: " + args.inputPath);

    constexpr int64_t kItchTickScale = 10000;
    std::unordered_map<uint16_t, std::string> locateToSymbol;
    std::unordered_map<uint16_t, std::unique_ptr<OrderBook>> books;
    std::unordered_map<uint64_t, LiveOrder> liveOrders;
    liveOrders.reserve(args.orderPoolOrders ? args.orderPoolOrders : 65536);

    auto getBook = [&](uint16_t locate) -> OrderBook& {
        auto it = books.find(locate);
        if (it != books.end()) return *it->second;
        auto book = std::make_unique<OrderBook>(kItchTickScale, backend, args.ladderMinTicks,
                                                args.ladderMaxTicks, 0, args.orderPoolOrders);
        auto [ins, ok] = books.emplace(locate, std::move(book));
        return *ins->second;
    };

    int nextLocalId = 1;
    uint64_t totalMsgs = 0;
    uint64_t bookOps = 0;
    uint64_t adds = 0, execs = 0, cancels = 0, deletes = 0, replaces = 0, skipped = 0;

    FrameReader reader(fin);
    const uint8_t* msg = nullptr;
    uint16_t len = 0;

    const auto t0 = std::chrono::steady_clock::now();
    while ((!args.limit || totalMsgs < args.limit) && reader.next(msg, len)) {
        ++totalMsgs;
        const char type = static_cast<char>(msg[0]);

        if (type == 'R' && len >= 39) {
            const uint16_t locate = be16(msg + 1);
            locateToSymbol[locate] = trimStock(msg + 11);
            continue;
        }

        if ((type == 'A' && len >= 36) || (type == 'F' && len >= 40)) {
            const uint16_t locate = be16(msg + 1);
            const std::string sym = trimStock(msg + 24);
            if (!locateToSymbol.contains(locate)) locateToSymbol[locate] = sym;
            if (!args.symbolFilter.empty() && sym != args.symbolFilter) {
                ++skipped;
                continue;
            }
            const uint64_t ref = be64(msg + 11);
            const char sideChar = static_cast<char>(msg[19]);
            const uint32_t shares = be32(msg + 20);
            const uint32_t price4 = be32(msg + 32);
            if ((sideChar != 'B' && sideChar != 'S') || shares == 0 ||
                shares > static_cast<uint32_t>(std::numeric_limits<int>::max()) || price4 == 0) {
                ++skipped;
                continue;
            }
            const OrderSide side = (sideChar == 'B') ? OrderSide::BUY : OrderSide::SELL;
            const Price pxTicks = static_cast<Price>(price4);
            const int qty = static_cast<int>(shares);
            const int localId = nextLocalId++;

            OrderBook& book = getBook(locate);
            Order o(localId, "", side, OrderType::LIMIT, TimeInForce::GTC, pxTicks, qty);
            auto res = book.addOrder(o);
            if (res.ok() && book.hasOrder(localId)) {
                liveOrders[ref] = LiveOrder{localId, locate, side, pxTicks, qty - res.filledQty};
            }
            ++adds;
            ++bookOps;
            if (args.checkEvery > 0 && (bookOps % args.checkEvery) == 0) {
                std::string err;
                if (!book.checkInvariants(&err)) throw std::logic_error("invariant: " + err);
            }
            continue;
        }

        if ((type == 'E' && len >= 31) || (type == 'C' && len >= 36) ||
            (type == 'X' && len >= 23)) {
            const uint64_t ref = be64(msg + 11);
            const uint32_t delta = be32(msg + 19);
            auto it = liveOrders.find(ref);
            if (it == liveOrders.end()) {
                ++skipped;
                continue;
            }
            LiveOrder& lo = it->second;
            OrderBook& book = getBook(lo.locate);
            const int reduce = static_cast<int>(
                std::min<uint32_t>(delta, static_cast<uint32_t>(std::max(0, lo.qty))));
            const int remaining = lo.qty - reduce;
            if (remaining <= 0) {
                (void)book.cancelOrder(lo.localId);
                liveOrders.erase(it);
            } else {
                if (book.modifyOrder(lo.localId, lo.priceTicks, remaining).ok()) {
                    lo.qty = remaining;
                }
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

        if (type == 'D' && len >= 19) {
            const uint64_t ref = be64(msg + 11);
            auto it = liveOrders.find(ref);
            if (it == liveOrders.end()) {
                ++skipped;
                continue;
            }
            const LiveOrder lo = it->second;
            OrderBook& book = getBook(lo.locate);
            (void)book.cancelOrder(lo.localId);
            liveOrders.erase(it);
            ++deletes;
            ++bookOps;
            if (args.checkEvery > 0 && (bookOps % args.checkEvery) == 0) {
                std::string err;
                if (!book.checkInvariants(&err)) throw std::logic_error("invariant: " + err);
            }
            continue;
        }

        if (type == 'U' && len >= 35) {
            const uint64_t origRef = be64(msg + 11);
            const uint64_t newRef = be64(msg + 19);
            const uint32_t shares = be32(msg + 27);
            const uint32_t price4 = be32(msg + 31);
            auto it = liveOrders.find(origRef);
            if (it == liveOrders.end()) {
                ++skipped;
                continue;
            }
            const LiveOrder oldOrder = it->second;
            OrderBook& book = getBook(oldOrder.locate);
            (void)book.cancelOrder(oldOrder.localId);
            liveOrders.erase(it);

            if (shares > 0 && shares <= static_cast<uint32_t>(std::numeric_limits<int>::max()) &&
                price4 > 0) {
                const int localId = nextLocalId++;
                const Price pxTicks = static_cast<Price>(price4);
                const int qty = static_cast<int>(shares);
                Order o(localId, "", oldOrder.side, OrderType::LIMIT, TimeInForce::GTC, pxTicks, qty);
                auto res = book.addOrder(o);
                if (res.ok() && book.hasOrder(localId)) {
                    liveOrders[newRef] = LiveOrder{localId, oldOrder.locate, oldOrder.side, pxTicks,
                                                   qty - res.filledQty};
                }
            }
            ++replaces;
            ++bookOps;
            if (args.checkEvery > 0 && (bookOps % args.checkEvery) == 0) {
                std::string err;
                if (!book.checkInvariants(&err)) throw std::logic_error("invariant: " + err);
            }
            continue;
        }

        ++skipped;
    }
    const auto t1 = std::chrono::steady_clock::now();

    for (const auto& [locate, book] : books) {
        std::string err;
        if (!book->checkInvariants(&err)) {
            throw std::logic_error("final invariant failed for locate " + std::to_string(locate) +
                                   ": " + err);
        }
    }

    const double secs = std::chrono::duration<double>(t1 - t0).count();
    const double msgsPerSec = secs > 0.0 ? static_cast<double>(totalMsgs) / secs : 0.0;
    const double nsPerMsg =
        (totalMsgs > 0 && secs > 0.0) ? (secs * 1e9) / static_cast<double>(totalMsgs) : 0.0;

    std::cout << "[itch] backend=" << args.backend << " messages=" << totalMsgs
              << " book_ops=" << bookOps << " adds=" << adds << " execs=" << execs
              << " cancels=" << cancels << " deletes=" << deletes << " replaces=" << replaces
              << " skipped=" << skipped << " books=" << books.size() << "\n";
    std::cout << "[itch] elapsed=" << std::fixed << std::setprecision(6) << secs
              << "s msgs/s=" << std::setprecision(1) << msgsPerSec
              << " ns/msg=" << std::setprecision(1) << nsPerMsg << "\n";

    for (const auto& [locate, book] : books) {
        const std::string sym =
            locateToSymbol.contains(locate) ? locateToSymbol[locate] : std::to_string(locate);
        double bid = 0.0, ask = 0.0;
        int64_t bq = 0, aq = 0;
        if (book->bestBidAsk(bid, bq, ask, aq)) {
            std::cout << "[itch] symbol=" << sym << " orders=" << book->orderCount()
                      << " bestBid=" << std::fixed << std::setprecision(4) << bid << " (" << bq
                      << ") bestAsk=" << ask << " (" << aq << ")\n";
        } else {
            std::cout << "[itch] symbol=" << sym << " orders=" << book->orderCount()
                      << " no full top-of-book\n";
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << "itch_replay failed: " << e.what() << "\n";
    return 2;
}
