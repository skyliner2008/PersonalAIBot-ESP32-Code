/**
 * @file test_daytrade.cpp
 * @brief day_trade math of the ESP32-P4 firmware (T151): sessions, opening-range breakout, the exit plan and size,
 *        the replay on past sessions, the Monte Carlo, daily setups (firmware-p4/src/util/DayTradeMath.h)
 */

#include <math.h>

#include "util/DayTradeMath.h"
#include "test_framework.h"

namespace {

constexpr uint32_t kDay0 = 1792368000u;  // 2026-10-19 00:00 UTC (a Monday)

mkt::Bar bar(uint32_t t, double o, double h, double l, double c) {
    mkt::Bar x;
    x.t = t, x.o = o, x.h = h, x.l = l, x.c = c, x.v = 1000;
    return x;
}

/** One US-like session of 5-minute bars at 13:30 UTC: a 15-minute range 100..102, then a slow climb. */
void addSession(mkt::Bars& b, int day, int bars, double base, double climb) {
    const uint32_t t0 = kDay0 + day * 86400u + 13 * 3600u + 1800u;
    for (int i = 0; i < bars; i++) {
        const double c = i < 3 ? base + 1 : base + 1 + climb * (i - 2);
        b.push_back(bar(t0 + i * 300u, c - 0.2, c + 0.5, c - 0.5, c));
    }
}

bool near(double a, double b, double eps = 1e-6) { return fabs(a - b) <= eps; }

}  // namespace

TEST(daytrade_sessions) {
    mkt::Bars b;
    addSession(b, 0, 78, 100, 0.1);
    addSession(b, 1, 78, 100, 0.1);
    addSession(b, 2, 40, 100, 0.1);  // today, so far
    const auto ss = dt::sessions(b);
    CHECK_EQ(ss.size(), (size_t)3);
    CHECK_EQ(ss[0].size(), (size_t)78);
    CHECK_EQ(ss[2].first, (size_t)156);
    CHECK_EQ(dt::usualSessionBars(ss), (size_t)78);
    // SET-like day: 10:00-12:30 + 14:30-16:30 local - the 2-hour lunch break stays in the day
    mkt::Bars s;
    const uint32_t t0 = kDay0 + 3 * 3600u;  // 10:00 Bangkok
    for (int i = 0; i < 30; i++) s.push_back(bar(t0 + i * 300u, 10, 10, 10, 10));
    for (int i = 0; i < 24; i++) s.push_back(bar(t0 + 16200u + i * 300u, 10, 10, 10, 10));  // 14:30
    CHECK_EQ(dt::sessions(s).size(), (size_t)1);
    // crypto: no gaps - split at 00:00 UTC
    mkt::Bars c;
    for (int i = 0; i < 288 * 2 + 10; i++) c.push_back(bar(kDay0 + i * 300u, 1, 1, 1, 1));
    const auto cs = dt::sessions(c);
    CHECK_EQ(cs.size(), (size_t)3);
    CHECK_EQ(cs[0].size(), (size_t)288);
    CHECK_EQ(cs[2].size(), (size_t)10);
    // a bar still forming is dropped
    mkt::Bars d = c;
    dt::dropOpenBars(d, 300, d.back().t + 120);
    CHECK_EQ(d.size(), c.size() - 1);
}

TEST(daytrade_opening_range) {
    mkt::Bars b;
    // the repo's TSLA example: range 354.47 .. 362.18, the 10:10 bar closes at 364.18
    const uint32_t t0 = kDay0 + 13 * 3600u + 1800u;
    b.push_back(bar(t0, 358, 362.18, 354.47, 360));
    b.push_back(bar(t0 + 300, 360, 361, 357, 359));
    b.push_back(bar(t0 + 600, 359, 362, 358, 361));
    b.push_back(bar(t0 + 900, 361, 362.5, 360, 362.0));  // a wick above, no close above: not yet
    b.push_back(bar(t0 + 1200, 362, 365, 361.5, 364.18));
    const dt::Session s{0, b.size()};
    const dt::Orb o = dt::openingRange(b, s, 3);
    CHECK(o.ok);
    CHECK(near(o.hi, 362.18));
    CHECK(near(o.lo, 354.47));
    CHECK_EQ(o.trigger, 4);
    CHECK_EQ(o.dir, 1);
    CHECK(near(o.entry, 364.18));
    CHECK(near(o.pctOver, (364.18 - 362.18) / 362.18 * 100));
    // the stop at the range midpoint, 1 R, $50 at risk -> 8 shares (the repo's numbers)
    dt::StopSpec st;
    CHECK(dt::parseStop("or_mid", st));
    const double stop = dt::stopPrice(o, 1, st, NAN);
    CHECK(near(stop, 358.325));
    const dt::Plan p = dt::makePlan(o.entry, 1, stop, 1, 50);
    CHECK(!p.err);
    CHECK(near(p.risk, 364.18 - 358.325));
    CHECK(near(p.target, 364.18 + (364.18 - 358.325)));
    CHECK_EQ(p.qty, 8L);
    CHECK(near(p.cost, 8 * 364.18));
    // a board lot of 100 (SET): 50 / 5.855 = 8.5 shares -> 0 lots
    CHECK_EQ(dt::makePlan(o.entry, 1, stop, 1, 50, 100).qty, 0L);
    // a later cut-off: nothing yet
    CHECK_EQ(dt::openingRange(b, s, 3, 1, 3).trigger, -1);
    // short side: needs a close below the low
    CHECK_EQ(dt::openingRange(b, s, 3, -1).trigger, -1);
    // the range not complete yet
    const dt::Session early{0, 2};
    CHECK(!dt::openingRange(b, early, 3).ok);
}

TEST(daytrade_stops_and_plan) {
    dt::StopSpec st;
    CHECK(dt::parseStop("pct:1.5", st) && st.rule == dt::StopRule::Pct && near(st.k, 1.5));
    CHECK(dt::parseStop("atr:2", st) && st.rule == dt::StopRule::Atr);
    CHECK(dt::parseStop("or_range", st) && st.rule == dt::StopRule::OrRange);
    CHECK(!dt::parseStop("pct:0", st));
    CHECK(!dt::parseStop("bogus", st));
    dt::Orb o;
    o.hi = 102, o.lo = 100, o.entry = 103;
    dt::parseStop("pct:2", st);
    CHECK(near(dt::stopPrice(o, 1, st, NAN), 103 * 0.98));
    dt::parseStop("or_range", st);
    CHECK(near(dt::stopPrice(o, 1, st, NAN), 100));
    CHECK(near(dt::stopPrice(o, -1, st, NAN), 102));
    // refused plans
    CHECK(dt::makePlan(103, 1, 104, 2, 100).err != nullptr);      // stop above a long's entry
    CHECK(dt::makePlan(103, 1, 102.99, 2, 100).err != nullptr);   // under 0.05 %
    const dt::Plan sh = dt::makePlan(100, -1, 102, 2, 100);       // a short
    CHECK(!sh.err && near(sh.target, 96) && sh.qty == 50);
    // ATR of a session's bars
    mkt::Bars b;
    for (int i = 0; i < 5; i++) b.push_back(bar(kDay0 + i * 300u, 10, 11, 9, 10));
    CHECK(near(dt::sessionAtr(b, 0, 4), 2));
    CHECK(isnan(dt::sessionAtr(b, 0, 1)));
}

TEST(daytrade_replay_and_odds) {
    // 20 past sessions climbing after the range (every breakout reaches 2 R), then today
    mkt::Bars b;
    for (int d = 0; d < 20; d++) addSession(b, d, 78, 100, 0.08);
    addSession(b, 20, 10, 100, 0.08);
    const auto ss = dt::sessions(b);
    CHECK_EQ(ss.size(), (size_t)21);
    dt::StopSpec st;
    const dt::History h = dt::replay(b, ss, 3, 1, st, 2, 78);
    CHECK_EQ(h.sessions, 20);
    CHECK_EQ(h.triggered, 20);
    CHECK_EQ(h.target, 20);
    CHECK(near(h.avgR, 2));
    CHECK(!strcmp(dt::verdictTh(h.target, h.stop, 2), "เอียงไปทางเป้าชัดเจน"));
    // a falling day: the stop first when one bar touches both
    dt::Plan p = dt::makePlan(100, 1, 99, 1, 0);
    mkt::Bars w;
    w.push_back(bar(kDay0, 100, 101.5, 98.5, 100));
    double r = 0;
    CHECK(dt::walk(w, 0, 1, p, r) == dt::Outcome::Stop && r == -1);
    // the Monte Carlo from today's entry: the same climbing bars -> the target almost always
    const dt::Session& today = ss.back();
    const dt::Orb o = dt::openingRange(b, today, 3);
    CHECK(o.trigger >= 0);
    const dt::Plan tp = dt::makePlan(o.entry, 1, dt::stopPrice(o, 1, st, NAN), 2, 0);
    const dt::Odds od = dt::monteCarlo(b, ss, 78, (size_t)o.trigger - today.first, tp, 500);
    CHECK_EQ(od.replays, 500);
    CHECK_EQ(od.pool, 20);
    CHECK(od.pTarget > 0.95);
    CHECK(near(od.pTarget + od.pStop + od.pNeither, 1));
    // the same seed, the same odds
    const dt::Odds od2 = dt::monteCarlo(b, ss, 78, (size_t)o.trigger - today.first, tp, 500);
    CHECK(near(od.avgR, od2.avgR));
    // break-even wording
    CHECK(!strcmp(dt::verdictTh(10, 10, 1), "ใกล้เคียงโยนเหรียญ"));
    CHECK(!strcmp(dt::verdictTh(4, 10, 2), "ใกล้จุดคุ้มทุน"));
    CHECK(!strcmp(dt::verdictTh(2, 10, 1), "เอียงไปทางจุดตัดขาดทุนชัดเจน"));
}

TEST(daytrade_daily_setups) {
    // 40 flat days at 100, then a close above the 20-day high
    mkt::Bars d;
    for (int i = 0; i < 40; i++) d.push_back(bar(kDay0 + i * 86400u, 100, 101, 99, 100 + (i % 2) * 0.5));
    d.push_back(bar(kDay0 + 40 * 86400u, 100, 104, 100, 103));
    dt::Setups s = dt::dailySetups(d);
    CHECK(s.breakout20);
    CHECK(s.reclaim20 == false);  // the prior close was not below its average by much... (100.0 vs 100.25)
    CHECK(!s.bullFlag);
    // bull flag: +15 % over 10 sessions, then 5 quiet closes
    mkt::Bars f;
    for (int i = 0; i < 20; i++) f.push_back(bar(kDay0 + i * 86400u, 100, 100, 100, 100));
    for (int i = 0; i < 10; i++) f.push_back(bar(kDay0 + (20 + i) * 86400u, 0, 0, 0, 100 + 1.6 * (i + 1)));
    for (int i = 0; i < 5; i++) f.push_back(bar(kDay0 + (30 + i) * 86400u, 0, 0, 0, 115 + (i % 2)));
    CHECK(dt::dailySetups(f).bullFlag);
    // oversold: a long fall; then a bounce
    mkt::Bars o;
    for (int i = 0; i < 40; i++) o.push_back(bar(kDay0 + i * 86400u, 0, 0, 0, 200 - 2 * i));
    CHECK(dt::dailySetups(o).oversold);
    o.push_back(bar(kDay0 + 40 * 86400u, 0, 0, 0, 125));
    CHECK(dt::dailySetups(o).bounce);
    // too short
    mkt::Bars few(d.begin(), d.begin() + 20);
    CHECK(!dt::dailySetups(few).any());
}
