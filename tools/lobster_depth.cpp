// Replay one bounded window of occupied price levels. The first row seeds the
// window. Import a newly exposed tail only after checking all predictable levels.
#include "domain/orderbook.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
constexpr size_t depth = 10;
constexpr int64_t scale = 10000;
// Ask, bid in file order. Only the live side can temporarily shrink to nine.
using Snapshot = std::array<std::array<BookLevel, depth>, 2>;
using LiveBook = std::array<std::vector<BookLevel>, 2>;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

int64_t number(std::string_view field) {
    int64_t value{};
    const auto* end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, value);
    require(result.ec == std::errc{} && result.ptr == end, "invalid integer");
    return value;
}

int64_t timeNs(std::string_view field) {
    require(!field.empty() && field.front() != '-', "invalid time");
    const auto dot = field.find('.');
    const auto sec = number(field.substr(0, dot));
    require(sec >= 0 && sec < 86400, "time outside trading day");
    int64_t fraction = 0;
    if (dot != field.npos) {
        const auto digits = field.substr(dot + 1);
        require(!digits.empty() && digits.size() <= 9 && digits.front() != '-',
                "invalid fractional time");
        fraction = number(digits);
        for (size_t i = digits.size(); i < 9; ++i)
            fraction *= 10;
    }
    return sec * 1000000000 + fraction;
}

template <size_t N> std::array<int64_t, N> parse(std::string_view row, bool message) {
    if (row.ends_with('\r')) row.remove_suffix(1);
    std::array<int64_t, N> fields{};
    for (size_t i = 0; i < N; ++i) {
        const auto pos = row.find(',');
        require((pos == row.npos) == (i + 1 == N), "wrong column count");
        const auto value = row.substr(0, pos);
        fields[i] = message && i == 0 ? timeNs(value) : number(value);
        if (pos != row.npos) row.remove_prefix(pos + 1);
    }
    return fields;
}

bool validSize(int64_t n) {
    return n > 0 && n <= std::numeric_limits<int>::max();
}

using Message = std::array<int64_t, 6>;

Snapshot reference(std::string_view row) {
    const auto fields = parse<4 * depth>(row, false);
    Snapshot result;
    for (size_t side = 0; side < 2; ++side) {
        for (size_t level = 0; level < depth; ++level) {
            const size_t i = level * 4 + side * 2;
            const auto px = fields[i], qty = fields[i + 1];
            require(validSize(px) && validSize(qty), "expected ten occupied levels in range");
            if (level > 0) {
                const Price previous = result[side][level - 1].priceTicks;
                require(side ? px < previous : px > previous, "unsorted reference levels");
            }
            result[side][level] = {px, qty};
        }
    }
    require(result[1][0].priceTicks < result[0][0].priceTicks, "crossed reference");
    return result;
}

struct Capture : BookEventSink {
    LiveBook state;
    size_t depthWanted() const override { return depth; }
    void onTrade(const TradeEvent&) override { throw std::runtime_error("unexpected crossing"); }
    void onQuote(const QuoteEvent& q) override {
        state[0].assign(q.asks, q.asks + q.askDepth);
        state[1].assign(q.bids, q.bids + q.bidDepth);
    }
};

// A single synthetic order represents each displayed price. A passive,
// uncrossed book has at most one side at any price, so its price is a unique ID.
void insert(OrderBook& book, size_t side, BookLevel level) {
    Order o(static_cast<int>(level.priceTicks), "", side ? OrderSide::BUY : OrderSide::SELL,
            OrderType::LIMIT, TimeInForce::GTC, level.priceTicks, static_cast<int>(level.qty));
    require(book.addOrder(o).status == ExecStatus::Resting, "cannot insert level");
}

void cancel(OrderBook& book, Price px) {
    require(book.cancelOrder(static_cast<int>(px)).ok(), "cannot remove level");
}

void apply(OrderBook& book, const LiveBook& state, const Message& msg) {
    const auto [time, type, id, qty, price, direction] = msg;
    if (type == 5) return; // hidden execution has no displayed effect
    const size_t side = direction == 1;
    const auto& levels = state[side];
    require(type != 4 || price == levels.front().priceTicks, "visible execution away from best price");
    auto it = std::find_if(levels.begin(), levels.end(),
                           [price](BookLevel level) { return level.priceTicks == price; });
    if (it == levels.end()) {
        require(type == 1, "reduction outside known window");
        const auto opposite = state[1 - side].front().priceTicks;
        require(side ? price < opposite : price > opposite, "unexpected crossing");
        const auto last = levels.back().priceTicks;
        require(side ? price > last : price < last, "add outside visible depth");
        insert(book, side, {price, qty});
        cancel(book, last);
        return;
    }
    const auto remaining = it->qty + (type == 1 ? qty : -qty);
    require(remaining >= 0, "reduction exceeds level");
    if (remaining == 0) {
        require(type != 2, "partial cancellation removes entire level");
        cancel(book, price);
    } else {
        require(validSize(remaining), "level size outside aggregate order range");
        require(book.modifyOrder(static_cast<int>(price), price, static_cast<int>(remaining)).ok(),
                "cannot resize level");
    }
}

void compare(const LiveBook& actual, const Snapshot& expected) {
    for (size_t s = 0; s < 2; ++s) {
        for (size_t i = 0; i < actual[s].size(); ++i) {
            const auto x = actual[s][i], y = expected[s][i];
            if (x.priceTicks != y.priceTicks || x.qty != y.qty)
                throw std::runtime_error(
                    std::string(s ? "bid" : "ask") + " level " + std::to_string(i + 1) + " expected " +
                    std::to_string(y.priceTicks) + " x " + std::to_string(y.qty) + ", got " +
                    std::to_string(x.priceTicks) + " x " + std::to_string(x.qty));
        }
    }
}

void replay(std::istream& messages, std::istream& books, OrderBook& book, const LiveBook& state) {
    std::string m, b;
    size_t rows = 0, imported = 0, checked = 0, ties = 0;
    int64_t lastTime = -1;
    std::array<size_t, 6> counts{};
    while (std::getline(messages, m)) {
        ++rows;
        try {
            auto msg = parse<6>(m, true);
            const auto [time, type, id, qty, price, direction] = msg;
            require(time >= lastTime, "time went backwards");
            require(type >= 1 && type <= 5, "expected an event of type 1 through 5");
            require((id > 0 || (id == 0 && type == 5)) && validSize(qty) && validSize(price) &&
                        (direction == -1 || direction == 1),
                    "invalid message");
            ++counts[static_cast<size_t>(type)];
            ties += time == lastTime;
            lastTime = time;
            require(bool(std::getline(books, b)), "missing reference row");
            if (rows == 1) {
                const Snapshot expected = reference(b);
                for (size_t s = 0; s < 2; ++s)
                    for (auto level : expected[s])
                        insert(book, s, level);
                require(state[0].size() == depth && state[1].size() == depth, "incomplete seed");
                compare(state, expected);
                continue;
            }
            const size_t side = direction == 1;
            const Price boundary = state[side].back().priceTicks;
            apply(book, state, msg);
            const Snapshot expected = reference(b);
            const auto known = state[0].size() + state[1].size();
            require(known == depth * 2 || known + 1 == depth * 2, "bad window size");
            compare(state, expected);
            checked += known;
            if (known < depth * 2) {
                require(state[side].size() == depth - 1 && (type == 3 || type == 4), "unexpected gap");
                const auto tail = expected[side].back();
                require(side ? tail.priceTicks < boundary : tail.priceTicks > boundary,
                        "exposed level inside previous window");
                insert(book, side, tail);
                ++imported;
            }
            require(book.orderCount() == depth * 2 && state[0].size() == depth &&
                        state[1].size() == depth,
                    "incomplete window");
        } catch (const std::exception& ex) {
            throw std::runtime_error("row " + std::to_string(rows) + ": " + ex.what());
        }
    }
    require(messages.eof() && !messages.bad() && rows >= 2, "incomplete message input");
    require(!std::getline(books, b) && books.eof() && !books.bad(), "extra rows or read error");
    require(book.checkInvariants(), "invalid final book");
    std::cout << "rows=" << rows << " transitions=" << rows - 1 << " checked_levels=" << checked
              << " imported_tails=" << imported << " equal_times=" << ties;
    for (size_t i = 1; i <= 5; ++i)
        std::cout << " type" << i << '=' << counts[i];
    std::cout << '\n';
}
} // namespace

int main(int argc, char** argv) try {
    if (argc < 3 || (argc > 4 && argc != 6))
        throw std::runtime_error("usage: lobster_depth messages.csv book.csv [map|flat|ladder MIN MAX]");
    const std::string_view mode = argc > 3 ? argv[3] : "map";
    require((argc == 6 && mode == "ladder") || (argc <= 4 && (mode == "flat" || mode == "map")),
            "invalid backend or ladder bounds");
    const auto backend = mode == "ladder" ? BookBackend::LADDER
                         : mode == "flat" ? BookBackend::FLAT
                                          : BookBackend::MAP;
    std::ifstream messages(argv[1]), books(argv[2]);
    require(messages.is_open() && books.is_open(), "input file unavailable");
    Capture capture;
    OrderBook book(scale, backend, argc == 6 ? number(argv[4]) : 0, argc == 6 ? number(argv[5]) : 0);
    book.setEventSink(capture);
    replay(messages, books, book, capture.state);
} catch (const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
}
