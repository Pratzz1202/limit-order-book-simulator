#ifndef THREAD_SAFE_WRITER_H
#define THREAD_SAFE_WRITER_H

#include "io/buffered_writer.h"
#include <memory>
#include <mutex>

class ThreadSafeCsvWriter : public CsvWriter {
public:
    explicit ThreadSafeCsvWriter(std::unique_ptr<CsvWriter> inner) : inner_(std::move(inner)) {}

    bool open(const std::string& path, const std::string& header = "") override {
        std::lock_guard<std::mutex> lock(mu_);
        return inner_ ? inner_->open(path, header) : false;
    }

    bool isOpen() const override {
        std::lock_guard<std::mutex> lock(mu_);
        return inner_ ? inner_->isOpen() : false;
    }

    void writeLine(const std::string& line) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (inner_) inner_->writeLine(line);
    }

    void flush() override {
        std::lock_guard<std::mutex> lock(mu_);
        if (inner_) inner_->flush();
    }

    void close() override {
        std::lock_guard<std::mutex> lock(mu_);
        if (inner_) inner_->close();
    }

private:
    std::unique_ptr<CsvWriter> inner_;
    mutable std::mutex mu_;
};

#endif // THREAD_SAFE_WRITER_H
