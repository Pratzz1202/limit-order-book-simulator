#ifndef BUFFERED_WRITER_H
#define BUFFERED_WRITER_H

#include <fstream>
#include <stdexcept>
#include <string>

class CsvWriter {
public:
    virtual ~CsvWriter() = default;
    virtual bool open(const std::string& path, const std::string& header = "") = 0;
    virtual bool isOpen() const = 0;
    virtual void writeLine(const std::string& line) = 0;
    virtual void flush() = 0;
    virtual void close() = 0;
};

class BufferedCsvWriter : public CsvWriter {
public:
    BufferedCsvWriter() = default;
    explicit BufferedCsvWriter(size_t flushBytes) : flushBytes_(flushBytes) {}

    bool open(const std::string& path, const std::string& header = "") override {
        path_ = path;
        if (path_.empty()) return false;
        out_.open(path_, std::ios::out);
        if (!out_.is_open()) throw std::runtime_error("cannot open output: " + path);
        if (!header.empty()) {
            out_ << header << "\n";
        }
        return true;
    }

    bool isOpen() const override { return out_.is_open(); }

    void setFlushBytes(size_t bytes) { flushBytes_ = bytes; }

    void writeLine(const std::string& line) override {
        if (!out_.is_open()) return;
        buffer_.append(line);
        buffer_.push_back('\n');
        if (buffer_.size() >= flushBytes_) flush();
    }

    void flush() override {
        if (!out_.is_open()) return;
        if (!buffer_.empty()) {
            out_ << buffer_;
            buffer_.clear();
        }
        out_.flush();
    }

    void close() override {
        if (out_.is_open()) {
            flush();
            out_.close();
        }
    }

    ~BufferedCsvWriter() override { close(); }

private:
    std::string path_;
    std::ofstream out_;
    std::string buffer_;
    size_t flushBytes_{1 << 20}; // default 1MB
};

#endif // BUFFERED_WRITER_H
