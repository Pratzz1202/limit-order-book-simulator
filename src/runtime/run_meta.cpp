#include "runtime/run_meta.h"
#include "build_revision.h"

#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <string>
#include <thread>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

#if defined(__clang__)
static constexpr const char* kCompilerId = "clang " __clang_version__;
#elif defined(__GNUC__)
static constexpr const char* kCompilerId = "gcc " __VERSION__;
#elif defined(_MSC_VER)
static constexpr const char* kCompilerId = "msvc";
#else
static constexpr const char* kCompilerId = "unknown";
#endif

static std::string cpuModel() {
#if defined(__APPLE__)
    char buf[256];
    size_t len = sizeof(buf);
    if (sysctlbyname("machdep.cpu.brand_string", buf, &len, nullptr, 0) == 0) return buf;
#elif defined(__linux__)
    std::ifstream in("/proc/cpuinfo");
    std::string line;
    while (std::getline(in, line)) {
        const std::string key = "model name";
        if (line.rfind(key, 0) == 0) {
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                size_t s = line.find_first_not_of(" \t", colon + 1);
                if (s != std::string::npos) return line.substr(s);
            }
        }
    }
#endif
    return "unknown";
}

static std::string readFileTrim(const std::string& path) {
    std::ifstream in(path);
    if (!in) return {};
    std::string s;
    std::getline(in, s);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    return s;
}

static std::filesystem::path findGitDir() {
    std::error_code ec;
    auto dir = std::filesystem::current_path(ec);
    if (ec) return {};
    while (!dir.empty()) {
        auto candidate = dir / ".git";
        if (std::filesystem::exists(candidate, ec)) {
            if (std::filesystem::is_directory(candidate, ec)) return candidate;
            // Handle worktrees/submodules where .git is a file containing "gitdir: <path>".
            std::string line = readFileTrim(candidate.string());
            if (line.rfind("gitdir:", 0) == 0) {
                std::string p = line.substr(7);
                while (!p.empty() && p.front() == ' ')
                    p.erase(p.begin());
                std::filesystem::path gp(p);
                return gp.is_absolute() ? gp : (dir / gp);
            }
        }
        auto parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return {};
}

static std::string gitCommitHash() {
    const auto gitDir = findGitDir();
    if (gitDir.empty()) return "unknown";
    std::string head = readFileTrim((gitDir / "HEAD").string());
    if (head.rfind("ref:", 0) == 0) {
        std::string ref = head.substr(4);
        while (!ref.empty() && ref.front() == ' ')
            ref.erase(ref.begin());
        auto common = gitDir;
        const auto shared = readFileTrim((gitDir / "commondir").string());
        if (!shared.empty()) common /= shared;
        std::string hash = readFileTrim((common / ref).string());
        if (!hash.empty()) return hash;
        std::ifstream packed(common / "packed-refs");
        std::string line;
        while (std::getline(packed, line)) {
            if (line.empty() || line[0] == '#' || line[0] == '^') continue;
            size_t sp = line.find(' ');
            if (sp != std::string::npos && line.substr(sp + 1) == ref) {
                return line.substr(0, sp);
            }
        }
        return "unknown";
    }
    if (!head.empty()) return head; // detached HEAD: already a bare sha
    return "unknown";
}

std::string isoTimeNow() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

static std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
        case '\\':
            out += "\\\\";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            out.push_back(c);
            break;
        }
    }
    return out;
}

void writeRunMeta(const Args& args, const EngineConfig& cfg, const RiskConfig& risk,
                  const RunSummary& sum, const std::string& inputPath, const std::string& startIso,
                  const std::string& endIso) {
    if (args.runMeta.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(args.runMeta).parent_path(), ec);
    std::ofstream out(args.runMeta);
    if (!out) throw std::runtime_error("cannot open metadata output: " + args.runMeta);
    uint64_t bytes = 0;
    if (!inputPath.empty()) {
        std::error_code ec2;
        bytes = std::filesystem::file_size(inputPath, ec2);
    }
    out << "{\n";
    out << "  \"start_time\": \"" << startIso << "\",\n";
    out << "  \"end_time\": \"" << endIso << "\",\n";
    out << "  \"wall_seconds\": " << std::fixed << std::setprecision(6) << sum.wallSeconds << ",\n";
    out << "  \"git_commit\": \"" << ORDERBOOK_BUILD_GIT_SHA << "\",\n";
    out << "  \"runtime_git_commit\": \"" << jsonEscape(gitCommitHash()) << "\",\n";
    out << "  \"input_file\": \"" << jsonEscape(inputPath) << "\",\n";
    out << "  \"input_bytes\": " << bytes << ",\n";
    out << "  \"backend\": \""
        << (cfg.backend == BookBackend::MAP ? "map"
                                            : (cfg.backend == BookBackend::FLAT ? "flat" : "ladder"))
        << "\",\n";
    out << "  \"tick_scale\": " << cfg.tickScale << ",\n";
    out << "  \"threads\": " << args.threads << ",\n";
    // Provenance: a latency percentile is meaningless without the machine and
    // the measurement definition it came from.
    out << "  \"compiler\": \"" << jsonEscape(kCompilerId) << "\",\n";
    out << "  \"cpu\": \"" << jsonEscape(cpuModel()) << "\",\n";
    out << "  \"hardware_threads\": " << std::thread::hardware_concurrency() << ",\n";
    out << "  \"latency_measures\": \"processEvent only; parsing and queueing excluded\",\n";
    out << "  \"latency_clock\": \"steady_clock\",\n";
    out << "  \"timer_overhead_ns_p50\": " << sum.timerOverheadNs << ",\n";
    out << "  \"shards_with_events\": " << sum.busyShards << ",\n";
    out << "  \"distinct_symbols\": " << sum.distinctSymbols << ",\n";
    out << "  \"queue_policy\": \"" << jsonEscape(args.queuePolicy) << "\",\n";
    out << "  \"queue_backoff_us\": " << args.queueBackoffUs << ",\n";
    out << "  \"order_pool_orders\": " << cfg.orderPoolOrders << ",\n";
    out << "  \"async_io\": " << (cfg.asyncTradesQuotes ? "true" : "false") << ",\n";
    out << "  \"max_otr\": " << risk.maxOtr << ",\n";
    out << "  \"max_otr_owner\": " << risk.maxOtrOwner << ",\n";
    out << "  \"otr_min_trades\": " << risk.minTradesForOtr << ",\n";
    out << "  \"total_events\": " << sum.totalEvents << ",\n";
    out << "  \"parse_rejects\": " << sum.parseRejects << ",\n";
    out << "  \"queue_dropped\": " << sum.dropped << ",\n";
    out << "  \"queue_throttled\": " << sum.throttled << ",\n";
    out << "  \"stats\": {\n";
    out << "    \"canceled_unfilled\": " << sum.stats.canceledUnfilled << ",\n";
    out << "    \"add_ack\": " << sum.stats.addAck << ",\n";
    out << "    \"add_reject\": " << sum.stats.addReject << ",\n";
    out << "    \"cancel_ack\": " << sum.stats.cancelAck << ",\n";
    out << "    \"cancel_reject\": " << sum.stats.cancelReject << ",\n";
    out << "    \"modify_ack\": " << sum.stats.modifyAck << ",\n";
    out << "    \"modify_reject\": " << sum.stats.modifyReject << ",\n";
    out << "    \"expiries\": " << sum.stats.expiries << ",\n";
    out << "    \"self_trade_rejects\": " << sum.stats.selfTradeRejects << ",\n";
    out << "    \"risk_rejects\": " << sum.stats.riskRejects << ",\n";
    out << "    \"otr_owner_rejects\": " << sum.stats.otrOwnerRejects << "\n";
    out << "  }\n";
    out << "}\n";
}
