#ifndef PARSER_H
#define PARSER_H

#include "domain/engine_types.h"
#include <optional>
#include <string>
#include <string_view>

struct ParseResult {
    bool ok{false};
    RejectReason reason{RejectReason::NONE};
    EngineEvent event{};
};

class EventParser {
public:
    explicit EventParser(int64_t tickScale);

    ParseResult parseLine(const std::string& line, uint64_t seq,
                          const std::string& defaultSymbol = "DEFAULT") const;

    static std::optional<int64_t> parseTimeSeconds(const std::string& ts);

private:
    int64_t tickScale_{100};

    bool parseTicks(std::string_view s, Price& ticks) const;
    bool parseOffset(std::string_view s, int& offset) const;
    static std::optional<OrderSide> parseSide(const std::string& s);
    static std::optional<OrderType> parseType(const std::string& s);
    static std::optional<TimeInForce> parseTif(const std::string& s);
    static std::optional<PegType> parsePeg(const std::string& s);

    ParseResult parseHumanLine(const std::string& line, uint64_t seq,
                               const std::string& defaultSymbol) const;
    ParseResult parseCompactCsvLine(const std::string& line, uint64_t seq,
                                    const std::string& defaultSymbol) const;
};

#endif // PARSER_H
