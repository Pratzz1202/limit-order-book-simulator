// Direct, single-threaded API. Count C++ heap requests in a separate untimed pass.
#include "domain/orderbook.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
struct Counts {
    size_t calls{}, bytes{};
};
Counts* tracking = nullptr;
void* allocate(size_t n, size_t alignment = 0) {
    void* p = nullptr;
    if (!alignment)
        p = std::malloc(std::max(n, size_t{1}));
    else if (posix_memalign(&p, std::max(alignment, sizeof(void*)), std::max(n, size_t{1})))
        p = nullptr;
    if (!p) throw std::bad_alloc();
    if (tracking) {
        ++tracking->calls;
        tracking->bytes += n;
    }
    return p;
}
} // namespace
void* operator new(size_t n) {
    return allocate(n);
}
void* operator new[](size_t n) {
    return allocate(n);
}
void* operator new(size_t n, std::align_val_t a) {
    return allocate(n, static_cast<size_t>(a));
}
void* operator new[](size_t n, std::align_val_t a) {
    return allocate(n, static_cast<size_t>(a));
}
void operator delete(void* p) noexcept {
    std::free(p);
}
void operator delete[](void* p) noexcept {
    std::free(p);
}
void operator delete(void* p, size_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, size_t) noexcept {
    std::free(p);
}
void operator delete(void* p, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete(void* p, size_t, std::align_val_t) noexcept {
    std::free(p);
}
void operator delete[](void* p, size_t, std::align_val_t) noexcept {
    std::free(p);
}

namespace {
using Clock = std::chrono::steady_clock;
constexpr int samples = 131072;
enum class Work { Resize, Replace, Fill };

void require(bool condition) {
    if (!condition) throw std::runtime_error("unexpected book state");
}

void trial(int size, Work work, bool random, bool reserved) {
    std::vector<int> ids(size);
    std::iota(ids.begin(), ids.end(), 1);
    std::mt19937 rng(314159);
    if (random) std::shuffle(ids.begin(), ids.end(), rng);
    std::vector<int64_t> latency(samples);
    Counts setup, steady;
    for (bool count : {true, false}) {
        tracking = count ? &setup : nullptr;
        OrderBook book(100, BookBackend::LADDER, 10000, 10000, 0, reserved ? size : 0);
        for (int id = 1; id <= size; ++id) {
            Order a(id, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 100000);
            require(book.addOrder(a).status == ExecStatus::Resting);
        }
        tracking = nullptr;
        const int warmup = size;
        for (int i = 0; i < warmup + samples; ++i) {
            int id = ids[i % size];
            Order ask(id, "", OrderSide::SELL, OrderType::LIMIT, TimeInForce::GTC, 10000, 100000);
            Order buy(size + i + 1, "", OrderSide::BUY, OrderType::MARKET, TimeInForce::IOC, 0, 100000);
            if (count && i == warmup) tracking = &steady;
            const auto start = count ? Clock::time_point{} : Clock::now();
            if (work == Work::Resize) {
                require(book.modifyOrder(id, 10000, 99999 - i / size).ok());
            } else {
                if (work == Work::Fill)
                    require(book.addOrder(buy).filledQty == 100000);
                else
                    require(book.cancelOrder(id).ok());
                require(book.addOrder(ask).status == ExecStatus::Resting);
            }
            if (!count && i >= warmup)
                latency[i - warmup] =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
        }
        tracking = nullptr;
        require(book.orderCount() == static_cast<size_t>(size) && book.checkInvariants());
    }
    std::sort(latency.begin(), latency.end());
    auto pct = [&](int p) { return latency[(samples * p + 999) / 1000 - 1]; };
    std::cout << size << ','
              << (work == Work::Resize ? "reduce"
                  : work == Work::Fill ? "fill_add"
                                       : "cancel_add")
              << ',' << (random ? "shuffled" : "sequential") << ',' << reserved << ',' << setup.bytes
              << ',' << steady.calls << ',' << steady.bytes << ','
              << std::accumulate(latency.begin(), latency.end(), 0.0) / samples << ',' << pct(500) << ','
              << pct(990) << ',' << pct(999) << ',' << latency.back() << '\n';
}
} // namespace

int main() {
    std::cout << "live,work,access,reserved,setup_bytes,allocations,bytes,mean_ns,p50_ns,p99_ns,p999_ns,"
                 "max_ns\n";
    for (int size : {256, 65536}) {
        for (bool random : {false, true}) {
            trial(size, Work::Resize, random, true);
            trial(size, Work::Replace, random, true);
        }
        trial(size, Work::Fill, false, true);
        trial(size, Work::Replace, true, false);
    }
}
