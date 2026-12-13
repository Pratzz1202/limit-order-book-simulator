// Does reflecting every bid into an ask reflect the auction price?
#include "domain/orderbook.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
constexpr Price center = 100;
using Sizes = std::array<int, 6>; // bids at 99, 100, 101 then asks at those prices

void submit(OrderBook& book, OrderSide side, Price price, int size) {
    Order order(0, "", side, OrderType::LIMIT, TimeInForce::GTC, price, size);
    if (!book.addOrder(order).ok()) throw std::runtime_error("auction entry rejected");
}

std::optional<OrderBook::AuctionMatch> preview(const Sizes& sizes, bool mirror) {
    OrderBook book(1);
    book.setAuctionMode(true);
    for (size_t i = 0; i < sizes.size(); ++i) {
        if (sizes[i] == 0) continue;
        auto side = ((i < 3) != mirror) ? OrderSide::BUY : OrderSide::SELL;
        const Price offset = static_cast<Price>(i % 3) - 1;
        submit(book, side, center + (mirror ? -offset : offset), sizes[i]);
    }
    return book.indicativeAuction();
}

void reflectBooks() {
    int crossed = 0;
    std::array<int, 3> gaps{};
    int64_t priceSum = 0;
    for (int code = 0; code < 4096; ++code) {
        Sizes sizes{};
        int value = code;
        for (auto& qty : sizes) {
            qty = value % 4;
            value /= 4;
        }
        const auto original = preview(sizes, false);
        const auto mirror = preview(sizes, true);
        if (original.has_value() != mirror.has_value()) throw std::logic_error("asymmetric crossing");
        if (!original) continue;
        if (original->matchedQty != mirror->matchedQty ||
            std::abs(original->imbalanceQty) != std::abs(mirror->imbalanceQty))
            throw std::logic_error("asymmetric volume or absolute imbalance");
        // Inverting the chosen price of the reflection selects the lowest tied price.
        const auto low = 2 * center - mirror->priceTicks;
        const auto width = original->priceTicks - low;
        if (width < 0 || width > 2) throw std::logic_error("unexpected price tie");
        ++gaps[static_cast<size_t>(width)];
        priceSum += original->priceTicks;
        ++crossed;
    }
    std::cout << "books,crossed,unique,one_tick_ties,two_tick_ties,mean_offset_ticks\n"
              << "4096," << crossed << ',' << gaps[0] << ',' << gaps[1] << ',' << gaps[2] << ','
              << static_cast<double>(priceSum - center * crossed) / crossed << '\n';
}

void addedDemand() {
    std::cout << "\nextra_buy_qty,price_ticks,matched_qty,imbalance_qty\n";
    for (int extra = 0; extra <= 8; ++extra) {
        Sizes sizes{3, 4, 1 + extra, 2, 4, 5};
        const auto result = preview(sizes, false).value();
        std::cout << extra << ',' << result.priceTicks << ',' << result.matchedQty << ','
                  << result.imbalanceQty << '\n';
    }
}
} // namespace

int main() {
    reflectBooks();
    addedDemand();
}
