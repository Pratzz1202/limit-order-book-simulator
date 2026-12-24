#pragma once
#include "orders.h"
#include <optional>

namespace mm {
enum class Policy { S1, S2, S3, S4, S5, AlwaysKeep, Reset, Filter, Random, Improve, Background };
enum class Command { Idle, Post, Pull, Reprice, Keep, Reset, Rejoin };
struct Instruction {
    Command command = Command::Idle;
    Price price = 0;
    int qty = 0;
    bool operator==(const Instruction&) const = default;
};
struct Decision {
    Instruction order;
    int target = 0;
    bool withheld = false, clipped = false, rounded = false, unknown = false;
};
struct Prices {
    double reservation, halfSpread;
};
Prices reservation(double mid, int inventory, double variance, double seconds, double gamma = .05,
                   double k = 1.5);

// Only completed, delivered one-second changes can enter the rolling window.
class Volatility {
    std::array<double, 60> changes_{};
    size_t next_ = 0, valid_ = 0;
    Money previous_ = 0;
    double sum_ = 0;

public:
    void sample(Money mid);
    std::optional<double> variance() const;
};

class Strategy {
    Policy policy_;
    bool overlay_;
    std::array<bool, 2> reduced_{}, blocked_{};

public:
    Strategy(Policy policy, bool overlay) : policy_(policy), overlay_(overlay) {}
    Decision decide(const View& view, int side, Time remaining, std::optional<double> variance,
                    bool randomBlock);
};
void execute(Session& session, int side, Instruction order);
} // namespace mm
