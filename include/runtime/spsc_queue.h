#ifndef SPSC_QUEUE_H
#define SPSC_QUEUE_H

#include <atomic>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

template <typename T> class SpscQueue {
public:
    explicit SpscQueue(size_t capacity) { init(capacity); }

    void init(size_t capacity) {
        constexpr size_t kMaxPow2 = (std::numeric_limits<size_t>::max() >> 1) + 1;
        if (capacity > kMaxPow2 || capacity > ring_.max_size())
            throw std::length_error("queue capacity too large");
        if (capacity < 2) capacity = 2;
        capacity_ = nextPow2(capacity);
        if (capacity_ > ring_.max_size()) throw std::length_error("queue capacity too large");
        ring_.resize(capacity_);
        mask_ = capacity_ - 1;
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
        closed_.store(false, std::memory_order_relaxed);
    }

    bool tryPush(T&& item) {
        if (closed_.load(std::memory_order_relaxed)) return false;
        size_t head = head_.load(std::memory_order_relaxed);
        size_t next = (head + 1) & mask_;
        if (next == tail_.load(std::memory_order_acquire)) return false;
        ring_[head] = std::move(item);
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool tryPush(const T& item) {
        if (closed_.load(std::memory_order_relaxed)) return false;
        size_t head = head_.load(std::memory_order_relaxed);
        size_t next = (head + 1) & mask_;
        if (next == tail_.load(std::memory_order_acquire)) return false;
        ring_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool tryPop(T& out) {
        size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return false;
        out = std::move(ring_[tail]);
        tail_.store((tail + 1) & mask_, std::memory_order_release);
        return true;
    }

    void close() { closed_.store(true, std::memory_order_release); }
    bool closed() const { return closed_.load(std::memory_order_acquire); }

private:
    static size_t nextPow2(size_t v) {
        size_t n = 1;
        while (n < v)
            n <<= 1;
        return n;
    }

    // Separate producer and consumer writes to limit false sharing.
    static constexpr size_t kCacheLine = 64;

    std::vector<T> ring_;
    size_t capacity_{0};
    size_t mask_{0};

    alignas(kCacheLine) std::atomic<size_t> head_{0}; // producer writes
    alignas(kCacheLine) std::atomic<size_t> tail_{0}; // consumer writes
    alignas(kCacheLine) std::atomic<bool> closed_{false};
    char pad_[kCacheLine - sizeof(std::atomic<bool>)]{};
};

#endif // SPSC_QUEUE_H
