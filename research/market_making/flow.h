#pragma once
#include "orders.h"

namespace mm {
constexpr Time cutoff = second, exitTime = 1'050'000'000, endTime = exitTime + 10 * second;
enum class Regime { Calm, Volatile, Up, Down };
enum class Kind { Add, Cancel, Take, Refresh, Pick, Jump };
struct Event {
    Time t;
    Kind kind;
    int sign = 0;
    int qty = 0;
    Price px = 0;
    int id = 0;
    uint64_t choice = 0;
    bool publish = true; // Mark only the completed refresh, including in fixed replay.
};
using Tape = std::vector<Event>;
struct Flow {
    Venue& venue;
    int side;
    Price fairBid = 10000;
    int next = 0, missing = 0, crossed = 0;
    Tape* record = nullptr;
    void seed(Session* session, int ahead);
    void apply(const Event& event);
    void refresh(Time t);
};
Tape shocks(unsigned seed, Regime regime, int side, bool adverse, Time until = endTime);
Tape fixedTape(const Tape& events, int side, int ahead);
struct Result {
    Ledger ledger;
    Statistics stats;
    std::array<Horizon, 3> horizons;
    int missing, crossed, gapTakers;
};
Result episode(BookBackend backend, Delays delays, Fees fees, const Tape& events, int side, int ahead,
               int inventory, Action action);
} // namespace mm
