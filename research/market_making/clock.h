#pragma once
#include "ledger.h"
#include <functional>
#include <limits>
#include <queue>
#include <tuple>
#include <utility>

namespace mm {
enum class Phase { External, Arrival, Report, Feed, Decision };
class Clock {
    using Task = std::function<void()>;
    struct Event {
        Time time;
        unsigned round;
        Phase phase;
        uint64_t sequence;
        Task task;
        auto key() const { return std::tie(time, round, phase, sequence); }
        bool operator<(const Event& other) const { return key() > other.key(); }
    };
    std::priority_queue<Event> events_;
    Time now_ = 0;
    unsigned round_ = 0;
    Phase phase_ = Phase::External;
    uint64_t sequence_ = 0;

public:
    Time now() const { return now_; }
    void at(Time t, Phase phase, Task task) {
        require(t >= now_, "event scheduled in past");
        auto round = t == now_ ? round_ + unsigned(phase < phase_) : 0U;
        events_.push({t, round, phase, sequence_++, std::move(task)});
    }
    void after(Time delay, Phase phase, Task task) {
        require(delay >= 0 && delay <= std::numeric_limits<Time>::max() - now_, "invalid delay");
        at(now_ + delay, phase, std::move(task));
    }
    void run(Time until) {
        require(until >= now_, "clock time reversal");
        while (!events_.empty() && events_.top().time <= until) {
            auto e = events_.top();
            events_.pop();
            now_ = e.time;
            round_ = e.round;
            phase_ = e.phase;
            e.task();
        }
        if (until > now_) {
            round_ = 0;
            phase_ = Phase::External;
        }
        now_ = until;
    }
};
} // namespace mm
