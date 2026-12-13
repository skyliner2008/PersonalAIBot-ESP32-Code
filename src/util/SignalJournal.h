/**
 * @file SignalJournal.h
 * @brief How the strategy signals the board gave turned out (T160, market_signals stats): each one replayed on the
 *        candles after it - the take-profit or the stop reached first (in ATRs from the price then), or still open
 * @see wiki/19-ESP32-P4-JC4880P443C.md · the PersonalAIBot app's trading_signal_stats, written again for the board
 *
 * Pure C++ (host tested) on the candles of util/MarketMath.h.
 */

#pragma once

#include <math.h>
#include <stdint.h>

#include "MarketMath.h"

namespace journal {

struct Config {
    double slAtr = 1.5;      // the stop, ATRs away from the price of the signal
    double tpAtr = 2.0;      // the target
    int minConsensus = 1;    // a watch speaks up from this strength (1 = buy / sell, 2 = strong only)
    int checkMinutes = 15;   // how often the watches are checked
};

/** Inside the limits the device can live with (an imported file may say anything). */
inline Config clampConfig(Config c) {
    c.slAtr = c.slAtr < 0.3 ? 0.3 : (c.slAtr > 10 ? 10 : c.slAtr);
    c.tpAtr = c.tpAtr < 0.3 ? 0.3 : (c.tpAtr > 20 ? 20 : c.tpAtr);
    c.minConsensus = c.minConsensus < 1 ? 1 : (c.minConsensus > 2 ? 2 : c.minConsensus);
    c.checkMinutes = c.checkMinutes < 5 ? 5 : (c.checkMinutes > 240 ? 240 : c.checkMinutes);
    return c;
}

enum class Result : uint8_t { Open, Win, Loss, NoData };

struct Outcome {
    Result result = Result::NoData;
    double r = 0;        // in risk units: +tp/sl on a win, -1 on a loss, the open move so far otherwise
    int bars = 0;        // how many bars it took (or have passed)
};

/**
 * The signal at time `t` (dir +1 buy / -1 sell, at `price`, ATR then `atr`) on the bars after it. A bar that touches
 * both the stop and the target counts as the stop (the candles cannot tell which came first: the careful reading).
 */
inline Outcome evaluate(const mkt::Bars& b, uint32_t t, int dir, double price, double atr, const Config& cfg) {
    Outcome o;
    if (b.empty() || atr <= 0 || price <= 0 || dir == 0) return o;
    size_t i = 0;
    while (i < b.size() && b[i].t <= t) i++;
    if (i == 0 && b[0].t > t + 86400 * 7) return o;  // the history starts long after the signal
    if (i >= b.size()) {
        o.result = Result::Open;
        return o;
    }
    const double stop = price - dir * cfg.slAtr * atr, target = price + dir * cfg.tpAtr * atr;
    for (size_t k = i; k < b.size(); k++) {
        o.bars = (int)(k - i + 1);
        const bool hitStop = dir > 0 ? b[k].l <= stop : b[k].h >= stop;
        const bool hitTarget = dir > 0 ? b[k].h >= target : b[k].l <= target;
        if (hitStop) {
            o.result = Result::Loss;
            o.r = -1;
            return o;
        }
        if (hitTarget) {
            o.result = Result::Win;
            o.r = cfg.tpAtr / cfg.slAtr;
            return o;
        }
    }
    o.result = Result::Open;
    o.r = (b.back().c - price) * dir / (cfg.slAtr * atr);
    return o;
}

struct Stats {
    int total = 0, wins = 0, losses = 0, open = 0, noData = 0;
    double sumR = 0;   // closed ones
    double winRate() const { return wins + losses ? 100.0 * wins / (wins + losses) : NAN; }
    double avgR() const { return wins + losses ? sumR / (wins + losses) : NAN; }
    void add(const Outcome& o) {
        total++;
        switch (o.result) {
            case Result::Win: wins++, sumR += o.r; break;
            case Result::Loss: losses++, sumR += o.r; break;
            case Result::Open: open++; break;
            default: noData++; break;
        }
    }
};

}  // namespace journal
