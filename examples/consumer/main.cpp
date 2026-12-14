#include <app/engine.h>
#include <iostream>

int main() {
    MatchingEngine engine({}, {});
    engine.setKeepTrades(true);
    auto maker = engine.processLine("09:30:00 LIMIT SELL 100.05 3 id=7");
    auto taker = engine.processLine("09:30:01 MARKET BUY 2 id=8");
    if (maker.status != EventStatus::ACK || taker.status != EventStatus::ACK || taker.filledQty != 2)
        return 1;

    auto* book = engine.findBook("DEFAULT");
    if (!book || !book->checkInvariants() || book->trades().size() != 1) return 1;
    const auto& trade = book->trades().front();
    if (trade.priceTicks != 10005 || trade.sellId != 7 || trade.buyId != 8) return 1;
    std::cout << trade.quantity << " shares at " << trade.priceTicks << " ticks\n";
}
