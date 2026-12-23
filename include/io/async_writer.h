#ifndef ASYNC_WRITER_H
#define ASYNC_WRITER_H

#include "io/buffered_writer.h"
#include <atomic>
#include <cstddef>
#include <string>
#include <thread>
#include <vector>

class AsyncCsvWriter : public CsvWriter {
public:
    AsyncCsvWriter() = default;
    explicit AsyncCsvWriter(size_t flushBytes, size_t capacity = 1 << 16);

    bool open(const std::string& path, const std::string& header = "") override;
    bool isOpen() const override;
    void writeLine(const std::string& line) override;
    void flush() override;
    void close() override;

    ~AsyncCsvWriter() override { close(); }

private:
    void workerLoop();
    static size_t nextPow2(size_t v);

#if defined(__aarch64__) || defined(__APPLE__)
    static constexpr size_t kCacheLine = 128;
#else
    static constexpr size_t kCacheLine = 64;
#endif

    BufferedCsvWriter sink_;
    std::thread worker_;
    std::vector<std::string> ring_;
    size_t mask_{0};
    size_t capacity_{1 << 16};

    // Same false-sharing separation as SpscQueue: head_ is the I/O thread's,
    // tail_ is the producer's. Each side caches the opposite index locally.
    alignas(kCacheLine) std::atomic<size_t> head_{0};
    size_t cachedTail_{0};
    alignas(kCacheLine) std::atomic<size_t> tail_{0};
    size_t cachedHead_{0};
    alignas(kCacheLine) std::atomic<bool> stop_{false};
    std::atomic<bool> opened_{false};
    std::atomic<uint64_t> flushReq_{0};
    std::atomic<uint64_t> flushAck_{0};
};

#endif // ASYNC_WRITER_H
