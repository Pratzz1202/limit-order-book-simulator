// Compile this same driver against each revision. No CSV sinks or network traffic.
#include "domain/orderbook.h"
#include <chrono>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

void require(bool condition) {
    if (!condition) throw std::runtime_error("benchmark book mismatch");
}

int64_t elapsed(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}

// One unit on each side of each price. For 2k+1 prices, k+1 units
// cross at k+1. Only the close, including all fills, is timed.
void auction(BookBackend backend, int levels, int repeats) {
    int64_t ns = 0;
    for (int run = -1; run < repeats; ++run) {
        OrderBook book(1, backend, 1, levels);
        book.setAuctionMode(true);
        for (int p = 1; p <= levels; ++p) {
            Order buy(p, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::GTC, p, 1);
            Order sell(p + levels, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, p, 1);
            require(book.addOrder(buy).ok() && book.addOrder(sell).ok());
        }
        auto start = Clock::now();
        auto qty = book.runAuction();
        const auto duration = elapsed(start);
        if (run >= 0) ns += duration;
        book.setAuctionMode(false);
        const int expected = (levels + 1) / 2;
        require(qty == expected && book.referencePriceTicks() == expected &&
                book.stats().trades == static_cast<uint64_t>(expected));
    }
    std::cout << "auction," << levels << ",1," << levels << ',' << repeats << ',' << ns << '\n';
}

// One unit short of the request. Every attempt must leave every peak untouched.
void failedFok(BookBackend backend, int orders) {
    OrderBook book(1, backend, 1, 1);
    for (int id = 1; id <= orders; ++id) {
        Order ask(id, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 1, 4, "", -1, 2);
        require(book.addOrder(ask).ok());
    }
    constexpr int attempts = 4096;
    Order buy(orders + 1, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::FOK, 1, 4 * orders + 1);
    require(book.addOrder(buy).status == ExecStatus::CanceledUnfilled);
    const auto start = Clock::now();
    for (int i = 0; i < attempts; ++i) {
        buy.id++;
        require(book.addOrder(buy).status == ExecStatus::CanceledUnfilled);
    }
    const auto ns = elapsed(start);
    require(book.stats().trades == 0 && book.orderCount() == static_cast<size_t>(orders));
    --buy.quantity;
    require(book.addOrder(buy).filledQty == 4 * orders && book.orderCount() == 0);
    std::cout << "failed_fok," << orders << ",1,1," << attempts << ',' << ns << '\n';
}

// The successful case takes all reserve and pays for queue rotation and fills.
void filledFok(BookBackend backend, int orders) {
    constexpr int repeats = 16;
    int64_t ns = 0;
    for (int trial = -1; trial < repeats; ++trial) {
        OrderBook book(1, backend, 1, 1);
        for (int id = 1; id <= orders; ++id) {
            Order ask(id, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 1, 4, "", -1, 2);
            require(book.addOrder(ask).ok());
        }
        Order buy(orders + 1, "", OrderSide::BUY, OrderType::LIMIT, TimeInForce::FOK, 1, 4 * orders);
        auto start = Clock::now();
        const auto res = book.addOrder(buy);
        const auto duration = elapsed(start);
        if (trial >= 0) ns += duration;
        require(res.filledQty == 4 * orders && book.orderCount() == 0 &&
                book.stats().trades == 2u * static_cast<uint64_t>(orders));
    }
    std::cout << "filled_fok," << orders << ",1,1," << repeats << ',' << ns << '\n';
}

// 1,024 occupied asks. Vary allocated span separately from the gap between
// occupied prices. A sample is a full cancel and re-add of the same limit.
void churn(BookBackend backend, int span, int stride) {
    constexpr int levels = 1024, warmup = 10000, samples = 100000;
    std::mt19937 random(42);
    std::vector<int> ids;
    ids.reserve(warmup + samples);
    for (int i = 0; i < warmup + samples; ++i)
        ids.push_back(1 + static_cast<int>(random() % levels));
    OrderBook book(1, backend, 1, span);
    auto add = [&](int id) {
        Order ask(id, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 1 + (id - 1) * stride, 1);
        require(book.addOrder(ask).status == ExecStatus::Resting);
    };
    for (int id = 1; id <= levels; ++id)
        add(id);
    auto cycle = [&](int id) {
        require(book.cancelOrder(id).ok());
        add(id);
    };
    for (int i = 0; i < warmup; ++i)
        cycle(ids[i]);
    const auto start = Clock::now();
    for (int i = warmup; i < warmup + samples; ++i)
        cycle(ids[i]);
    const auto ns = elapsed(start);
    require(book.orderCount() == levels && book.stats().trades == 0 && book.checkInvariants());
    std::cout << "churn," << levels << ',' << stride << ',' << span << ',' << samples << ',' << ns
              << '\n';
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 2) throw std::invalid_argument("expected map, flat or ladder");
    const std::string mode = argv[1];
    BookBackend backend;
    if (mode == "map")
        backend = BookBackend::MAP;
    else if (mode == "flat")
        backend = BookBackend::FLAT;
    else if (mode == "ladder")
        backend = BookBackend::LADDER;
    else
        throw std::invalid_argument("invalid backend");
    auction(backend, 31, 128);
    auction(backend, 255, 16);
    auction(backend, 2047, 2);
    for (int depth : {16, 256, 4096})
        failedFok(backend, depth);
    for (int depth : {16, 256, 4096})
        filledFok(backend, depth);
    churn(backend, 1024, 1);
    if (backend == BookBackend::LADDER) churn(backend, 1048576, 1);
    churn(backend, 1048576, 1024);
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
