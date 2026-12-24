#pragma once
#include "clock.h"
#include "venue.h"
#include <algorithm>
#include <array>
#include <optional>

namespace mm {
enum class Action { Keep, Reset, Rejoin, Pull, Unchanged };
struct Delays {
    Time feed = 50'000, entry = 100'000, edit = 100'000, report = 100'000;
};
struct Quote {
    int id = 0, remaining = 0;
    Price price = 0;
    int pending = 0;
};
struct View {
    int inventory = 0;
    Snapshot market;
    std::array<Quote, 2> quotes{};
    std::array<Rank, 2> queues{};
};
struct Admission {
    int side;
    Time time;
    Snapshot delivered;
    std::optional<size_t> firstFill;
};
struct Statistics {
    int accepted = 0, filled = 0, late = 0, requests = 0, rejected = 0, stale = 0, cuts = 0, clamped = 0;
    int canceledBeforeFill = 0;
    Time uptime = 0, gap = -1, firstFill = -1;
    std::vector<Time> waits;
    std::vector<Admission> admissions;
};
class Session {
    struct Live {
        int id = 0;
        Time since = 0;
        bool filled = false;
        size_t admission = 0;
    };
    Delays delays_;
    View view_;
    std::array<Live, 2> live_{};
    bool closing_ = false, settled_ = false;
    int nextRequest_ = 0;
    std::array<Time, 2> gapStart_{-1, -1};
    uint64_t nextReport_ = 0, received_ = 0;
    void report(std::function<void()> apply);
    void fill(Trade trade);
    void closeSide(int s);
    void retire(int s);
    void opened(int s, int id, int qty);
    void check() const;
    void arriveEdit(int s, int id, int token, Action action, int target, Price replacement);
    static size_t index(int s) {
        sideOf(s);
        return s == buy ? 0 : 1;
    }

public:
    Clock clock;
    Venue venue;
    Ledger ledger;
    Statistics stats;
    std::vector<Mark> marks;
    Session(BookBackend backend, Delays delays, int q, int limit, Money initialMid, Fees costs = {});
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    View view() const {
        View delivered = view_;
        for (size_t i = 0; i < 2; ++i)
            if (!delivered.quotes[i].id || delivered.quotes[i].id != delivered.queues[i].id)
                delivered.queues[i] = {};
        return delivered;
    }
    int active(int s) const { return live_[index(s)].id; }
    void seed(int s, Price px, int qty);
    void publish(bool initial = false);
    bool submit(int s, Price px, int qty);
    bool edit(int s, Action action, int target, Price replacement = 0);
    void close();
    void settle();
};
} // namespace mm
