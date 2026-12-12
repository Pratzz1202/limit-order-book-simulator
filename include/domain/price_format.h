#ifndef PRICE_FORMAT_H
#define PRICE_FORMAT_H

#include "domain/order.h"
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

// Power-of-ten grids use their native precision. Other scales use six places.
inline int decimalsForTickScale(int64_t tickScale) {
    int decimals = 0;
    int64_t t = tickScale;
    while (t > 1 && (t % 10) == 0) {
        ++decimals;
        t /= 10;
    }
    return (t == 1) ? decimals : 6;
}

// Append num/den to `out` with exactly `decimals` places, rounding half away
// from zero. Pure integer arithmetic: no FP, no locale.
inline void appendFixed(std::string& out, int64_t num, int64_t den, int decimals) {
    if (den <= 0 || decimals < 0 || decimals > 19) throw std::invalid_argument("invalid price format");

    const bool neg = num < 0;
    uint64_t n = neg ? static_cast<uint64_t>(-(num + 1)) + 1u // avoids INT64_MIN overflow
                     : static_cast<uint64_t>(num);
    const uint64_t d = static_cast<uint64_t>(den);

    uint64_t scale = 1;
    for (int i = 0; i < decimals; ++i)
        scale *= 10;

    const __uint128_t scaled = (static_cast<__uint128_t>(n) * scale + d / 2) / d;
    if (neg && scaled != 0) out.push_back('-');
    out.append(std::to_string(static_cast<uint64_t>(scaled / scale)));
    if (decimals > 0) {
        out.push_back('.');
        const auto fp = static_cast<uint64_t>(scaled % scale);
        for (uint64_t p = scale / 10; p > 0; p /= 10) {
            out.push_back(static_cast<char>('0' + (fp / p) % 10));
        }
    }
}

inline void appendPrice(std::string& out, Price ticks, int64_t tickScale, int decimals) {
    appendFixed(out, ticks, tickScale, decimals);
}

inline std::string formatPrice(Price ticks, int64_t tickScale, int decimals) {
    std::string s;
    s.reserve(24);
    appendPrice(s, ticks, tickScale, decimals);
    return s;
}

// Only CLI range options and the benchmark start from floating-point prices.
inline Price toTicks(double px, int64_t tickScale) {
    const double scaled = px * static_cast<double>(tickScale);
    if (!std::isfinite(scaled) || std::abs(scaled) >= static_cast<double>(INT64_MAX) / 2)
        throw std::out_of_range("price outside tick range");
    return static_cast<Price>(std::llround(scaled));
}

#endif // PRICE_FORMAT_H
