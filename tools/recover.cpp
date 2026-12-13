// Create an immutable replay directory. The seal is published last.
#include "app/checkpoint.h"
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

namespace {
namespace fs = std::filesystem;
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    require(in.is_open(), "missing recovery file");
    const auto n = fs::file_size(path);
    require(n <= static_cast<uintmax_t>(std::numeric_limits<std::streamsize>::max()), "file too large");
    std::string data(n, '\0');
    in.read(data.data(), static_cast<std::streamsize>(n));
    require(in.good() && in.peek() == EOF && !in.bad(), "recovery file changed or unreadable");
    return data;
}

void writeFile(const fs::path& path, const std::string& data) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path, std::ios::binary);
    out << data;
    out.close();
}

struct Digest : CsvWriter {
    uint64_t hash = Checkpoint::checksum("");
    bool open(const std::string&, const std::string&) override { return true; }
    bool isOpen() const override { return true; }
    void writeLine(const std::string& row) override {
        hash = Checkpoint::checksum("\n", Checkpoint::checksum(row, hash));
    }
    void flush() override {}
    void close() override {}
};

struct Trace {
    Digest events, quotes, trades;
    void attach(MatchingEngine& e) {
        e.setEventsCsvWriter(&events);
        e.setQuotesCsvWriter(&quotes);
        e.setTradesCsvWriter(&trades);
    }
};

std::string seal(const MatchingEngine& engine, const Trace& suffix, uint64_t journalHash,
                 uint64_t snapshotHash) {
    std::ostringstream out;
    out << "replay1 snapshot=" << snapshotHash << " journal=" << journalHash
        << " lines=" << engine.stats().totalEvents
        << " state=" << Checkpoint::checksum(Checkpoint::save(engine))
        << " events=" << suffix.events.hash << " quotes=" << suffix.quotes.hash
        << " trades=" << suffix.trades.hash << '\n';
    return out.str();
}

// A tail record includes its input sequence. Empty lines and rejects advance it too.
uint64_t replay(MatchingEngine& engine, std::istream& in, std::ostream* journal) {
    std::string line;
    uint64_t hash = Checkpoint::checksum("");
    while (std::getline(in, line)) {
        auto prefix = std::to_string(engine.stats().totalEvents + 1) + ' ';
        if (journal) {
            *journal << prefix << line << '\n';
        } else {
            require(!in.eof() && line.starts_with(prefix), "incomplete or out-of-sequence journal");
            line.erase(0, prefix.size());
        }
        hash =
            Checkpoint::checksum("\n", Checkpoint::checksum(line, Checkpoint::checksum(prefix, hash)));
        engine.processLine(line);
    }
    require(in.eof() && !in.bad(), "journal read failed");
    return hash;
}

void record(MatchingEngine& engine, Trace& output, const fs::path& feed, std::string_view cut,
            const fs::path& dir) {
    uint64_t split{};
    auto end = cut.data() + cut.size();
    const auto parsed = std::from_chars(cut.data(), end, split);
    require(parsed.ec == std::errc{} && parsed.ptr == end, "invalid checkpoint line");
    std::ifstream in(feed, std::ios::binary);
    require(in.is_open(), "cannot open feed");
    output.attach(engine);
    std::string line;
    for (uint64_t n = 0; n < split; ++n) {
        require(bool(std::getline(in, line)), "checkpoint past input");
        engine.processLine(line);
    }
    const auto snapshot = Checkpoint::save(engine);
    require(fs::create_directory(dir), "destination already exists");
    writeFile(dir / "snapshot", snapshot);
    output = {};
    std::ofstream journal;
    journal.exceptions(std::ios::failbit | std::ios::badbit);
    journal.open(dir / "journal", std::ios::binary);
    const auto hash = replay(engine, in, &journal);
    journal.close();
    const auto expected = seal(engine, output, hash, Checkpoint::checksum(snapshot));
    writeFile(dir / "seal.tmp", expected);
    fs::rename(dir / "seal.tmp", dir / "seal");
    std::cout << expected;
}

std::unique_ptr<MatchingEngine> resume(const fs::path& dir, Trace& output, bool report) {
    const auto expected = readFile(dir / "seal");
    const auto snapshot = readFile(dir / "snapshot");
    auto engine = Checkpoint::load(snapshot, {}, {});
    output.attach(*engine);
    std::ifstream journal(dir / "journal", std::ios::binary);
    require(journal.is_open(), "missing journal");
    const auto hash = replay(*engine, journal, nullptr);
    auto actual = seal(*engine, output, hash, Checkpoint::checksum(snapshot));
    require(actual == expected, "journal, output or final state mismatch");
    if (report) std::cout << actual;
    return engine;
}
} // namespace

int main(int argc, char** argv) try {
    Trace output;
    if (argc == 5 && std::string_view(argv[1]) == "record") {
        MatchingEngine engine({}, {});
        record(engine, output, argv[2], argv[3], argv[4]);
    } else if (argc == 3 && std::string_view(argv[1]) == "resume") {
        resume(argv[2], output, true);
    } else if (argc == 5 && std::string_view(argv[1]) == "extend") {
        auto engine = resume(argv[2], output, false);
        record(*engine, output, argv[3], "0", argv[4]);
    } else {
        throw std::runtime_error(
            "usage: orderbook_recover record FEED LINE NEW_DIR | resume DIR | extend DIR FEED NEW_DIR");
    }
} catch (const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
}
