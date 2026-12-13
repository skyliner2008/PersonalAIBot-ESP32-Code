/**
 * @file CandleCache.h
 * @brief T191: market_anticipation keeps its candles between the minute checks and asks TradingView only for what has
 *        closed since (like the PersonalAIBot app's SmcApiService delta fetch). Pure (no Arduino), used by
 *        MarketAnticipation.cpp and host_tests.
 *
 * Every factor reads closed bars only, so a timeframe's input changes only when one of its bars closes: M5 is asked for
 * every 5 minutes, H4 every 4 hours, and a minute with nothing closed costs no connection at all (it was a full
 * 4 x 300 bars + DXY, ~145 KB, every minute). The newest bar of a reply is the one still forming.
 */
#pragma once

#include <stdint.h>

#include <algorithm>

#include "MarketMath.h"

namespace candlecache {

/**
 * How many bars to ask for this series now: 0 = nothing of it can have closed since it came (or `nextTry` not
 * reached); `full` = no history yet, or a gap so long the whole window is cheaper to read again (a market reopening).
 * Else the bar that was forming (final now), every bar since and the one forming now, plus two for safety.
 */
inline uint16_t barsToAsk(const mkt::Bars& have, uint32_t tfSec, uint32_t now, uint32_t nextTry, uint16_t full) {
    if (have.empty() || !tfSec) return full;
    if (nextTry && now < nextTry) return 0;
    const uint32_t lastT = have.back().t;
    if (now < lastT + tfSec) return 0;  // the newest bar has not closed yet
    const uint64_t ask = (uint64_t)(now - lastT) / tfSec + 1 + 2;
    return ask * 2 > full ? full : (uint16_t)ask;
}

/**
 * The fresh bars merged in: from the first fresh bar's open time on, the fresh ones replace what was kept (the bar that
 * was forming gets its final values); only the newest `keep` stay. False = no overlap (a bar may be missing between the
 * kept and the fresh ones: read the whole window next time).
 */
inline bool merge(mkt::Bars& have, const mkt::Bars& fresh, size_t keep) {
    if (fresh.empty()) return true;
    const uint32_t from = fresh.front().t;
    const bool overlap = have.empty() || from <= have.back().t;
    if (have.empty() || fresh.size() >= keep) {
        have.assign(fresh.begin(), fresh.end());
    } else {
        auto cut = std::lower_bound(have.begin(), have.end(), from, [](const mkt::Bar& b, uint32_t t) { return b.t < t; });
        have.erase(cut, have.end());
        have.insert(have.end(), fresh.begin(), fresh.end());
    }
    if (have.size() > keep) have.erase(have.begin(), have.begin() + (have.size() - keep));
    return overlap;
}

/**
 * The kept bars to analyse now. The newest one was still forming when it came (`fetchedAt` before its close); once its
 * close time has passed without a new reply its values are not the final ones, so it is left out - a closed bar must
 * never be judged on half of its candle (the next reply brings it whole).
 */
inline void usable(const mkt::Bars& have, uint32_t tfSec, uint32_t fetchedAt, uint32_t now, mkt::Bars& out) {
    out.assign(have.begin(), have.end());
    if (out.empty()) return;
    const uint32_t closeT = out.back().t + tfSec;
    if (fetchedAt < closeT && now >= closeT) out.pop_back();
}

/** TradingView resolution ("5", "15", "60", "240", "1D", "1W") -> seconds. */
inline uint32_t resolutionSec(const char* r) {
    if (!r || !*r) return 0;
    uint32_t n = 0;
    const char* p = r;
    while (*p >= '0' && *p <= '9') n = n * 10 + (uint32_t)(*p++ - '0');
    if (!n) n = 1;
    if (*p == 'D') return n * 86400u;
    if (*p == 'W') return n * 7u * 86400u;
    return n * 60u;
}

}  // namespace candlecache
