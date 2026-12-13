/**
 * @file DayTradeMath.h
 * @brief day_trade (T151): opening-range breakout, daily chart setups, stop / target / position size, the rule
 *        replayed on past sessions and a Monte Carlo of today's trade - from TradingView candles
 * @see wiki/11-Data-Tools-and-Cards.md
 *
 * The ideas follow github.com/Jakeschincariol/day-trader-skill (MIT, Jake Schincariol): its scanner's daily setups
 * (20-day closing-high breakout, bull flag, 20-day average reclaim, RSI oversold / bounce), the opening-range
 * breakout on 5-minute bars (the first close beyond the first 15 minutes' range), the exit planner (stop at the
 * range midpoint / the other side / a percentage / K x ATR, target in R) and its "time machine" (the rule replayed
 * on every past session + a resample of the stock's own bars by time of day). Written here from that description
 * for TradingView's candles and markets with other hours (SET, crypto) - no code copied, no orders: the board has
 * no broker connection (README). Pure C++, host tested (host_tests/test_daytrade.cpp).
 */

#pragma once

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "MarketMath.h"

namespace dt {

using mkt::Bar;
using mkt::Bars;

// ---------------------------------------------------------------- sessions

struct Session {
    size_t first = 0, end = 0;  // bars [first, end)
    size_t size() const { return end - first; }
};

/**
 * Trading days in intraday bars: a new one after a gap of 3 hours or more (the night; SET's lunch break is 2 h and
 * stays inside its day). A market without such gaps (crypto) is split at 00:00 UTC, where its daily candle starts.
 */
inline std::vector<Session> sessions(const Bars& b) {
    std::vector<Session> out;
    if (b.empty()) return out;
    constexpr uint32_t kGap = 3 * 3600;
    Session s;
    for (size_t i = 1; i <= b.size(); i++) {
        if (i == b.size() || b[i].t - b[i - 1].t >= kGap) {
            s.end = i;
            out.push_back(s);
            s.first = i;
        }
    }
    std::vector<Session> split;  // a "day" longer than 20 h = a 24-hour market
    for (const Session& x : out) {
        if (b[x.end - 1].t - b[x.first].t < 20 * 3600) {
            split.push_back(x);
            continue;
        }
        Session d{x.first, x.first};
        for (size_t i = x.first + 1; i <= x.end; i++) {
            if (i == x.end || b[i].t / 86400 != b[i - 1].t / 86400) {
                d.end = i;
                split.push_back(d);
                d.first = i;
            }
        }
    }
    return split;
}

/** Bars still forming (their period not over at `now`) dropped from the end. */
inline void dropOpenBars(Bars& b, uint32_t barSec, uint32_t now) {
    while (!b.empty() && b.back().t + barSec > now) b.pop_back();
}

// ---------------------------------------------------------------- opening-range breakout

struct Orb {
    bool ok = false;        // the range is complete (all its bars there)
    double hi = 0, lo = 0;  // highest high / lowest low of the range bars
    int trigger = -1;       // absolute bar index of the first close beyond it (-1 = not yet)
    int dir = 0;            // +1 closed above the high, -1 below the low
    double entry = 0;       // that bar's close
    double pctOver = 0;     // how far past the range (%)
};

/**
 * The first `orBars` bars of the session are the range; then the first completed bar that closes above its high
 * (side +1), below its low (side -1), or either (side 0) is the breakout. Bars after `lastBar` (absolute index,
 * -1 = all) are not looked at (the replay's cut-off / "no entries after").
 */
inline Orb openingRange(const Bars& b, const Session& s, int orBars, int side = 1, int lastBar = -1) {
    Orb o;
    if (orBars < 1 || (int)s.size() <= orBars) {
        if ((int)s.size() == orBars) {  // the range is complete, nothing after it yet
            o.ok = true;
            o.hi = b[s.first].h, o.lo = b[s.first].l;
            for (size_t i = s.first; i < s.end; i++) o.hi = std::max(o.hi, b[i].h), o.lo = std::min(o.lo, b[i].l);
        }
        return o;
    }
    o.ok = true;
    o.hi = b[s.first].h, o.lo = b[s.first].l;
    for (size_t i = s.first; i < s.first + orBars; i++) o.hi = std::max(o.hi, b[i].h), o.lo = std::min(o.lo, b[i].l);
    const size_t stop = lastBar >= 0 && (size_t)lastBar + 1 < s.end ? (size_t)lastBar + 1 : s.end;
    for (size_t i = s.first + orBars; i < stop; i++) {
        const bool up = b[i].c > o.hi, down = b[i].c < o.lo;
        if ((up && side >= 0) || (down && side <= 0)) {
            o.trigger = (int)i;
            o.dir = up ? 1 : -1;
            o.entry = b[i].c;
            o.pctOver = up ? (b[i].c - o.hi) / o.hi * 100 : (o.lo - b[i].c) / o.lo * 100;
            break;
        }
    }
    return o;
}

// ---------------------------------------------------------------- the exit plan

enum class StopRule { OrMid, OrRange, Pct, Atr };

struct StopSpec {
    StopRule rule = StopRule::OrMid;
    double k = 0;  // Pct: percent, Atr: multiple
};

/** "or_mid" (default) | "or_range" | "pct:1.5" | "atr:2". False = not one of those. */
inline bool parseStop(const char* s, StopSpec& out) {
    out = StopSpec();
    if (!s || !*s || !strcmp(s, "or_mid") || !strcmp(s, "or-mid") || !strcmp(s, "mid")) return true;
    if (!strcmp(s, "or_range") || !strcmp(s, "or-low") || !strcmp(s, "or_low") || !strcmp(s, "or-high") ||
        !strcmp(s, "or_high") || !strcmp(s, "range")) {
        out.rule = StopRule::OrRange;
        return true;
    }
    const bool pct = !strncmp(s, "pct:", 4), atr = !strncmp(s, "atr:", 4);
    if (!pct && !atr) return false;
    out.rule = pct ? StopRule::Pct : StopRule::Atr;
    out.k = atof(s + 4);
    return out.k > 0 && out.k < (pct ? 50 : 20);
}

/** The plain average true range of the last (up to) 14 of bars [from, to]: the session's own bars up to the entry
 *  (fewer than 14: all of them, at least 3). */
inline double sessionAtr(const Bars& b, size_t from, size_t to, int n = 14) {
    if (to < from + 2) return NAN;  // at least 3 bars
    const size_t start = to + 1 - from > (size_t)n ? to + 1 - n : from;
    double sum = 0;
    int cnt = 0;
    for (size_t i = start; i <= to; i++) {
        double r = b[i].h - b[i].l;
        if (i > from) {
            const double pc = b[i - 1].c;
            r = std::max(r, std::max(fabs(b[i].h - pc), fabs(b[i].l - pc)));
        }
        sum += r;
        cnt++;
    }
    return sum / cnt;
}

inline double stopPrice(const Orb& o, int dir, const StopSpec& st, double atrValue) {
    switch (st.rule) {
        case StopRule::OrMid: return (o.hi + o.lo) / 2;
        case StopRule::OrRange: return dir > 0 ? o.lo : o.hi;
        case StopRule::Pct: return o.entry * (1 - dir * st.k / 100);
        case StopRule::Atr: return isnan(atrValue) ? NAN : o.entry - dir * st.k * atrValue;
    }
    return NAN;
}

struct Plan {
    const char* err = nullptr;  // why there is no plan
    int dir = 1;
    double entry = 0, stop = 0, target = 0, risk = 0, rr = 0;
    long qty = 0;                    // shares / units (0 = no account given, or the risk is too big)
    double cost = 0, lossAtStop = 0, gainAtTarget = 0;
};

/**
 * entry -> stop (given), target = entry + R x risk, size = the money at risk / risk per share rounded down to `lot`.
 * maxLoss <= 0 = no size. Refused: a stop on the wrong side, a risk under 0.05 % of the price.
 */
inline Plan makePlan(double entry, int dir, double stop, double targetR, double maxLoss, double lot = 1) {
    Plan p;
    p.dir = dir;
    p.entry = entry;
    p.stop = stop;
    if (!(entry > 0) || isnan(stop)) return (p.err = "no price to plan from"), p;
    p.risk = dir > 0 ? entry - stop : stop - entry;
    if (p.risk <= 0) return (p.err = "the stop is on the wrong side of the entry"), p;
    if (p.risk < entry * 0.0005) return (p.err = "the stop is too close (under 0.05 % of the price)"), p;
    if (!(targetR > 0)) targetR = 2;
    p.target = entry + dir * targetR * p.risk;
    p.rr = targetR;
    if (maxLoss > 0) {
        if (!(lot >= 1)) lot = 1;
        p.qty = (long)(floor(maxLoss / p.risk / lot) * lot);
        p.cost = p.qty * entry;
        p.lossAtStop = p.qty * p.risk;
        p.gainAtTarget = p.qty * targetR * p.risk;
    }
    return p;
}

// ---------------------------------------------------------------- the rule on past sessions

enum class Outcome { None, Target, Stop, Close };

/** Bars after the entry: the stop first when one bar touches both (the cautious call), else the target, else
 *  out at the session's last close. r = the result in R. */
inline Outcome walk(const Bars& b, size_t from, size_t end, const Plan& p, double& r) {
    for (size_t i = from; i < end; i++) {
        const bool hitStop = p.dir > 0 ? b[i].l <= p.stop : b[i].h >= p.stop;
        const bool hitTarget = p.dir > 0 ? b[i].h >= p.target : b[i].l <= p.target;
        if (hitStop) return (r = -1), Outcome::Stop;  // a gap through the stop still counts as -1 R
        if (hitTarget) return (r = p.rr), Outcome::Target;
    }
    const double last = b[end - 1].c;
    r = p.dir * (last - p.entry) / p.risk;
    return Outcome::Close;
}

struct History {
    int sessions = 0, triggered = 0, target = 0, stop = 0, close = 0, green = 0;
    double avgR = 0;
};

/** The same breakout rule and exit plan on every full past session (not the last one: today). */
inline History replay(const Bars& b, const std::vector<Session>& ss, int orBars, int side, const StopSpec& st,
                      double targetR, size_t minBars) {
    History h;
    double sumR = 0;
    for (size_t k = 0; k + 1 < ss.size(); k++) {
        const Session& s = ss[k];
        if (s.size() < minBars) continue;  // a half day / a gap in the data
        h.sessions++;
        const Orb o = openingRange(b, s, orBars, side);
        if (o.trigger < 0) continue;
        const double atrV = sessionAtr(b, s.first, (size_t)o.trigger);
        const Plan p = makePlan(o.entry, o.dir, stopPrice(o, o.dir, st, atrV), targetR, 0);
        if (p.err) continue;
        h.triggered++;
        double r = 0;
        switch (walk(b, (size_t)o.trigger + 1, s.end, p, r)) {
            case Outcome::Target: h.target++; break;
            case Outcome::Stop: h.stop++; break;
            default: h.close++; break;
        }
        if (r > 0) h.green++;
        sumR += r;
    }
    if (h.triggered) h.avgR = sumR / h.triggered;
    return h;
}

// ---------------------------------------------------------------- Monte Carlo ("time machine")

struct Odds {
    int replays = 0, pool = 0;  // runs, past sessions in the pool
    double pTarget = 0, pStop = 0, pNeither = 0, pGreen = 0, avgR = 0;
    double p5 = NAN, median = NAN, p95 = NAN;  // the price at the session's end
};

/**
 * From the entry bar to the end of a usual session, each next bar is one past session's bar of about the same time
 * of day (slot +-window), its open / high / low / close as ratios to the bar before - so the day's shape (a quiet
 * lunch, a busy close) stays, the stock's own size of moves too. Bars are drawn one by one (no streaks of calm or
 * storm): a simulation, not a prediction.
 */
inline Odds monteCarlo(const Bars& b, const std::vector<Session>& ss, size_t minBars, size_t entrySlot,
                       const Plan& p, int replays = 2000, int window = 2, uint32_t seed = 19) {
    Odds o;
    if (p.err || p.risk <= 0) return o;
    // pool[slot] = ratios of every past full session's bar in that slot (slot 0 has no bar before it)
    struct R4 { float o, h, l, c; };
    size_t slots = minBars;
    std::vector<std::vector<R4>> pool(slots);
    for (size_t k = 0; k + 1 < ss.size(); k++) {
        const Session& s = ss[k];
        if (s.size() < minBars) continue;
        o.pool++;
        for (size_t j = 1; j < slots; j++) {
            const double pc = b[s.first + j - 1].c;
            if (pc <= 0) continue;
            const Bar& x = b[s.first + j];
            pool[j].push_back({(float)(x.o / pc), (float)(x.h / pc), (float)(x.l / pc), (float)(x.c / pc)});
        }
    }
    if (o.pool < 5 || entrySlot + 1 >= slots) return o;
    uint32_t st = seed ? seed : 1;
    auto rnd = [&]() {  // xorshift32: the same odds for the same bars
        st ^= st << 13;
        st ^= st >> 17;
        st ^= st << 5;
        return st;
    };
    std::vector<double> ends;
    ends.reserve(replays);
    int t = 0, s = 0, n = 0, g = 0;
    double sumR = 0;
    for (int run = 0; run < replays; run++) {
        double price = p.entry, r = 0;
        Outcome out = Outcome::Close;
        for (size_t i = entrySlot + 1; i < slots; i++) {
            int j = (int)i + (int)(rnd() % (2 * window + 1)) - window;
            j = j < 1 ? 1 : (j >= (int)slots ? (int)slots - 1 : j);
            if (pool[j].empty()) continue;
            const R4& x = pool[j][rnd() % pool[j].size()];
            const double hi = price * x.h, lo = price * x.l, cl = price * x.c;
            const bool hitStop = p.dir > 0 ? lo <= p.stop : hi >= p.stop;
            const bool hitTarget = p.dir > 0 ? hi >= p.target : lo <= p.target;
            if (hitStop) {
                out = Outcome::Stop, r = -1, price = p.stop;
                break;
            }
            if (hitTarget) {
                out = Outcome::Target, r = p.rr, price = p.target;
                break;
            }
            price = cl;
        }
        if (out == Outcome::Close) r = p.dir * (price - p.entry) / p.risk;
        (out == Outcome::Target ? t : out == Outcome::Stop ? s : n)++;
        if (r > 0) g++;
        sumR += r;
        ends.push_back(price);
    }
    o.replays = replays;
    o.pTarget = (double)t / replays, o.pStop = (double)s / replays, o.pNeither = (double)n / replays;
    o.pGreen = (double)g / replays, o.avgR = sumR / replays;
    std::sort(ends.begin(), ends.end());
    auto q = [&](double f) { return ends[(size_t)(f * (ends.size() - 1))]; };
    o.p5 = q(0.05), o.median = q(0.5), o.p95 = q(0.95);
    return o;
}

/** Of the trades that hit one side, the share at the target vs. what breaks even at this R: 1 / (1 + R). */
inline const char* verdictTh(double target, double stop, double r) {
    if (target + stop <= 0) return "ข้อมูลไม่พอสรุป";
    const double gap = target / (target + stop) - 1 / (1 + r);
    if (fabs(gap) < 0.05) return fabs(r - 1) < 0.01 ? "ใกล้เคียงโยนเหรียญ" : "ใกล้จุดคุ้มทุน";
    if (fabs(gap) < 0.15) return gap > 0 ? "เอียงไปทางเป้า" : "เอียงไปทางจุดตัดขาดทุน";
    return gap > 0 ? "เอียงไปทางเป้าชัดเจน" : "เอียงไปทางจุดตัดขาดทุนชัดเจน";
}

/** The usual length of a full session (the most common size), for the pool and the "full session" filter. */
inline size_t usualSessionBars(const std::vector<Session>& ss) {
    std::vector<size_t> n;
    for (size_t k = 0; k + 1 < ss.size(); k++) n.push_back(ss[k].size());
    if (n.empty()) return 0;
    std::sort(n.begin(), n.end());
    size_t best = n[0], bestCount = 0;
    for (size_t i = 0; i < n.size();) {
        size_t j = i;
        while (j < n.size() && n[j] == n[i]) j++;
        if (j - i >= bestCount) best = n[i], bestCount = j - i;  // ties: the longer one
        i = j;
    }
    return best;
}

// ---------------------------------------------------------------- daily setups

struct Setups {
    bool breakout20 = false, bullFlag = false, reclaim20 = false, oversold = false, bounce = false;
    double rsi = NAN, last = NAN;
    bool any() const { return breakout20 || bullFlag || reclaim20 || oversold || bounce; }
};

/** Daily candles (complete ones only, the newest last; at least 30). */
inline Setups dailySetups(const Bars& d) {
    Setups s;
    const int n = (int)d.size();
    if (n < 30) return s;
    const int L = n - 1;
    s.last = d[L].c;
    double hi20 = 0;  // the 20 closes before the last
    for (int i = L - 20; i < L; i++) hi20 = std::max(hi20, d[i].c);
    s.breakout20 = d[L].c > hi20;
    // bull flag: a run of more than 10 % over the 10 sessions before the last 5, the last 5 in a range under 5 %
    double mx = d[L].c, mn = d[L].c;
    for (int i = L - 4; i <= L; i++) mx = std::max(mx, d[i].c), mn = std::min(mn, d[i].c);
    s.bullFlag = d[L - 5].c > d[L - 15].c * 1.10 && (mx - mn) / d[L].c < 0.05;
    auto sma20 = [&](int end) {  // the 20 closes ending at `end`
        double sum = 0;
        for (int i = end - 19; i <= end; i++) sum += d[i].c;
        return sum / 20;
    };
    s.reclaim20 = d[L - 1].c < sma20(L - 2) && d[L].c > sma20(L);
    s.rsi = mkt::rsi(d, 14);
    const double rsiPrev = mkt::rsi(d, 14, (size_t)L);  // as of the close before
    s.oversold = s.rsi < 30;
    s.bounce = rsiPrev < 30 && d[L].c > d[L - 1].c;
    return s;
}

}  // namespace dt
