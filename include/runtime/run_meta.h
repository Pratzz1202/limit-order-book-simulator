#ifndef RUN_META_H
#define RUN_META_H

#include "app/engine.h"
#include "runtime/cli_args.h"

#include <cstdint>
#include <string>

// Provenance for a run: what was measured, on what machine, at which commit.
//
// A latency percentile without this is not reproducible, so the summary carries
// the measurement definition alongside the numbers.
struct RunSummary {
    uint64_t totalEvents{0};
    uint64_t parseRejects{0};
    uint64_t dropped{0};
    uint64_t throttled{0};
    double wallSeconds{0.0};
    long long timerOverheadNs{0};
    size_t busyShards{1};
    size_t distinctSymbols{0};
    EngineStats stats{};
};

// Compiler identity, for result provenance.
std::string isoTimeNow();

// Writes args.runMeta as JSON. No-op when the path is empty.
void writeRunMeta(const Args& args, const EngineConfig& cfg, const RiskConfig& risk,
                  const RunSummary& sum, const std::string& inputPath, const std::string& startIso,
                  const std::string& endIso);

#endif // RUN_META_H
