/**
 * @file PatternMath.h
 * @brief market_chart view "patterns" (T160): harmonic XABCD patterns (Gartley / Bat / Butterfly / Crab) - complete or
 *        forming with the zone where D would complete -, the Elliott wave stage, and a deep confluence suite
 *        (momentum squeeze, order-flow delta from the candles, the Fibonacci position in the last swing, trend strength)
 * @see wiki/19-ESP32-P4-JC4880P443C.md · ideas from the PersonalAIBot app's trading_harmonic_scan /
 *      trading_elliot_modern_analysis / trading_deep_analysis_suite, written again for the board
 *
 * Pure C++ (host tested) on the candles of util/MarketMath.h.
 */

#pragma once

#include <math.h>
#include <stdint.h>

#include <algorithm>

#include "MarketMath.h"
#include "MarketSignals.h"

namespace pat {

using mkt::Bar;
using mkt::Bars;

// ---------------------------------------------------------------- swing points (zigzag)

struct Pivot {
    int i = 0;        // bar index
    double price = 0;
    bool high = false;
};

/** Alternating swing highs / lows: a new pivot once price turns by `atrMult` x ATR(14) from the running extreme. */
inline void zigzag(const Bars& b, double atrMult, std::vector<Pivot>& out) {
    out.clear();
    const int n = (int)b.size();
    if (n < 20) return;
    double a = mkt::atr(b, 14);
    if (isnan(a) || a <= 0) return;
    const double th = a * atrMult;
    int dir = 0;  // +1 = an up leg running (its high not known yet), -1 = a down leg
    int extI = 0, hiI = 0, loI = 0;
    double extP = 0, hi = b[0].h, lo = b[0].l;
    for (int i = 1; i < n; i++) {
        if (dir == 0) {  // until the first move of `th`: its low / high is the first pivot
            if (b[i].h > hi) hi = b[i].h, hiI = i;
            if (b[i].l < lo) lo = b[i].l, loI = i;
            if (hi - lo < th) continue;
            if (hiI > loI) {
                out.push_back({loI, lo, false});
                dir = 1, extP = hi, extI = hiI;
            } else {
                out.push_back({hiI, hi, true});
                dir = -1, extP = lo, extI = loI;
            }
            continue;
        }
        if (dir == 1) {
            if (b[i].h >= extP) extP = b[i].h, extI = i;
            else if (extP - b[i].l >= th) {
                out.push_back({extI, extP, true});
                dir = -1, extP = b[i].l, extI = i;
            }
        } else {
            if (b[i].l <= extP) extP = b[i].l, extI = i;
            else if (b[i].h - extP >= th) {
                out.push_back({extI, extP, false});
                dir = 1, extP = b[i].h, extI = i;
            }
        }
    }
    if (dir != 0) out.push_back({extI, extP, dir == 1});  // the leg still running (not confirmed)
}

// ---------------------------------------------------------------- harmonic patterns

struct HarmonicDef {
    const char* name;
    double ab0, ab1;   // AB / XA
    double bc0, bc1;   // BC / AB
    double cd0, cd1;   // CD / BC
    double ad;         // AD / XA, where D completes
};

inline const HarmonicDef* harmonicDefs(int& n) {
    static const HarmonicDef k[] = {
        {"Gartley", 0.568, 0.668, 0.382, 0.886, 1.13, 1.618, 0.786},
        {"Bat", 0.382, 0.50, 0.382, 0.886, 1.618, 2.618, 0.886},
        {"Butterfly", 0.736, 0.836, 0.382, 0.886, 1.618, 2.24, 1.27},
        {"Crab", 0.382, 0.618, 0.382, 0.886, 2.24, 3.618, 1.618},
    };
    n = 4;
    return k;
}

struct Harmonic {
    bool found = false;
    bool complete = false;     // D is the last pivot; else forming: the zone where D would be
    const char* name = "";
    bool bullish = true;       // D a low = a buy zone
    double x = 0, a = 0, b = 0, c = 0, d = 0;
    double przLow = NAN, przHigh = NAN;  // the potential reversal zone (AD target +- the CD range)
    int dBar = -1;
    double error = 0;          // how far the ratios are from the ideal (0 = exact)
};

namespace detail {
inline bool in(double v, double lo, double hi, double tol) { return v >= lo * (1 - tol) && v <= hi * (1 + tol); }
}  // namespace detail

/** The best-fitting pattern on the last pivots (complete), else one forming on the last four (C, then the price). */
inline Harmonic harmonic(const Bars& b, const std::vector<Pivot>& pv, double tol = 0.06) {
    Harmonic best;
    int nd = 0;
    const HarmonicDef* defs = harmonicDefs(nd);
    const int n = (int)pv.size();
    // complete: X A B C D = the last five pivots
    if (n >= 5) {
        const Pivot &X = pv[n - 5], &A = pv[n - 4], &B = pv[n - 3], &C = pv[n - 2], &D = pv[n - 1];
        const double xa = fabs(A.price - X.price), ab = fabs(B.price - A.price), bc = fabs(C.price - B.price),
                     cd = fabs(D.price - C.price), ad = fabs(A.price - D.price);
        if (xa > 0 && ab > 0 && bc > 0) {
            for (int k = 0; k < nd; k++) {
                const HarmonicDef& h = defs[k];
                const double rAb = ab / xa, rBc = bc / ab, rCd = cd / bc, rAd = ad / xa;
                if (!detail::in(rAb, h.ab0, h.ab1, tol) || !detail::in(rBc, h.bc0, h.bc1, tol) ||
                    !detail::in(rCd, h.cd0, h.cd1, tol) || fabs(rAd - h.ad) > h.ad * tol * 1.5) {
                    continue;
                }
                const double err = fabs(rAd - h.ad) / h.ad;
                if (best.found && err >= best.error) continue;
                best.found = best.complete = true;
                best.name = h.name;
                best.bullish = !D.high;
                best.x = X.price, best.a = A.price, best.b = B.price, best.c = C.price, best.d = D.price;
                best.dBar = D.i;
                best.error = err;
                const double target = A.price + (best.bullish ? -1 : 1) * h.ad * xa;
                best.przLow = std::min(target, D.price), best.przHigh = std::max(target, D.price);
            }
        }
    }
    if (best.found) return best;
    // forming: X A B C = the last four pivots, D still to come - where it would complete
    if (n >= 4) {
        const Pivot &X = pv[n - 4], &A = pv[n - 3], &B = pv[n - 2], &C = pv[n - 1];
        const double xa = fabs(A.price - X.price), ab = fabs(B.price - A.price), bc = fabs(C.price - B.price);
        if (xa > 0 && ab > 0) {
            for (int k = 0; k < nd; k++) {
                const HarmonicDef& h = defs[k];
                const double rAb = ab / xa, rBc = bc / ab;
                if (!detail::in(rAb, h.ab0, h.ab1, tol) || !detail::in(rBc, h.bc0, h.bc1, tol)) continue;
                const double err = fabs(rAb - (h.ab0 + h.ab1) / 2) / ((h.ab0 + h.ab1) / 2);
                if (best.found && err >= best.error) continue;
                best.found = true;
                best.complete = false;
                best.name = h.name;
                best.bullish = C.high;  // C a high: D will be a low
                best.x = X.price, best.a = A.price, best.b = B.price, best.c = C.price;
                const double dir = best.bullish ? -1 : 1;
                const double t1 = A.price + dir * h.ad * xa;     // AD ratio
                const double t2 = C.price + dir * h.cd0 * bc;    // CD ratio range
                const double t3 = C.price + dir * h.cd1 * bc;
                best.przLow = std::min({t1, t2, t3}), best.przHigh = std::max({t1, t2, t3});
                // a zone wider than half of XA is no zone
                if (best.przHigh - best.przLow > xa * 0.5) {
                    best.przLow = std::min(t1, t1 + dir * xa * 0.05);
                    best.przHigh = std::max(t1, t1 + dir * xa * 0.05);
                }
                best.d = t1;
                best.error = err;
            }
        }
    }
    (void)b;
    return best;
}

// ---------------------------------------------------------------- Elliott wave stage

enum class Stage : uint8_t { Unknown, Impulse, Corrective, Accumulation, Distribution };

inline const char* stageTh(Stage s) {
    switch (s) {
        case Stage::Impulse: return "คลื่นส่ง (impulse)";
        case Stage::Corrective: return "คลื่นพัก (corrective)";
        case Stage::Accumulation: return "สะสม (accumulation)";
        case Stage::Distribution: return "แจกจ่าย (distribution)";
        default: return "ไม่ชัดเจน";
    }
}

struct Elliott {
    Stage stage = Stage::Unknown;
    bool up = true;          // the direction of the main move
    int wave = 0;            // the wave now running: 1-5 (1 3 5 impulse, 2 4 corrective); 0 = after the five
    int abc = 0;             // after the five: 1-3 = A, B, C
    double retrace = NAN;    // corrective: how much of the leg before is given back (0-1)
};

/**
 * The count starts at the lowest low (an up move) / the highest high (a down move) of the last nine pivots: every
 * leg since is a wave - 1, 3, 5 with the move (impulse), 2, 4 against it (corrective), then A, B, C. A market with no
 * trend (ADX < 20 or narrow bands) is accumulating below its long average, distributing above it.
 */
inline Elliott elliott(const Bars& b, const std::vector<Pivot>& pv) {
    Elliott e;
    const int n = (int)b.size(), np = (int)pv.size();
    if (n < 60 || np < 3) return e;
    const mkt::Series e200 = mkt::ema(b, 200 < n ? 200 : n / 2);
    const double last = b.back().c, ma = e200.back();
    const mkt::Adx dmi = mkt::adx(b, 14);
    const mkt::Bollinger bb = mkt::bollinger(b, 20, 2);
    const int from = std::max(0, np - 9);
    e.up = pv[np - 1].price >= pv[from].price;
    const bool ranging = (!isnan(dmi.adx) && dmi.adx < 20) || (!isnan(bb.widthPct) && bb.widthPct < 2.5);
    if (ranging) {
        e.stage = !isnan(ma) && last < ma ? Stage::Accumulation : Stage::Distribution;
        return e;
    }
    int start = from;  // the extreme the move starts from
    for (int k = from; k < np; k++) {
        if (e.up ? pv[k].price < pv[start].price : pv[k].price > pv[start].price) start = k;
    }
    const int legs = np - 1 - start;  // legs finished since the start (+ the one running is the last pivot's)
    if (legs <= 0) return e;
    if (legs <= 5) {
        e.wave = legs;
        e.stage = legs % 2 ? Stage::Impulse : Stage::Corrective;
    } else {
        e.abc = std::min(3, legs - 5);
        e.stage = Stage::Corrective;
    }
    if (e.stage == Stage::Corrective && np >= 3) {
        const double leg = fabs(pv[np - 2].price - pv[np - 3].price);
        e.retrace = leg > 0 ? fabs(pv[np - 1].price - pv[np - 2].price) / leg : NAN;
    }
    return e;
}

// ---------------------------------------------------------------- deep suite

struct Deep {
    // momentum squeeze: Bollinger inside the Keltner channel = the market coiling; momentum = the slope it leaves with
    bool squeezeOn = false;
    bool squeezeFired = false;  // was on a few bars ago, off now
    double momentum = NAN;      // linear-regression slope of close - mid, in ATRs per bar
    // order flow from the candles: volume x where the close sits in the bar (no tick data on TradingView's free feed)
    double delta = NAN;         // -1 (all selling) .. +1 (all buying), last 20 bars
    double deltaTrend = NAN;    // the same, last 5 bars minus the 20 before
    // Fibonacci: where the price sits in the last swing (0 = its start, 1 = its end)
    double fibPos = NAN;
    bool swingUp = true;
    double fib382 = NAN, fib50 = NAN, fib618 = NAN;
    // trend strength
    double adx = NAN;
    int trend = 0;              // -2 .. +2 (MarketMath trend)
    int score = 0;              // -100 .. +100: the four together
};

inline Deep deep(const Bars& b, const std::vector<Pivot>& pv) {
    Deep d;
    const int n = (int)b.size();
    if (n < 60) return d;
    const double a = mkt::atr(b, 14);
    // squeeze: BB(20, 2) inside KC(20, 1.5 ATR), now and 3 bars ago
    auto squeezeAt = [&](int end) {
        if (end < 21) return false;
        double sum = 0, sq = 0, tr = 0;
        for (int i = end - 20; i < end; i++) {
            sum += b[i].c;
            sq += b[i].c * b[i].c;
            const double pc = b[i - 1].c;
            tr += std::max(b[i].h - b[i].l, std::max(fabs(b[i].h - pc), fabs(b[i].l - pc)));
        }
        const double mean = sum / 20, sd = sqrt(std::max(0.0, sq / 20 - mean * mean)), atr20 = tr / 20;
        return 2 * sd < 1.5 * atr20;
    };
    d.squeezeOn = squeezeAt(n);
    d.squeezeFired = !d.squeezeOn && (squeezeAt(n - 1) || squeezeAt(n - 2) || squeezeAt(n - 3));
    // momentum: regression slope of (close - mid of the 20-bar range / SMA20) over 20 bars
    {
        double sx = 0, sy = 0, sxy = 0, sxx = 0;
        for (int k = 0; k < 20; k++) {
            const int i = n - 20 + k;
            double hi = -INFINITY, lo = INFINITY, sma = 0;
            for (int j = i - 19; j <= i; j++) hi = std::max(hi, b[j].h), lo = std::min(lo, b[j].l), sma += b[j].c;
            sma /= 20;
            const double y = b[i].c - ((hi + lo) / 2 + sma) / 2;
            sx += k, sy += y, sxy += k * y, sxx += k * k;
        }
        const double slope = (20 * sxy - sx * sy) / (20 * sxx - sx * sx);
        d.momentum = a > 0 ? slope / a : NAN;
    }
    // order-flow delta: volume weighted by the close location value (-1 at the low, +1 at the high)
    auto deltaOf = [&](int from, int to) {
        double num = 0, den = 0;
        for (int i = from; i < to; i++) {
            const double r = b[i].h - b[i].l;
            const double clv = r > 0 ? ((b[i].c - b[i].l) - (b[i].h - b[i].c)) / r : 0;
            const double v = b[i].v > 0 ? b[i].v : 1;
            num += clv * v, den += v;
        }
        return den > 0 ? num / den : NAN;
    };
    d.delta = deltaOf(n - 20, n);
    d.deltaTrend = deltaOf(n - 5, n) - deltaOf(n - 25, n - 5);
    // Fibonacci position in the last confirmed swing
    if (pv.size() >= 3) {
        const Pivot& s = pv[pv.size() - 3];
        const Pivot& e = pv[pv.size() - 2];
        const double range = e.price - s.price;
        if (fabs(range) > 0) {
            d.swingUp = range > 0;
            d.fibPos = (b.back().c - s.price) / range;
            d.fib382 = e.price - range * 0.382, d.fib50 = e.price - range * 0.5, d.fib618 = e.price - range * 0.618;
        }
    }
    // trend
    const mkt::Adx dmi = mkt::adx(b, 14);
    d.adx = dmi.adx;
    const mkt::Series e20 = mkt::ema(b, 20), e50 = mkt::ema(b, 50), e200 = mkt::ema(b, 200);
    d.trend = (int)mkt::trend(b.back().c, e20.back(), e50.back(), e200.back(), n > 10 ? e50[n - 11] : NAN);
    // the four into one score: trend 35 %, momentum 25 %, flow 25 %, Fibonacci 15 %
    double s = d.trend / 2.0 * 35;
    if (!isnan(d.momentum)) s += std::max(-1.0, std::min(1.0, d.momentum * 4)) * 25;
    if (!isnan(d.delta)) s += std::max(-1.0, std::min(1.0, d.delta * 2.5)) * 25;
    if (!isnan(d.fibPos)) {  // holding above the 61.8 % of an up swing is strength, below it weakness
        const double hold = d.swingUp ? d.fibPos - 0.382 : 0.382 - d.fibPos;
        s += std::max(-1.0, std::min(1.0, hold * 2)) * 15 * (d.swingUp ? 1 : -1);
    }
    if (!isnan(d.adx) && d.adx < 18) s *= 0.6;  // no trend: everything counts less
    d.score = (int)lround(std::max(-100.0, std::min(100.0, s)));
    return d;
}

}  // namespace pat
