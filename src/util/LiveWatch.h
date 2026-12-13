/**
 * @file LiveWatch.h
 * @brief T192: what the live price stream (agent/TvStream.cpp) watches between candle closes - price levels being
 *        reached and fast moves. Pure (no Arduino): used by the stream task and host_tests.
 *
 * These are things that HAPPENED at a moment (the price was at 3,960.50) - they do not come undone when the candle
 * closes, unlike an indicator read on a candle still forming. The indicators stay on closed candles (util/WakeFactors.h).
 */
#pragma once

#include <math.h>
#include <stdint.h>

#include <vector>

#include "MarketMath.h"

namespace livewatch {

/** A price to watch. `side` +1: reached when the price is at / above it, -1: at / below. */
struct Level {
    uint32_t id = 0;   // the caller's (a view's time, a key level's number ...)
    uint8_t kind = 0;  // the caller's
    int8_t side = 0;
    double price = 0;
};

/** The levels `price` has reached are moved to `hit` (each is told once). */
inline void reached(std::vector<Level>& levels, double price, std::vector<Level>& hit) {
    for (size_t i = 0; i < levels.size();) {
        const Level& l = levels[i];
        if ((l.side > 0 && price >= l.price) || (l.side < 0 && price <= l.price)) {
            hit.push_back(l);
            levels.erase(levels.begin() + i);
        } else {
            i++;
        }
    }
}

/** A fast move: the price `distance` away from a price of the last `windowMs`; told once, then quiet for `quietMs`. */
struct MoveWatch {
    double distance = 0;  // price units (the caller: a multiple of the ATR); 0 = off
    uint32_t windowMs = 60000, quietMs = 180000;
    struct Sample {
        uint32_t ms;
        double px;
    };
    std::vector<Sample> samples;  // one every 2 s at most, the window only
    uint32_t quietUntil = 0;
    bool quiet = false;

    /** The price at `ms` (millis). True + where it came from and in how many seconds when it is a fast move. */
    bool add(uint32_t ms, double px, double& from, uint32_t& seconds) {
        while (!samples.empty() && ms - samples.front().ms > windowMs) samples.erase(samples.begin());
        if (quiet && (int32_t)(ms - quietUntil) >= 0) quiet = false;
        bool fired = false;
        if (distance > 0 && !quiet) {
            const Sample* far = nullptr;
            for (const Sample& s : samples) {
                if (fabs(px - s.px) >= distance && (!far || fabs(px - s.px) > fabs(px - far->px))) far = &s;
            }
            if (far) {
                from = far->px;
                seconds = (ms - far->ms + 500) / 1000;
                fired = true;
                quiet = true;
                quietUntil = ms + quietMs;
                samples.clear();  // the next move is measured from here
            }
        }
        if (samples.empty() || ms - samples.back().ms >= 2000) samples.push_back({ms, px});
        return fired;
    }
};

/** One bar of a stream update into the series; true = it opened a new bar (the one before it has closed). */
inline bool upsert(mkt::Bars& bars, const mkt::Bar& x, size_t keep) {
    if (bars.empty() || x.t > bars.back().t) {
        bars.push_back(x);
        if (bars.size() > keep + 16) bars.erase(bars.begin(), bars.begin() + (bars.size() - keep));
        return true;
    }
    for (size_t i = bars.size(); i > 0; i--) {
        if (bars[i - 1].t == x.t) {
            bars[i - 1] = x;
            break;
        }
        if (bars[i - 1].t < x.t) break;
    }
    return false;
}

/**
 * The bar that opened at `open` and is still forming at `now`, built from the M1 bars (the newest of them forming too):
 * the picture a person watching the chart has between closes. `open` = the timeframe's last closed bar + its length
 * (not the clock: OANDA's H4 bars start at 17:00 New York). False = no M1 bar inside it. `elapsedSec`: how far into it.
 */
inline bool formingBar(const mkt::Bars& m1, uint32_t open, uint32_t now, mkt::Bar& out, uint32_t& elapsedSec) {
    if (m1.empty() || !open || now < open) return false;
    bool any = false;
    for (const mkt::Bar& b : m1) {
        if (b.t < open) continue;
        if (!any) {
            out = b;
            out.t = open;
            any = true;
        } else {
            if (b.h > out.h) out.h = b.h;
            if (b.l < out.l) out.l = b.l;
            out.c = b.c;
            out.v += b.v;
        }
    }
    elapsedSec = now - open;
    return any;
}

}  // namespace livewatch
