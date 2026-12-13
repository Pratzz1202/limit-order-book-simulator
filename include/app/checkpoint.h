#pragma once

#include "app/engine.h"

// Single-writer processLine sessions. Restore into a fresh engine so a failed
// decode can never leave a caller with a partially installed state.
class Checkpoint {
public:
    static std::string save(const MatchingEngine& engine);
    static std::unique_ptr<MatchingEngine> load(const std::string& image, const EngineConfig& config,
                                                const RiskConfig& risk);
    static uint64_t checksum(std::string_view data, uint64_t seed = 14695981039346656037ULL);
};
