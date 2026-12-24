#ifndef SHARDED_RUNNER_H
#define SHARDED_RUNNER_H

#include "app/engine.h"
#include "runtime/cli_args.h"
#include "runtime/run_meta.h"

#include <atomic>
#include <chrono>
#include <istream>
#include <vector>

// Use a monotonic clock in both execution modes.
using LatencyClock = std::chrono::steady_clock;

// Median cost of the two clock reads that bracket every latency sample. On a
// host where this is a meaningful fraction of p50 the percentiles cannot be read
// without it, so it is measured once and recorded in the run metadata.
long long measureTimerOverheadNs();

// Appends `suffix` before the file extension: data/trades.csv -> data/trades.t0.csv
std::string addSuffixPath(const std::string& path, const std::string& suffix);

void reportProgress(uint64_t count, const std::chrono::steady_clock::time_point& start);

// Runs the feed across args.threads workers, sharded by symbol.
//
// Parallelism is bounded by the number of distinct symbols, not by --threads:
// each symbol is owned by exactly one worker. The runner warns when shards sit
// idle or when load is badly skewed, because both silently cap throughput.
// The optional startup gate is for deterministic overload tests with DROP.
// It must outlive the call. A true gate postpones consumption until release
// or queue closure; other queue policies reject a supplied gate.
int runSharded(std::istream& fin, const Args& args, const EngineConfig& cfg, const RiskConfig& risk,
               const std::vector<int>& cpuList, bool pinCpus, int numaNode, bool ioSharded,
               RunSummary* summary, std::atomic<bool>* pauseWorkers = nullptr);

#endif // SHARDED_RUNNER_H
