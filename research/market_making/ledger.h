#pragma once
#include <array>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace mm {
using Time = int64_t;  // nanoseconds
using Money = int64_t; // $0.00001
constexpr Time second = 1'000'000'000;
constexpr Money cent = 1000;
constexpr std::array<Time, 3> horizons{second, 5 * second, 10 * second};

inline void require(bool ok, const char* why) {
    if (!ok) throw std::logic_error(why);
}

struct Fees {
    Money maker = 0, taker = 300;
}; // signed cost per share
enum class Role { Maker, Taker, Exit };
struct Fill {
    Time time;
    int shares; // signed
    Money price;
    Money reference;
    Role role;
};
struct Horizon {
    int shares = 0;
    Money gross = 0, edge = 0;
};

class Ledger {
public:
    Ledger(int initial, int limit, Money midpoint, Fees costs);
    void advance(Time t);
    void mark(Time t, Money midpoint);
    void fill(Time t, int shares, Money execution, Role role);
    Money equity() const;
    int position() const { return q_; }
    int limit() const { return limit_; }
    Money cash() const { return cash_; }
    Money reference() const { return mid_; }

    Money makerEdge = 0, takerEdge = 0, exitEdge = 0, mtm = 0, fees = 0, drawdown = 0;
    int peak = 0;
    int64_t inventoryNs = 0, absoluteNs = 0, squareNs = 0;
    Time capNs = 0, highNs = 0, invalidNs = 0;
    std::vector<Fill> fills;

private:
    int q_, limit_;
    Fees costs_;
    Money mid_, cash_, high_ = 0;
    Time last_ = 0;
    bool valid_ = true;
    void check();
};

// Zero denotes an invalid external midpoint. Quotes on the horizon belong to it.
struct Mark {
    Time time;
    Money mid;
};
std::array<Horizon, 3> markouts(const std::vector<Fill>& fills, const std::vector<Mark>& marks,
                                Time end);
} // namespace mm
