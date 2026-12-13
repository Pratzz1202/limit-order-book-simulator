// Compare the book to an intentionally slow auction that scans the original
// orders at every submitted price and selects each next maker independently.
#include "domain/orderbook.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace {
void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

struct Ticket {
    OrderSide side;
    Price price;
    int remaining, peak;
    int priority = 0;
    int visible = 0;
};

struct Expected {
    Price price = 0;
    int64_t volume = 0;
    int64_t imbalance = 0;
};

Expected bruteForce(const std::vector<Ticket>& orders) {
    Expected best;
    for (const auto& candidate : orders) {
        int64_t demand = 0, supply = 0;
        for (const auto& order : orders) {
            if (order.side == OrderSide::BUY && order.price >= candidate.price)
                demand += order.remaining;
            if (order.side == OrderSide::SELL && order.price <= candidate.price)
                supply += order.remaining;
        }
        const auto volume = std::min(supply, demand);
        const auto imbalance = demand - supply;
        if (std::tuple(volume, -std::abs(imbalance), candidate.price) >
            std::tuple(best.volume, -std::abs(best.imbalance), best.price))
            best = {candidate.price, volume, imbalance};
    }
    return best;
}

int nextMaker(const std::vector<Ticket>& orders, OrderSide side, Price price) {
    int best = -1;
    const bool buy = side == OrderSide::BUY;
    for (int i = 0; i < static_cast<int>(orders.size()); ++i) {
        const auto& o = orders[i];
        if (!o.remaining || o.side != side || (buy ? o.price < price : o.price > price)) continue;
        if (best < 0 || (buy ? o.price > orders[best].price : o.price < orders[best].price) ||
            (o.price == orders[best].price && o.priority < orders[best].priority))
            best = i;
    }
    return best;
}

void compare(BookBackend backend, std::vector<Ticket> orders) {
    OrderBook book(1, backend, 1, 257);
    book.setAuctionMode(true);
    book.setKeepTrades(true);
    int clock = 0;
    for (auto& o : orders) {
        o.priority = ++clock;
        o.visible = o.peak ? o.peak : o.remaining;
        Order command(clock, "", o.side, OrderType::LIMIT, TimeInForce::GTC, o.price, o.remaining, "",
                      -1, o.peak);
        check(book.addOrder(command).ok(), "auction entry rejected");
    }
    const auto expected = bruteForce(orders);
    for (int i = 0; i < 2; ++i) {
        auto quote = book.indicativeAuction();
        check(quote.has_value() == (expected.volume != 0), "wrong crossing status");
        if (quote)
            check(quote->priceTicks == expected.price && quote->matchedQty == expected.volume &&
                      quote->imbalanceQty == expected.imbalance,
                  "incorrect indication");
    }
    check(book.trades().empty() && book.orderCount() == orders.size(), "preview mutated book");
    check(book.runAuction() == expected.volume, "incorrect auction volume");
    book.setAuctionMode(false);
    int64_t total = 0;
    for (const auto& fill : book.trades()) {
        int b = nextMaker(orders, OrderSide::BUY, expected.price);
        int a = nextMaker(orders, OrderSide::SELL, expected.price);
        check(b >= 0 && a >= 0 && b + 1 == fill.buyId && a + 1 == fill.sellId, "wrong maker");
        check(fill.priceTicks == expected.price &&
                  fill.quantity == std::min(orders[b].visible, orders[a].visible),
              "wrong fill");
        total += fill.quantity;
        for (int i : {b, a}) {
            auto& o = orders[i];
            o.remaining -= fill.quantity;
            o.visible -= fill.quantity;
            if (o.remaining > 0 && !o.visible) {
                o.visible = std::min(o.remaining, o.peak);
                o.priority = ++clock;
            }
        }
    }
    check(total == expected.volume && !book.indicativeAuction(), "uncross incomplete");
    check(book.checkInvariants(), "invalid residual book");
    for (int i = 0; i < static_cast<int>(orders.size()); ++i)
        check(book.hasOrder(i + 1) == (orders[i].remaining > 0), "wrong residual order");
}

void suite(BookBackend backend) {
    // Every 0..3 quantity at each of three prices on each side, including an empty book.
    for (int code = 0; code < 4096; ++code) {
        std::vector<Ticket> orders;
        int digits = code;
        for (auto side : {OrderSide::BUY, OrderSide::SELL}) {
            for (Price p : {1, 64, 257}) {
                int size = digits % 4;
                digits /= 4;
                if (size) orders.push_back({side, p, size, 0});
            }
        }
        compare(backend, orders);
    }
    std::mt19937 rng(42);
    for (int trial = 0; trial < 1000; ++trial) {
        std::vector<Ticket> orders;
        for (int i = 0; i < 24; ++i) {
            auto side = rng() % 2 ? OrderSide::BUY : OrderSide::SELL;
            Price price = 61 + rng() % 9;
            int qty = 1 + static_cast<int>(rng() % 15);
            int peak = static_cast<int>(rng() % (qty + 1));
            orders.push_back({side, price, qty, peak});
        }
        compare(backend, orders);
    }
    compare(backend, {{OrderSide::SELL, 1, INT32_MAX, 0},
                      {OrderSide::SELL, 1, 5, 0},
                      {OrderSide::BUY, 2, INT32_MAX, 0},
                      {OrderSide::BUY, 2, 7, 0}});
}
} // namespace

int main() try {
    for (auto backend : {BookBackend::MAP, BookBackend::FLAT, BookBackend::LADDER})
        suite(backend);
    std::cout << "5,097 auction books matched the reference on each backend\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
