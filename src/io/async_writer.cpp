#include "io/async_writer.h"
#include <chrono>
#include <thread>

AsyncCsvWriter::AsyncCsvWriter(size_t flushBytes, size_t capacity)
    : sink_(flushBytes), capacity_(capacity) {}

size_t AsyncCsvWriter::nextPow2(size_t v) {
    if (v < 2) return 2;
    --v;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
#if SIZE_MAX > UINT32_MAX
    v |= v >> 32;
#endif
    return v + 1;
}

bool AsyncCsvWriter::open(const std::string& path, const std::string& header) {
    if (opened_.load(std::memory_order_acquire)) return sink_.isOpen();
    if (!sink_.open(path, header)) return false;

    if (capacity_ > ring_.max_size()) throw std::length_error("async capacity too large");
    size_t cap = nextPow2(capacity_);
    ring_.assign(cap, std::string());
    mask_ = cap - 1;
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
    stop_.store(false, std::memory_order_relaxed);
    flushReq_.store(0, std::memory_order_relaxed);
    flushAck_.store(0, std::memory_order_relaxed);
    opened_.store(true, std::memory_order_release);

    worker_ = std::thread([this]() { workerLoop(); });
    return true;
}

bool AsyncCsvWriter::isOpen() const {
    return opened_.load(std::memory_order_acquire);
}

void AsyncCsvWriter::writeLine(const std::string& line) {
    if (!opened_.load(std::memory_order_acquire)) return;
    for (;;) {
        size_t tail = tail_.load(std::memory_order_relaxed);
        size_t next = (tail + 1) & mask_;
        size_t head = head_.load(std::memory_order_acquire);
        if (next != head) {
            ring_[tail].assign(line); // reuses the slot's existing capacity
            tail_.store(next, std::memory_order_release);
            return;
        }
        if (stop_.load(std::memory_order_relaxed)) return;
        std::this_thread::yield();
    }
}

void AsyncCsvWriter::flush() {
    if (!opened_.load(std::memory_order_acquire)) return;
    uint64_t target = flushReq_.fetch_add(1, std::memory_order_acq_rel) + 1;
    while (flushAck_.load(std::memory_order_acquire) < target) {
        if (stop_.load(std::memory_order_relaxed)) break;
        std::this_thread::yield();
    }
}

void AsyncCsvWriter::close() {
    if (!opened_.load(std::memory_order_acquire)) return;
    stop_.store(true, std::memory_order_release);
    if (worker_.joinable()) worker_.join();
    sink_.close();
    opened_.store(false, std::memory_order_release);
}

void AsyncCsvWriter::workerLoop() {
    for (;;) {
        size_t head = head_.load(std::memory_order_relaxed);
        size_t tail = tail_.load(std::memory_order_acquire);

        if (head == tail) {
            if (stop_.load(std::memory_order_acquire)) break;
            uint64_t req = flushReq_.load(std::memory_order_acquire);
            uint64_t ack = flushAck_.load(std::memory_order_relaxed);
            if (req > ack && head == tail_.load(std::memory_order_acquire)) {
                sink_.flush();
                flushAck_.store(req, std::memory_order_release);
            }
            std::this_thread::yield();
            continue;
        }

        // Reuse each slot’s capacity after the writer consumes its line.
        sink_.writeLine(ring_[head]);
        ring_[head].clear();
        head_.store((head + 1) & mask_, std::memory_order_release);
    }

    // Drain any remaining items before exit
    while (true) {
        size_t head = head_.load(std::memory_order_relaxed);
        size_t tail = tail_.load(std::memory_order_acquire);
        if (head == tail) break;
        sink_.writeLine(ring_[head]);
        ring_[head].clear();
        head_.store((head + 1) & mask_, std::memory_order_release);
    }
    sink_.flush();
    flushAck_.store(flushReq_.load(std::memory_order_acquire), std::memory_order_release);
}
