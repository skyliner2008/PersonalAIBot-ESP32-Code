/**
 * @file test_anticipation.cpp
 * @brief market_anticipation (T187): the factors that wake the AI (util/WakeFactors.h) and what happens after them -
 *        market hours, the wake budget, the AI's seven-line answer and its rules, view outcomes, the summary
 *        (util/WakeLogic.h)
 */

#include <math.h>

#include "test_framework.h"
#include "util/AnticStats.h"
#include "util/CandleCache.h"
#include "util/LiveWatch.h"
#include "util/WakeLogic.h"

namespace {

constexpr uint32_t kT0 = 1790000000u - 1790000000u % 900;

/** Flat-ish M15 bars around `base` with a small zigzag (so ATR > 0 and nothing fires). */
mkt::Bars calm(int n, double base = 100, uint32_t step = 900) {
    mkt::Bars b;
    for (int i = 0; i < n; i++) {
        mkt::Bar x;
        x.t = kT0 + (uint32_t)i * step;
        const double c = base + ((i % 4) < 2 ? 0.2 : -0.2);
        x.o = base, x.c = c, x.h = std::max(x.o, x.c) + 0.3, x.l = std::min(x.o, x.c) - 0.3;
        x.v = 100;
        b.push_back(x);
    }
    return b;
}

bool has(const std::vector<wake::Hit>& hits, int factor, int dir) {
    for (const wake::Hit& h : hits) {
        if (h.factor == factor && h.dir == dir) return true;
    }
    return false;
}

wake::View view(uint32_t t, bool notify, int bias, double px, double sl, double tp) {
    wake::View v;
    v.t = t, v.sym = "OANDA:XAUUSD", v.name = "ทองคำ", v.notify = notify, v.bias = (int8_t)bias;
    v.px = px, v.atr = 2, v.sl = sl, v.tp = tp;
    return v;
}

}  // namespace

TEST(wake_factor_table) {
    CHECK_EQ((int)wake::kFactorCount, 62);  // T192: + LIVE_LEVEL, LIVE_FAST_MOVE
    CHECK_EQ((int)wake::kTfCount, 5);       // T192: M1 in front
    CHECK_EQ(wake::tfIndex("1m"), (int)wake::M1);
    CHECK_EQ((int)wake::tfSeconds(wake::M1), 60);
    // M1 = timing: touching / sweeping a level wakes there, an oscillator does not (recorded until it proves good)
    CHECK(wake::isDefaultWakeTf(wake::OB_TOUCH, wake::M1, wake::M15));
    CHECK(wake::isDefaultWakeTf(wake::LIQUIDITY_SWEEP_REJECTION, wake::M1, wake::M15));
    CHECK(!wake::isDefaultWakeTf(wake::RSI_EXIT_EXTREME, wake::M1, wake::M15));
    CHECK(!wake::isDefaultWakeTf(wake::LIQUIDITY_VOID, wake::M1, wake::M15));
    CHECK(wake::isDefaultWakeTf(wake::BOS, wake::M5, wake::M15) && wake::isDefaultWakeTf(wake::BOS, wake::H4, wake::M15));
    CHECK(wake::isDefaultWakeTf(wake::LIVE_LEVEL, wake::M1, wake::M15));
    CHECK_EQ(wake::Config().checkMinutes, 1);
    for (int f = 0; f < wake::kFactorCount; f++) {
        CHECK(wake::findFactor(wake::info(f).id) == f);  // every id is unique and found
        CHECK(strlen(wake::info(f).nameTh) > 0);
    }
    CHECK_EQ(wake::findFactor("rsi_50_cross"), (int)wake::RSI_50_CROSS);
    CHECK_EQ(wake::findFactor("NOPE"), -1);
    CHECK_EQ(wake::tfIndex("15m"), (int)wake::M15);
    CHECK_EQ(wake::tfIndex("H4"), (int)wake::H4);
    CHECK_EQ(wake::tfIndex("1d"), -1);
    CHECK_EQ(wake::tfIndex(""), (int)wake::M15);
    // RSI_50_CROSS wakes on M15 / H1 only - and always on the job's own timeframe
    CHECK(wake::isDefaultWakeTf(wake::RSI_50_CROSS, wake::M15, wake::M15));
    CHECK(!wake::isDefaultWakeTf(wake::RSI_50_CROSS, wake::M5, wake::M15));
    CHECK(wake::isDefaultWakeTf(wake::RSI_50_CROSS, wake::M5, wake::M5));
    CHECK(wake::isDefaultWakeTf(wake::SESSION_OPEN, wake::M5, wake::H4));  // fixed
    uint64_t bits = 0;
    std::string unknown;
    CHECK(wake::parseFactorList("BOS, choch;PIN_BAR", bits, unknown));
    CHECK(bits == ((1ull << wake::BOS) | (1ull << wake::CHOCH) | (1ull << wake::PIN_BAR)));
    CHECK(!wake::parseFactorList("BOS,WHAT", bits, unknown));
    CHECK(unknown == "WHAT");
}

TEST(wake_closed_bars) {
    const mkt::Bars b = calm(10);
    mkt::Bars c;
    wake::closedBars(b, 900, b.back().t + 100, c);  // the last bar is still forming
    CHECK_EQ((int)c.size(), 9);
    wake::closedBars(b, 900, b.back().t + 900, c);  // it has closed
    CHECK_EQ((int)c.size(), 10);
    wake::closedBars(b, 900, 0, c);  // no clock: the last one is taken as forming
    CHECK_EQ((int)c.size(), 9);
}

TEST(wake_scan_calm_market_is_quiet) {
    const mkt::Bars b = calm(120);
    wake::TfView v;
    std::vector<wake::Hit> hits;
    wake::scanTf(b, wake::M15, wake::kAllFactors, v, hits);
    CHECK(v.ok);
    CHECK(v.atr > 0);
    for (const wake::Hit& h : hits) CHECK(wake::info(h.factor).kind == wake::Kind::State);  // no event on a flat chart
    // too few bars: nothing at all
    wake::scanTf(calm(40), wake::M15, wake::kAllFactors, v, hits);
    CHECK(!v.ok);
}

TEST(wake_scan_breakout_candle) {
    mkt::Bars b = calm(120);
    mkt::Bar& L = b.back();
    L.o = 100, L.c = 106, L.h = 106.2, L.l = 99.9, L.v = 900;  // a huge green bar on 9x volume
    wake::TfView v;
    std::vector<wake::Hit> hits;
    wake::scanTf(b, wake::M15, wake::kAllFactors, v, hits);
    CHECK(has(hits, wake::RANGE_BREAKOUT, 1));
    CHECK(has(hits, wake::IMPULSE_CANDLE, 1));
    CHECK(has(hits, wake::VOLUME_SPIKE, 1));
    CHECK(has(hits, wake::PRICE_ANOMALY, 0));
    CHECK(has(hits, wake::RSI_50_CROSS, 1) || v.rsi > 50);
    for (const wake::Hit& h : hits) {  // a description is never cut inside a Thai character
        const size_t n = strlen(h.what);
        CHECK(n > 0 && n < sizeof(h.what));
        CHECK(wake::clip(h.what, n) == h.what);
        CHECK(((unsigned char)h.what[n - 1] & 0xC0) != 0xC0);  // (not a lead byte left alone at the end)
    }
    CHECK(wake::px(4150.256) == "4150.26" && wake::px(38.8891) == "38.889" && wake::px(6.6467) == "6.6467" && wake::px(0.61234) == "0.61234");
    // a factor the user turned off is not read
    hits.clear();
    wake::scanTf(b, wake::M15, wake::kAllFactors & ~(1ull << wake::IMPULSE_CANDLE), v, hits);
    CHECK(!has(hits, wake::IMPULSE_CANDLE, 1));
    CHECK(has(hits, wake::RANGE_BREAKOUT, 1));
    // the same bar one step back: the event was the bar before, nothing new now
    mkt::Bar next = b.back();
    next.t += 900, next.o = 106, next.c = 106.1, next.h = 106.3, next.l = 105.8, next.v = 100;
    b.push_back(next);
    hits.clear();
    wake::scanTf(b, wake::M15, wake::kAllFactors, v, hits);
    CHECK(!has(hits, wake::RANGE_BREAKOUT, 1));
    CHECK(!has(hits, wake::IMPULSE_CANDLE, 1));
}

TEST(wake_scan_pin_bar_and_inside_break) {
    mkt::Bars b = calm(120);
    mkt::Bar& L = b.back();
    L.o = 100, L.c = 100.2, L.h = 100.3, L.l = 97;  // a long lower wick
    wake::TfView v;
    std::vector<wake::Hit> hits;
    wake::scanTf(b, wake::M15, wake::kAllFactors, v, hits);
    CHECK(has(hits, wake::PIN_BAR, 1));
    CHECK(!has(hits, wake::PIN_BAR, -1));

    b = calm(120);
    const int n = (int)b.size();
    b[n - 3].h = 101.5, b[n - 3].l = 98.5;                                   // the mother bar
    b[n - 2].o = 100, b[n - 2].c = 100.1, b[n - 2].h = 100.4, b[n - 2].l = 99.7;  // inside it
    b[n - 1].o = 100.1, b[n - 1].c = 98.2, b[n - 1].h = 100.2, b[n - 1].l = 98.1;  // closes under the mother's low
    hits.clear();
    wake::scanTf(b, wake::M15, wake::kAllFactors, v, hits);
    CHECK(has(hits, wake::INSIDE_BAR_BREAK, -1));

    // NR7 + inside bar + volume absorption
    b = calm(120);
    b[n - 2].h = 101.0, b[n - 2].l = 99.0;
    b[n - 1].o = 100.0, b[n - 1].c = 100.05, b[n - 1].h = 100.08, b[n - 1].l = 99.95, b[n - 1].v = 250;
    hits.clear();
    wake::scanTf(b, wake::M15, wake::kAllFactors, v, hits);
    CHECK(has(hits, wake::NR7_INSIDE_BAR, 0));
    CHECK(has(hits, wake::VOLUME_ABSORPTION, 1));
    CHECK(has(hits, wake::RANGE_FORMED, 0));

    // Morning Star (3-bar bullish reversal)
    b = calm(120);
    b[n - 3].o = 101.5, b[n - 3].c = 99.5, b[n - 3].h = 101.6, b[n - 3].l = 99.4;
    b[n - 2].o = 99.5, b[n - 2].c = 99.6, b[n - 2].h = 99.7, b[n - 2].l = 99.3;
    b[n - 1].o = 99.6, b[n - 1].c = 101.2, b[n - 1].h = 101.3, b[n - 1].l = 99.5;
    hits.clear();
    wake::scanTf(b, wake::M15, wake::kAllFactors, v, hits);
    CHECK(has(hits, wake::STAR_PATTERN, 1));

    // Three White Soldiers
    b = calm(120);
    b[n - 4].o = 100.2, b[n - 4].c = 99.8;
    b[n - 3].o = 99.8, b[n - 3].c = 100.5, b[n - 3].h = 100.6, b[n - 3].l = 99.7;
    b[n - 2].o = 100.5, b[n - 2].c = 101.2, b[n - 2].h = 101.3, b[n - 2].l = 100.4;
    b[n - 1].o = 101.2, b[n - 1].c = 102.0, b[n - 1].h = 102.1, b[n - 1].l = 101.1;
    hits.clear();
    wake::scanTf(b, wake::M15, wake::kAllFactors, v, hits);
    CHECK(has(hits, wake::THREE_SOLDIERS_CROWS, 1));
}

TEST(wake_fixed_factors) {
    wake::TfView v[wake::kTfCount];
    for (auto& x : v) x.ok = true;
    v[wake::H4].trend = v[wake::H1].trend = v[wake::M15].trend = 1;
    CHECK_EQ(wake::htfAlignment(v), 1);
    std::vector<wake::Hit> hits;
    const mkt::Bars none;
    wake::scanFixed(v, wake::M15, "OANDA:XAUUSD", 0, none, wake::kAllFactors, 120, hits);
    CHECK(has(hits, wake::ALL_TF_ALIGNED, 1));
    CHECK(!has(hits, wake::HTF_CONFLICT, 0));
    v[wake::M15].pullbackUp = true;
    hits.clear();
    wake::scanFixed(v, wake::M15, "OANDA:XAUUSD", 0, none, wake::kAllFactors, 120, hits);
    CHECK(has(hits, wake::LTF_PULLBACK_END, 1));
    v[wake::M15].trend = -1;
    CHECK_EQ(wake::htfAlignment(v), 0);
    hits.clear();
    wake::scanFixed(v, wake::M15, "OANDA:XAUUSD", 0, none, wake::kAllFactors, 120, hits);
    CHECK(has(hits, wake::HTF_CONFLICT, 0));
    CHECK(!has(hits, wake::ALL_TF_ALIGNED, 1));
    CHECK(wake::trendLine(v) == "H4 ขาขึ้น · H1 ขาขึ้น · M15 ขาลง · M5 ไม่มีทิศ");

    // the London open (07:00 UTC), within the window - not for a stock
    const uint32_t london = 1790000000u - 1790000000u % 86400 + 7 * 3600 + 120;
    hits.clear();
    wake::scanFixed(v, wake::M15, "BINANCE:BTCUSDT", london, none, wake::kAllFactors, 120, hits);
    CHECK(has(hits, wake::SESSION_OPEN, 0));
    hits.clear();
    wake::scanFixed(v, wake::M15, "BINANCE:BTCUSDT", london + 3600, none, wake::kAllFactors, 120, hits);
    CHECK(!has(hits, wake::SESSION_OPEN, 0));
    hits.clear();
    wake::scanFixed(v, wake::M15, "NASDAQ:AAPL", london, none, wake::kAllFactors, 120, hits);
    CHECK(!has(hits, wake::SESSION_OPEN, 0));

    // a strong dollar bar: down for gold, up for USDJPY; a strong bitcoin bar moves the other coins with it
    mkt::Bars dxy = calm(60, 100, 3600);
    dxy.back().o = 100, dxy.back().c = 102, dxy.back().h = 102.1, dxy.back().l = 99.9;
    hits.clear();
    wake::scanFixed(v, wake::M15, "OANDA:XAUUSD", 0, dxy, wake::kAllFactors, 120, hits);
    CHECK(has(hits, wake::DXY_MOVE, -1));
    hits.clear();
    wake::scanFixed(v, wake::M15, "OANDA:USDJPY", 0, dxy, wake::kAllFactors, 120, hits);
    CHECK(has(hits, wake::DXY_MOVE, 1));
    hits.clear();
    wake::scanFixed(v, wake::M15, "BINANCE:ETHUSDT", 0, dxy, wake::kAllFactors, 120, hits);
    CHECK(has(hits, wake::CRYPTO_BROAD_MOVE, 1));
    CHECK(!strcmp(wake::intermarketSymbol("OANDA:XAUUSD"), "TVC:DXY"));
    CHECK(!strcmp(wake::intermarketSymbol("BINANCE:ETHUSDT"), "BINANCE:BTCUSDT"));
    CHECK(!strcmp(wake::intermarketSymbol("BINANCE:BTCUSDT"), ""));
    CHECK(!strcmp(wake::intermarketSymbol("SET:PTT"), ""));
}

TEST(wake_market_hours) {
    CHECK(wake::marketOf("BINANCE:BTCUSDT") == wake::Market::Crypto);
    CHECK(wake::marketOf("OANDA:XAUUSD") == wake::Market::Fx);
    CHECK(wake::marketOf("TVC:GOLD") == wake::Market::Fx);
    CHECK(wake::marketOf("SET:PTT") == wake::Market::Other);
    // 2026-07-01 is daylight time, 2026-12-01 is not; the change days themselves
    CHECK(wake::usDst(1782864000u));                 // 2026-07-01 00:00 UTC
    CHECK(!wake::usDst(1796083200u));                // 2026-12-01
    CHECK(!wake::usDst(1772953200u - 1));            // 2026-03-08 06:59:59 UTC
    CHECK(wake::usDst(1772953200u));                 // 2026-03-08 07:00 UTC
    CHECK(wake::usDst(1793512800u - 1));             // 2026-11-01 05:59:59 UTC
    CHECK(!wake::usDst(1793512800u));
    // Wednesday 2026-11-11 08:00 UTC: open; the weekend: closed (winter: Friday 22:00 UTC .. Sunday 22:00 UTC)
    const uint32_t wed = 1794355200u + 8 * 3600;     // 2026-11-11 08:00 UTC
    wake::MarketStatus s = wake::marketStatus(wake::Market::Fx, wed);
    CHECK(s.open);
    CHECK_EQ(s.minutesToWeeklyClose, (2 * 24 + 14) * 60);  // to Friday 22:00 UTC
    const uint32_t fri = 1794355200u + 2 * 86400;    // 2026-11-13 00:00 UTC
    CHECK(wake::marketStatus(wake::Market::Fx, fri + 21 * 3600 + 1800).open);
    CHECK_EQ(wake::marketStatus(wake::Market::Fx, fri + 21 * 3600 + 1800).minutesToWeeklyClose, 30);
    CHECK(!wake::marketStatus(wake::Market::Fx, fri + 22 * 3600).open);
    CHECK(!wake::marketStatus(wake::Market::Fx, fri + 86400 + 3600).open);        // Saturday
    CHECK(!wake::marketStatus(wake::Market::Fx, fri + 2 * 86400 + 21 * 3600).open);  // Sunday 21:00 UTC
    CHECK(wake::marketStatus(wake::Market::Fx, fri + 2 * 86400 + 22 * 3600).open);
    CHECK(wake::marketStatus(wake::Market::Crypto, fri + 86400).open);
    CHECK_EQ(wake::marketStatus(wake::Market::Crypto, fri + 86400).minutesToWeeklyClose, -1);
    // a stock tells by its candles
    CHECK(!wake::staleMarket(wed - 600, 300, wed));
    CHECK(wake::staleMarket(wed - 4 * 3600, 300, wed));
}

TEST(wake_governor_cooldown_and_budget) {
    wake::JobState js;
    wake::Config cfg;
    uint32_t barT[wake::kTfCount] = {kT0, kT0, kT0, kT0, kT0};
    wake::Hit e;
    e.factor = wake::RSI_50_CROSS, e.tf = wake::M15, e.dir = 1;
    std::vector<wake::Hit> ev = {e};
    // a look does not use the cooldown up
    CHECK_EQ((int)wake::freshEvents(js, ev, barT, 3, false).size(), 1);
    CHECK_EQ((int)wake::freshEvents(js, ev, barT, 3, true).size(), 1);
    CHECK_EQ((int)wake::freshEvents(js, ev, barT, 3, true).size(), 0);  // the same bar again
    barT[wake::M15] = kT0 + 3 * 900;
    CHECK_EQ((int)wake::freshEvents(js, ev, barT, 3, true).size(), 0);  // 3 bars later: still cooling
    barT[wake::M15] = kT0 + 4 * 900;
    CHECK_EQ((int)wake::freshEvents(js, ev, barT, 3, true).size(), 1);
    // the other direction and another timeframe are their own events
    std::vector<wake::Hit> other = ev;
    other[0].dir = -1;
    CHECK_EQ((int)wake::freshEvents(js, other, barT, 3, true).size(), 1);
    other[0].dir = 1, other[0].tf = wake::H1;
    CHECK_EQ((int)wake::freshEvents(js, other, barT, 3, true).size(), 1);
    wake::pruneFired(js, kT0 + 4 * 900 + 6 * 900, 3);  // M15 entries past 5 bars go, the H1 one stays
    CHECK_EQ((int)js.fired.size(), 1);

    wake::Usage u;
    const uint32_t now = kT0 + 86400;
    cfg.hourlyBudget = 2, cfg.dailyBudget = 3;
    {  // T192: judged by the Live model (the default) - no hourly / daily budget, wakes 20 s apart
        wake::JobState jl;
        wake::Usage ul;
        CHECK(cfg.liveJudge);
        for (int i = 0; i < 10; i++) {
            CHECK(wake::decide(jl, ul, cfg, now + i * 25).allowed);
            wake::registerWake(jl, ul, now + i * 25);
        }
        CHECK(!wake::decide(jl, ul, cfg, now + 9 * 25 + 10).allowed);  // 10 s after the last one
        CHECK_EQ(ul.count, 10);  // still counted (the list shows it)
    }
    cfg.liveJudge = false;  // the text model: the budgets apply
    js = wake::JobState();
    CHECK(wake::decide(js, u, cfg, now).allowed);
    wake::registerWake(js, u, now);
    CHECK(!wake::decide(js, u, cfg, now + 30).allowed);  // the one-minute gap
    CHECK(wake::decide(js, u, cfg, now + 61).allowed);
    wake::registerWake(js, u, now + 61);
    CHECK(!wake::decide(js, u, cfg, now + 200).allowed);  // 2 an hour
    CHECK(wake::decide(js, u, cfg, now + 3700).allowed);
    wake::registerWake(js, u, now + 3700);
    CHECK_EQ(u.count, 3);
    CHECK(!wake::decide(js, u, cfg, now + 7400).allowed);  // 3 a day
    CHECK(wake::decide(js, u, cfg, (now / 86400 + 1) * 86400 + 10).allowed);  // a new day
    CHECK_EQ(u.count, 0);

    // an event that could not wake is carried for ten minutes
    js = wake::JobState();
    wake::defer(js, ev, now);
    wake::defer(js, ev, now + 60);  // not twice
    CHECK_EQ((int)js.deferred.size(), 1);
    CHECK(wake::hasDeferred(js, now + 500));
    CHECK(!wake::hasDeferred(js, now + 700));
    CHECK_EQ((int)wake::takeDeferred(js, now + 500).size(), 1);
    CHECK(js.deferred.empty());
    const wake::Config c2 = wake::clampConfig({999, 99999, -5, 0, ~0ull});
    CHECK_EQ(c2.hourlyBudget, 60);
    CHECK_EQ(c2.dailyBudget, 1000);
    CHECK_EQ(c2.cooldownBars, 0);
    CHECK_EQ(c2.checkMinutes, 1);
    CHECK(c2.disabled == wake::kAllFactors);

    // wall-clock tick alignment to second :03 of the minute across boards
    const uint64_t m0 = (uint64_t)kT0 * 1000ULL;
    CHECK_EQ((int)wake::nextTickDelayMs(0, 1), 60000);
    CHECK_EQ((int)wake::nextTickDelayMs(m0, 1), 3000);
    CHECK_EQ((int)wake::nextTickDelayMs(m0 + 3000, 1), 60000);
    CHECK_EQ((int)wake::nextTickDelayMs(m0 + 12500, 1), 50500);
    CHECK_EQ((int)wake::nextTickDelayMs(m0 + 2000, 1), 61000);  // < 1.5 s before :03 -> waits for the next minute
    // T190: a board's own extra offset (1.0-4.0 s): :03 + 2.5 s = :05.5
    CHECK_EQ((int)wake::nextTickDelayMs(m0, 1, 2500), 5500);
    CHECK_EQ((int)wake::nextTickDelayMs(m0 + 5500, 1, 2500), 60000);
    CHECK_EQ((int)wake::nextTickDelayMs(m0 + 3000, 1, 2500), 2500);  // the phone's :03 is not this board's tick
}

TEST(wake_learning) {
    wake::Learn l;
    // BOS on M5 is in its wake set; 40 losing samples demote it
    CHECK(wake::tfVerdict(l, wake::BOS, wake::M5, wake::M15) == wake::TfVerdict::Wake);
    for (int i = 0; i < 39; i++) l.add(wake::BOS, wake::M5, -0.5);
    CHECK(wake::tfVerdict(l, wake::BOS, wake::M5, wake::M15) == wake::TfVerdict::Wake);
    l.add(wake::BOS, wake::M5, -0.5);
    CHECK(wake::tfVerdict(l, wake::BOS, wake::M5, wake::M15) == wake::TfVerdict::Demoted);
    CHECK(!wake::wakes(wake::tfVerdict(l, wake::BOS, wake::M5, wake::M15)));
    // EMA_CROSS on M5 is outside its set: recorded only, until it proves good
    CHECK(wake::tfVerdict(l, wake::EMA_CROSS, wake::M5, wake::M15) == wake::TfVerdict::Record);
    for (int i = 0; i < 40; i++) l.add(wake::EMA_CROSS, wake::M5, i % 4 ? 0.8 : -0.4);
    CHECK(wake::tfVerdict(l, wake::EMA_CROSS, wake::M5, wake::M15) == wake::TfVerdict::Promoted);
    CHECK(wake::describeStat(l, wake::EMA_CROSS, wake::M5).find("n=40") == 0);
    CHECK(wake::describeStat(l, wake::PIN_BAR, wake::H1) == "ยังไม่มีสถิติ");
    {  // T190: a few samples -> " (ตัวอย่างน้อย)" whole (96 B cut it mid-character: "น้�" in the AI's prompt)
        wake::Learn few;
        for (int i = 0; i < 5; i++) few.add(wake::RANGE_BREAKOUT, wake::M15, i % 5 ? 2.5 : -0.3);
        const std::string s = wake::describeStat(few, wake::RANGE_BREAKOUT, wake::M15);
        CHECK(s.size() > 6 && s.compare(s.size() - strlen("(ตัวอย่างน้อย)"), std::string::npos, "(ตัวอย่างน้อย)") == 0);
    }

    // a pending event is measured 12 bars after its bar, in ATR toward its side
    mkt::Bars b = calm(40);
    for (int i = 20; i < 40; i++) b[i].c = 100 + (i - 19) * 0.5;  // climbs after bar 19
    std::vector<wake::Pending> pend;
    const uint32_t hash = wake::symHash("OANDA:XAUUSD");
    pend.push_back({wake::PIN_BAR, wake::M15, 1, b[19].t, 100, 2, hash});
    pend.push_back({wake::PIN_BAR, wake::M15, 1, b[35].t, 100, 2, hash});              // not 12 bars yet
    pend.push_back({wake::PIN_BAR, wake::M15, 1, b[19].t, 100, 2, hash + 1});          // another symbol
    pend.push_back({wake::PIN_BAR, wake::M15, 1, b[0].t - 900, 100, 2, hash});         // before the window
    wake::Learn l2;
    CHECK_EQ(wake::resolvePending(pend, l2, hash, wake::M15, b), 1);
    CHECK_EQ((int)pend.size(), 2);
    CHECK_EQ((int)l2.s[wake::PIN_BAR][wake::M15].n, 1);
    CHECK(fabs(l2.s[wake::PIN_BAR][wake::M15].sumR - (b[31].c - 100) / 2) < 1e-6);  // bar 20 + 11
}

TEST(wake_verdict_parse) {
    wake::Verdict v;
    CHECK(wake::parseVerdict("DECISION: NOTIFY\nBIAS: BUY\nLEVEL_SL: 4,128.50\nLEVEL_TP: 4176\nCONFIDENCE: 68%\n"
                             "REASON_TH: ย่อจบที่โซน Fib.\nSUMMARY_TH: ทองย่อจบ swing: 4050 ยังยืน มุมมอง BUY.",
                             v));
    CHECK(v.notify);
    CHECK_EQ(v.bias, 1);
    CHECK(fabs(v.sl - 4128.5) < 1e-9);
    CHECK(fabs(v.tp - 4176) < 1e-9);
    CHECK_EQ(v.confidence, 68);
    CHECK(v.reason == "ย่อจบที่โซน Fib");
    CHECK(v.summary == "ทองย่อจบ swing: 4050 ยังยืน มุมมอง BUY");  // "swing:" is not a field
    CHECK(fabs(v.rr(4150) - 26.0 / 21.5) < 1e-9);
    // squeezed into one line, markdown around the names, no levels
    CHECK(wake::parseVerdict("**DECISION:** SKIP **BIAS:** NEUTRAL LEVEL_SL: - LEVEL_TP: - CONFIDENCE: 0 REASON_TH: ไม่ชัดเจน", v));
    CHECK(!v.notify);
    CHECK_EQ(v.bias, 0);
    CHECK(v.sl == 0 && v.tp == 0);
    CHECK_EQ(v.confidence, 0);
    CHECK(v.summary == "ไม่ชัดเจน");  // no summary: the reason stands in
    CHECK(v.rr(4150) == 0);
    CHECK(wake::parseVerdict("decision: veto\nbias: sell", v));
    CHECK(!v.notify && v.bias == -1);
    CHECK(!wake::parseVerdict("ผมคิดว่าน่าจะขึ้น", v));
    CHECK(!wake::parseVerdict("DECISION: MAYBE", v));
    CHECK(!wake::parseVerdict("", v));
}

TEST(wake_verdict_rules) {
    auto make = [](int bias, double sl, double tp) {
        wake::Verdict v;
        v.notify = true, v.bias = bias, v.sl = sl, v.tp = tp, v.reason = "เหตุผล", v.summary = "สรุป";
        return v;
    };
    // levels on the wrong side / a slipped decimal are dropped
    wake::Verdict v = make(1, 4160, 4140);
    wake::sanitize(v, 4150);
    CHECK(v.sl == 0 && v.tp == 0);
    v = make(-1, 4160, 415);
    wake::sanitize(v, 4150);
    CHECK(v.sl == 4160 && v.tp == 0);
    // a good BUY passes untouched
    v = make(1, 4128, 4176);
    wake::applyRules(v, 4150, 12, 0);
    CHECK(v.notify && v.sl == 4128);
    // the stop 0.5 ATR away is widened to 1 ATR; the target still pays 1:1 -> told with the new stop
    v = make(1, 4144, 4176);
    wake::applyRules(v, 4150, 12, 0);
    CHECK(v.notify);
    CHECK(fabs(v.sl - 4138) < 1e-9);
    CHECK(v.summary.find("ระบบปรับ SL") != std::string::npos);
    // ... the target too near once widened -> SKIP, the system's own reason first
    v = make(-1, 4153, 4141);
    wake::applyRules(v, 4150, 12, 0);
    CHECK(!v.notify);
    CHECK(v.reason.find("ระบบไม่แจ้ง: SL") == 0);
    // reward : risk under 1:1 -> SKIP; no levels with a side -> SKIP
    v = make(1, 4130, 4160);
    wake::applyRules(v, 4150, 12, 0);
    CHECK(!v.notify);
    CHECK(v.reason.find("RR 1:0.50") != std::string::npos);
    v = make(1, 0, 0);
    wake::applyRules(v, 4150, 12, 0);
    CHECK(!v.notify);
    // against H4 / H1 / M15 lined up -> SKIP, the side kept
    v = make(-1, 4170, 4120);
    wake::applyRules(v, 4150, 12, 1);
    CHECK(!v.notify);
    CHECK_EQ(v.bias, -1);
    CHECK(v.reason.find("สวนเทรนด์") != std::string::npos);
    v = make(1, 4128, 4176);
    wake::applyRules(v, 4150, 12, 1);  // with the trend: fine
    CHECK(v.notify);
    // a neutral NOTIFY (something to watch) has no levels to check
    v = make(0, 0, 0);
    wake::applyRules(v, 4150, 12, -1);
    CHECK(v.notify);
}

TEST(wake_view_outcomes) {
    // M15 bars from kT0; the view is given 5 minutes into bar 2, M5 bars cover the rest of that bar
    mkt::Bars b = calm(70);
    mkt::Bars m5;
    for (int i = 0; i < 12; i++) {
        mkt::Bar x;
        x.t = kT0 + (uint32_t)i * 300;
        x.o = x.c = 100, x.h = 100.3, x.l = 99.7;
        m5.push_back(x);
    }
    const uint32_t t = b[2].t + 300;
    // BUY at 100, stop 98, target 103: the price reaches 103 on bar 5 -> TP, +1.5R on the 3rd bar after
    mkt::Bars up = b;
    up[5].h = 103.2;
    wake::View v = view(t, true, 1, 100, 98, 103);
    CHECK(wake::evaluateView(v, up, 900, m5));
    CHECK(v.status == wake::ViewStatus::Tp);
    CHECK(fabs(v.r - 1.5) < 1e-9);
    CHECK_EQ(v.bars, 3);
    CHECK(!wake::evaluateView(v, up, 900, m5));  // closed: not again
    // the low of bar 2 before the view (M5 says it came earlier) must not count as the stop
    mkt::Bars early = b;
    early[2].l = 97;
    v = view(t, true, 1, 100, 98, 103);
    CHECK(wake::evaluateView(v, early, 900, m5));
    CHECK(v.status == wake::ViewStatus::Expired);  // (never the stop: 48 quiet bars later)
    // ... without M5 the whole forming bar counts (the careful reading)
    v = view(t, true, 1, 100, 98, 103);
    CHECK(wake::evaluateView(v, early, 900, mkt::Bars()));
    CHECK(v.status == wake::ViewStatus::Sl);
    CHECK(v.r == -1);
    // one bar through both levels = the stop
    mkt::Bars both = b;
    both[6].h = 104, both[6].l = 97;
    v = view(t, true, 1, 100, 98, 103);
    CHECK(wake::evaluateView(v, both, 900, m5));
    CHECK(v.status == wake::ViewStatus::Sl);
    // a SELL mirrors
    mkt::Bars down = b;
    down[4].l = 96.5;
    v = view(t, true, -1, 100, 102, 97);
    CHECK(wake::evaluateView(v, down, 900, m5));
    CHECK(v.status == wake::ViewStatus::Tp);
    // nothing reached in 48 bars: expired, with the move so far in R
    v = view(t, true, 1, 100, 98, 103);
    CHECK(wake::evaluateView(v, b, 900, m5));
    CHECK(v.status == wake::ViewStatus::Expired);
    CHECK_EQ(v.bars, 48);
    CHECK(fabs(v.r) < 0.2);
    // ... and too few bars yet: still open
    v = view(t, true, 1, 100, 98, 103);
    CHECK(!wake::evaluateView(v, calm(20), 900, m5));
    // a SKIP is measured 12 bars later: how far the price went
    mkt::Bars ran = b;
    for (int i = 3; i < 70; i++) ran[i].c = 108;
    v = view(t, false, 0, 100, 0, 0);
    CHECK(wake::evaluateView(v, ran, 900, m5));
    CHECK(v.status == wake::ViewStatus::Closed);
    CHECK(fabs(v.move - 4) < 1e-9);  // 8 / ATR 2
    CHECK(wake::describeView(v, 108, t + 7200).find("ครบ 12 แท่ง") != std::string::npos);
    v = view(t, true, 1, 100, 98, 103);
    CHECK(wake::describeView(v, 101, t + 600).find("+0.50R ไปตามทิศ") != std::string::npos);
}

TEST(wake_summary) {
    const uint32_t now = kT0 + 10 * 86400;
    const int32_t th = 7 * 3600;
    wake::Period p = wake::period("", now, th);
    CHECK(p.start == now - 86400);
    CHECK(wake::period("7d", now, th).start == now - 7 * 86400);
    CHECK(wake::period("12h", now, th).start == now - 12 * 3600);
    CHECK(wake::period("all", now, th).start == 0);
    const wake::Period today = wake::period("today", now, th);
    CHECK((today.start + th) % 86400 == 0);
    CHECK(today.start <= now && now - today.start < 86400);

    std::vector<wake::View> views;
    CHECK(wake::buildSummary(views, "", p, now, th).find("ยังไม่มีผลการคาดการณ์ล่วงหน้า") == 0);
    wake::View a = view(now - 3600, true, 1, 4150, 4128, 4176);
    a.status = wake::ViewStatus::Tp, a.r = 1.18, a.confidence = 68, a.reason = "ย่อจบที่โซน Fib";
    wake::View b = view(now - 7200, true, -1, 4160, 4175, 4130);
    b.status = wake::ViewStatus::Sl, b.r = -1;
    wake::View c = view(now - 1800, false, 0, 4155, 0, 0);
    c.reason = "โครงสร้างขัดแย้งกัน ยังไม่ชัดเจน", c.confidence = 0;
    wake::View d = view(now - 900, false, -1, 4156, 4170, 4130);
    d.reason = "ระบบไม่แจ้ง: AI เสนอ SELL สวนเทรนด์ H4/H1/M15 ที่เรียงเป็นขาขึ้น — ไส้บนยาว";
    wake::View old = view(now - 3 * 86400, true, 1, 4000, 3980, 4040);
    wake::View btc = view(now - 600, false, 0, 84000, 0, 0);
    btc.sym = "BINANCE:BTCUSDT", btc.name = "Bitcoin", btc.reason = "ตลาดเงียบ";
    views = {a, b, c, d, old, btc};
    const std::string s = wake::buildSummary(views, "ทอง", p, now, th);
    CHECK(s.find("ปลุก AI 4 ครั้ง → แจ้งเตือน (NOTIFY) 2 ครั้ง · ไม่แจ้ง (SKIP) 2 ครั้ง") != std::string::npos);
    CHECK(s.find("คาดการณ์ BUY 1 · SELL 1") != std::string::npos);
    CHECK(s.find("ชน TP 1 · ชน SL 1 · หมดเวลา 0 · ยังติดตาม 0 · รวม +0.18R") != std::string::npos);
    CHECK(s.find("เป็นกลาง 1 · เอียง BUY 0 · เอียง SELL 1") != std::string::npos);
    CHECK(s.find("โครงสร้างแต่ละไทม์เฟรมขัดแย้งกัน 1 ครั้ง") != std::string::npos);
    CHECK(s.find("ระบบตัดเพราะ AI เสนอสวนเทรนด์ใหญ่") != std::string::npos);
    CHECK(s.find("Bitcoin") == std::string::npos);
    // every asset, a week: the old alert and bitcoin are in
    const std::string all = wake::buildSummary(views, "", wake::period("7d", now, th), now, th);
    CHECK(all.find("ปลุก AI 6 ครั้ง") != std::string::npos);
    CHECK(all.find("ทุกสินทรัพย์ (") != std::string::npos);
    // T219: the board's way - reasons tallied one by one and dropped, the printed few put back - says the same
    {
        std::vector<wake::View> many = views;
        for (int k = 0; k < 7; k++) {  // more alerts than the 5 printed, so a dropped reason would show
            wake::View n = view(now - 5000 - k * 60, true, 1, 4150, 4128, 4176);
            n.reason = "เหตุผลแจ้ง " + std::to_string(k);
            many.push_back(n);
        }
        const wake::Period wk = wake::period("7d", now, th);
        std::vector<wake::View> slim;
        std::vector<size_t> from;
        for (size_t k = 0; k < many.size(); k++) {
            if (many[k].t < wk.start || !wake::matchesSymbol(many[k].sym, many[k].name, "")) continue;
            wake::View v = many[k];
            v.reason.clear();
            slim.push_back(v), from.push_back(k);
        }
        const std::vector<size_t> order = wake::newestFirst(slim);
        wake::SkipCats cats;
        for (size_t k : order) {
            if (!slim[k].notify) wake::addSkipReason(many[from[k]].reason, cats);
        }
        wake::sortSkipCats(cats);
        const std::vector<size_t> keep = wake::summaryReasonIndexes(slim, order);
        CHECK(keep.size() == 6);  // 5 alerts + the newest SKIP
        for (size_t k : keep) slim[k].reason = many[from[k]].reason;
        const std::string full = wake::buildSummary(many, "", wk, now, th);
        CHECK(wake::buildSummary(slim, "", wk, now, th, &cats) == full);
        CHECK(full.find("เหตุผลแจ้ง") != std::string::npos);
    }
    CHECK(wake::matchesSymbol("BINANCE:BTCUSDT", "Bitcoin / TetherUS", "btc"));
    CHECK(wake::matchesSymbol("OANDA:XAUUSD", "ทองคำ", "OANDA:XAUUSD"));
    CHECK(!wake::matchesSymbol("OANDA:XAUUSD", "ทองคำ", "BTC"));
    // never cut inside a Thai character
    CHECK(wake::clip("กขค", 4) == "ก");
    CHECK(wake::clip("abc", 10) == "abc");
}

TEST(wake_prompt) {
    wake::PromptInput in;
    in.name = "ทองคำ", in.symbol = "OANDA:XAUUSD", in.jobTf = wake::M15, in.price = 4150, in.atr = 12;
    in.events = "• [M15] RSI ตัดขึ้นเหนือ 50 → ชี้ BUY\n", in.eventCount = 1;
    in.digest = "[H4] โครงสร้างขาขึ้น\n", in.trends = "H4 ขาขึ้น · H1 ขาขึ้น · M15 ขาขึ้น", in.align = 1;
    const std::string p = wake::buildPrompt(in);
    CHECK(p.find("TF หลัก M15 · ราคาปัจจุบัน 4150.00") != std::string::npos);
    CHECK(p.find("เหตุการณ์ที่ปลุกคุณ (1 รายการ)") != std::string::npos);
    CHECK(p.find("ห้ามตอบ NOTIFY + SELL") != std::string::npos);
    CHECK(p.find("ATR14 = 12.000") != std::string::npos);
    CHECK(p.find("SUMMARY_TH:") != std::string::npos);
    CHECK(p.find("มุมมองที่คุณเคยให้") == std::string::npos);  // none yet
    CHECK(p.find("ถ้าช่วงนี้ชน SL บ่อย") != std::string::npos);  // T217: the app's line
    CHECK(p.find("PDH/PDL (สูง/ต่ำของเมื่อวาน)") == std::string::npos);  // no daily levels: not told to look at them
    CHECK(wake::timeLine(1794355200u + 8 * 3600) == "Wed 2026-11-11 08:00 UTC · session LONDON");
    // T217: its record and the day's levels
    in.record = "สถิติมุมมองที่ติดตามจบแล้ว (มี SL/TP) 30 วัน — ทั้งหมด 3 ครั้ง\n";
    in.daily = "ระดับรายวัน/รายสัปดาห์ (...): เมื่อวาน PDH 4170.00 (+1.7) PDL 4120.00 (-2.5)\n";
    const std::string q = wake::buildPrompt(in);
    CHECK(q.find("มุมมองที่คุณเคยให้บนสินทรัพย์นี้") != std::string::npos && q.find("30 วัน — ทั้งหมด 3 ครั้ง") != std::string::npos);
    CHECK(q.find("[H4] โครงสร้างขาขึ้น\nระดับรายวัน/รายสัปดาห์") != std::string::npos);  // right under the timeframes
    CHECK(q.find("PDH/PDL (สูง/ต่ำของเมื่อวาน)") != std::string::npos);
}

// T216: the audit names the shown level a stop / target sits on (H4..M5 - the levels the digest shows)
TEST(wake_nearest_level) {
    wake::TfView v[wake::kTfCount];
    CHECK(wake::nearestLevel(v, 3870, 7).tf < 0);  // nothing shown
    v[wake::M1].ok = true;                          // M1's levels are not in the digest: never named
    v[wake::M1].lv.resistance[0] = {3870.1, 3, 0};
    CHECK(wake::nearestLevel(v, 3870, 7).tf < 0);
    v[wake::M5].ok = true;
    v[wake::M5].lv.resistance[0] = {3871.2, 2, 0};
    v[wake::M5].lv.support[0] = {3850.0, 2, 0};
    v[wake::H1].ok = true;
    v[wake::H1].obBear[0] = 3880, v[wake::H1].obBear[1] = 3886;
    v[wake::H4].ok = true;
    v[wake::H4].lv.support[0] = {3832.5, 4, 0};
    wake::NearLevel n = wake::nearestLevel(v, 3871.9, 7);  // a SELL's stop just over the M5 resistance
    CHECK(n.tf == wake::M5 && !strcmp(n.kind, "R") && n.price == 3871.2);
    CHECK(fabs(n.distAtr - 0.1) < 1e-9);
    n = wake::nearestLevel(v, 3887, 7);  // over the H1 supply block's top
    CHECK(n.tf == wake::H1 && !strcmp(n.kind, "OBs") && n.price == 3886);
    n = wake::nearestLevel(v, 3833, 7);
    CHECK(n.tf == wake::H4 && !strcmp(n.kind, "S") && n.distAtr > 0);
    CHECK(wake::nearestLevel(v, 0, 7).tf < 0 && wake::nearestLevel(v, 3870, 0).tf < 0);
}

// T217: TradingView's gold daily bars (the open = the session's, 22:00 UTC) -> PDH / PDL / PWH / PWL + today's range
TEST(wake_day_levels) {
    const uint32_t wed = 1794355200u;  // 2026-11-11 00:00 UTC
    auto day = [&](int fromWed, double h, double l) {  // the session that opens 22:00 UTC that day
        mkt::Bar b;
        b.t = (uint32_t)((int64_t)wed + fromWed * 86400 + 22 * 3600);
        b.o = b.c = (h + l) / 2, b.h = h, b.l = l;
        return b;
    };
    mkt::Bars d1 = {day(-6, 4107.09, 4029.83),  // Friday 11-06's bar (the week before last)
                    day(-3, 4148.71, 4054.39), day(-2, 4146.74, 4013.64), day(-1, 4067.10, 3982.68), day(0, 4000.73, 3852.58),
                    day(1, 3923.09, 3867.67),   // Friday 11-13
                    day(4, 3901.37, 3832.46)};  // Monday 11-16 (Sunday 22:00)
    const uint32_t dayStart = (uint32_t)(wed + 5 * 86400 + 22 * 3600);  // Tuesday 11-17's session, still forming
    const uint32_t now = wed + 6 * 86400 + 17 * 3600 + 42 * 60;
    CHECK(wake::weekOf(d1[1].t) == wake::weekOf(d1[5].t));   // Sunday evening's session = Monday's week
    CHECK(wake::weekOf(d1[0].t) + 1 == wake::weekOf(d1[1].t));
    CHECK(wake::weekOf(d1[6].t) == wake::weekOf(dayStart));
    wake::DayLevels dl = wake::dayLevels(d1, dayStart, now);
    CHECK(dl.prevDay && dl.pdh == 3901.37 && dl.pdl == 3832.46);
    CHECK(dl.prevWeek && dl.pwh == 4148.71 && dl.pwl == 3852.58);  // Monday 11-09 .. Friday 11-13 (not 11-06)
    CHECK(!dl.today);
    mkt::Bars m5 = calm(3, 3870);
    m5[0].t = dayStart - 300, m5[0].h = 3999, m5[0].l = 3700;  // before today's open: not today's
    m5[1].t = dayStart + 600, m5[1].h = 3891.07, m5[1].l = 3850;
    m5[2].t = dayStart + 900, m5[2].h = 3860, m5[2].l = 3836.96;
    wake::addToday(dl, m5);
    wake::addToday(dl, 3865.62);
    CHECK(dl.today && dl.dh == 3891.07 && dl.dl == 3836.96);
    std::string line = wake::dayLine(dl, 3865.62, 8, "M15");
    CHECK(line.find("ATR ของ M15, + = อยู่เหนือราคา): วันนี้ สูงสุด 3891.07 (+3.2)") != std::string::npos);  // (whole: was cut)
    CHECK(line.find("PDH 3901.37 (+4.5)") != std::string::npos);
    CHECK(line.find("PDL 3832.46 (-4.1)") != std::string::npos);
    CHECK(line.find("PWH 4148.71") != std::string::npos && line.find("PWL 3852.58") != std::string::npos);
    CHECK(line.find("ราคาอยู่ 53% ของกรอบวันนี้") != std::string::npos);
    CHECK(line.find("ราคาอยู่ใกล้") == std::string::npos);
    line = wake::dayLine(dl, 3855, 8, "M15");  // 0.3 ATR over last week's low
    CHECK(line.find("ราคาอยู่ใกล้ PWL") != std::string::npos);
    // Monday's session: yesterday = Friday, last week = 11-09 .. 11-13
    mkt::Bars toFri(d1.begin(), d1.end() - 1);
    dl = wake::dayLevels(toFri, d1[6].t, d1[6].t + 3600);
    CHECK(dl.pdh == 3923.09 && dl.pwh == 4148.71 && dl.pwl == 3852.58);
    CHECK(wake::dayLine(wake::DayLevels(), 3865, 8, "M15").empty());
    // the audit names a stop at yesterday's high
    wake::TfView v[wake::kTfCount];
    dl = wake::dayLevels(d1, dayStart, now);
    wake::NearLevel n = wake::nearestLevel(v, 3903, 8, nullptr, &dl);
    CHECK(n.tf == wake::kNearDay && !strcmp(n.kind, "PDH") && !strcmp(n.tfName(), "day"));
    CHECK(fabs(n.distAtr - (3903 - 3901.37) / 8) < 1e-9);
    // the daily bars' picture comes first
    wake::TfView d1v;
    d1v.ok = true, d1v.trend = -1, d1v.close = 3865.62, d1v.atr = 60, d1v.rsi = 40, d1v.adx = 30;
    v[wake::H4].ok = true, v[wake::H4].trend = 1;
    CHECK(wake::trendLine(v, &d1v) == "D1 ขาลง · H4 ขาขึ้น");
    CHECK(wake::trendLine(v) == "H4 ขาขึ้น");
    CHECK(wake::digest(v, &d1v).find("[D1] โครงสร้างขาลง") == 0);
    CHECK(wake::digest(v).find("[D1]") == std::string::npos);
}

// T217: its own results in the prompt - the last 24 hours (the stops just hit in a row) and 30 days
TEST(wake_record) {
    const uint32_t now = kT0 + 10 * 86400;
    auto done = [&](uint32_t ago, int bias, wake::ViewStatus st, double r) {
        wake::View v = view(now - ago, true, bias, 100, bias > 0 ? 98 : 102, bias > 0 ? 103 : 97);
        v.status = st, v.r = r;
        return v;
    };
    std::vector<wake::View> views = {
        done(5 * 3600, -1, wake::ViewStatus::Tp, 1.5), done(3 * 3600, -1, wake::ViewStatus::Sl, -1),
        done(2 * 3600, -1, wake::ViewStatus::Sl, -1),  done(40 * 60, -1, wake::ViewStatus::Sl, -1),
        done(30 * 3600, 1, wake::ViewStatus::Tp, 1),  // older than a day
        view(now - 600, false, -1, 100, 102, 97),     // a SKIP
        view(now - 300, true, -1, 100, 102, 97),      // still open
    };
    wake::View btc = done(3600, 1, wake::ViewStatus::Sl, -1);
    btc.sym = "BINANCE:BTCUSDT";
    views.push_back(btc);
    CHECK(wake::finishedTrade(views[0]) && !wake::finishedTrade(views[5]) && !wake::finishedTrade(views[6]));
    std::string s = wake::recordLines(views, "OANDA:XAUUSD", now, wake::Track());
    CHECK(s.find("24 ชม.ล่าสุด — ทั้งหมด 4 ครั้ง: ชน TP 1 · ชน SL 3 · หมดเวลา 0 · รวม -1.50R") != std::string::npos);
    CHECK(s.find("| SELL 4 ครั้ง") != std::string::npos && s.find("| BUY") == std::string::npos);
    CHECK(s.find("3 ครั้งล่าสุดชน SL ติดกัน (SELL, ครั้งล่าสุด SELL @100.00 ที่ให้เมื่อ 40 นาทีที่แล้ว)") != std::string::npos);
    CHECK(s.find("30 วัน") == std::string::npos);
    wake::Track month;
    for (const wake::View& v : views) wake::trackAdd(month, v);  // (the 30-hour-old BUY and bitcoin's count here)
    CHECK(month.n() == 6 && month.buy.n == 2 && month.sell.sl == 3);
    s = wake::recordLines(views, "OANDA:XAUUSD", now, month);
    CHECK(s.find("30 วัน — ทั้งหมด 6 ครั้ง: ชน TP 2 · ชน SL 4 · หมดเวลา 0 · รวม -1.50R | BUY 2 ครั้ง") != std::string::npos);
    // the last one won: no run
    views.push_back(done(60, -1, wake::ViewStatus::Tp, 1.2));
    CHECK(wake::recordLines(views, "OANDA:XAUUSD", now, wake::Track()).find("ชน SL ติดกัน") == std::string::npos);
    views.push_back(done(30, 1, wake::ViewStatus::Sl, -1));
    CHECK(wake::recordLines(views, "OANDA:XAUUSD", now, wake::Track()).find("ครั้งล่าสุดชน SL (BUY @100.00") != std::string::npos);
    CHECK(wake::recordLines({}, "OANDA:XAUUSD", now, wake::Track()).empty());
}
TEST(antic_dashboard_stats) {
    using namespace anticstats;
    const int32_t th = 7 * 3600;
    const uint32_t now = 1794355200u + 10 * 3600;  // 2026-11-11 17:00 Bangkok
    CHECK(periodStart(Today, now, th) == 1794355200u - th);
    CHECK(periodStart(Days7, now, th) == now - 7u * 86400u);
    CHECK(periodStart(All, now, th) == 0);
    CHECK(!strcmp(periodLabel(Days30), "30 วัน"));
    CHECK(tradable(true, 1, 100, 99, 102));
    CHECK(!tradable(true, 0, 100, 99, 102));
    CHECK(!tradable(false, 1, 100, 99, 102));
    CHECK(!tradable(true, -1, 100, 0, 98));
    Tally t;
    add(t, false, false, 4, 0);   // skip, measured
    add(t, false, false, 0, 0);   // skip, still waiting
    add(t, true, true, 1, 2.0);   // TP +2R
    add(t, true, true, 2, -1.0);  // SL
    add(t, true, true, 1, 1.5);   // TP +1.5R
    add(t, true, true, 3, 0.25);  // expired
    add(t, true, true, 0, 0);     // still followed
    add(t, true, false, 4, 0.8);  // NOTIFY without levels: not a trade
    CHECK(t.total == 8 && t.skip == 2 && t.notify == 6 && t.trades == 5);
    CHECK(t.win == 2 && t.sl == 1 && t.expired == 1 && t.open == 1 && t.finished() == 4);
    CHECK(fabs(t.sumR - 2.75) < 1e-9);
    CHECK(t.winRatePct() == 67);
    CHECK(Tally().winRatePct() == -1);
}
// T191: candles kept between the minute checks, only what closed since is asked for
TEST(antic_candle_cache) {
    using namespace candlecache;
    CHECK(resolutionSec("5") == 300 && resolutionSec("240") == 14400 && resolutionSec("1D") == 86400 && resolutionSec("1W") == 604800);
    const uint32_t t0 = 1794355200u;  // a 5-minute boundary
    auto series = [](uint32_t from, int n, uint32_t step, double c0) {
        mkt::Bars b;
        for (int i = 0; i < n; i++) {
            mkt::Bar x;
            x.t = from + (uint32_t)i * step;
            x.o = x.h = x.l = x.c = c0 + i;
            b.push_back(x);
        }
        return b;
    };
    mkt::Bars have;
    CHECK(barsToAsk(have, 300, t0, 0, 300) == 300);  // nothing kept: the whole window
    // a read at t0 + 63 s: 300 bars, the newest (opened t0) still forming
    have = series(t0 - 299 * 300, 300, 300, 1000);
    CHECK(barsToAsk(have, 300, t0 + 120, 0, 300) == 0);  // it has not closed yet: no request
    CHECK(barsToAsk(have, 300, t0 + 303, 0, 300) == 4);  // the bar now final + the new one + 2
    CHECK(barsToAsk(have, 300, t0 + 303, t0 + 400, 300) == 0);  // backing off (a quiet market)
    CHECK(barsToAsk(have, 300, t0 + 2 * 86400, 0, 300) == 300);  // reopening after the weekend: read it all
    // the reply: the bar t0 with its final close, then t0 + 300 forming
    mkt::Bars fresh = series(t0 - 300, 3, 300, 5000);
    CHECK(merge(have, fresh, 300));
    CHECK(have.size() == 301 - 1 && have.back().t == t0 + 300 && have[have.size() - 2].c == 5001);
    // a reply that does not touch what was kept: no overlap, read the whole window next time
    mkt::Bars far = series(t0 + 3000, 2, 300, 7000);
    CHECK(!merge(have, far, 300));
    // usable: a newest bar that was forming when read and has closed since is left out (not judged on half a candle)
    mkt::Bars out;
    have = series(t0 - 299 * 300, 300, 300, 1000);
    usable(have, 300, t0 + 63, t0 + 120, out);
    CHECK(out.size() == 300);  // still forming: kept (closedBars leaves it out of the factors)
    usable(have, 300, t0 + 63, t0 + 360, out);
    CHECK(out.size() == 299 && out.back().t == t0 - 300);  // closed since, not read again: dropped
    usable(have, 300, t0 + 303, t0 + 360, out);
    CHECK(out.size() == 300);  // read after its close: final values
}

// T192: what the live stream watches between the closes
TEST(antic_live_watch) {
    using namespace livewatch;
    std::vector<Level> lv = {{1, 1, +1, 3960.5}, {1, 2, -1, 3940.0}, {3, 3, +1, 3970.0}};
    std::vector<Level> hit;
    reached(lv, 3950.0, hit);
    CHECK(hit.empty() && lv.size() == 3);
    reached(lv, 3960.5, hit);  // at the level counts
    CHECK(hit.size() == 1 && hit[0].kind == 1 && lv.size() == 2);
    reached(lv, 3961.0, hit);  // told once
    CHECK(hit.size() == 1);
    reached(lv, 3939.9, hit);
    CHECK(hit.size() == 2 && hit[1].kind == 2 && lv.size() == 1);

    MoveWatch m;
    m.distance = 3.0;
    m.windowMs = 60000;
    m.quietMs = 180000;
    double from = 0;
    uint32_t sec = 0;
    uint32_t t = 1000000;
    for (int i = 0; i < 20; i++) CHECK(!m.add(t + i * 2000, 3940.0 + 0.1 * i, from, sec));  // a slow drift: 2 in 40 s
    CHECK(m.add(t + 42000, 3945.2, from, sec));  // then 3.3 above a price of 20 s earlier
    CHECK(from <= 3942.2 + 1e-9 && sec > 0 && sec <= 42);
    CHECK(!m.add(t + 44000, 3949.0, from, sec));  // quiet for three minutes
    for (int i = 0; i < 100; i++) m.add(t + 46000 + i * 2000, 3949.0, from, sec);
    CHECK(m.add(t + 46000 + 200000, 3953.0, from, sec));  // after the quiet time a new move is told
    MoveWatch off;
    CHECK(!off.add(t, 1.0, from, sec) && !off.add(t + 1000, 99.0, from, sec));  // distance 0 = off

    mkt::Bars b;
    auto bar = [](uint32_t tt, double c) {
        mkt::Bar x;
        x.t = tt;
        x.o = x.h = x.l = x.c = c;
        x.v = 1;
        return x;
    };
    CHECK(upsert(b, bar(600, 10), 300));        // the first bar
    CHECK(!upsert(b, bar(600, 11), 300));       // the same bar again: updated
    CHECK(b.size() == 1 && b.back().c == 11);
    CHECK(upsert(b, bar(660, 12), 300));        // a new bar: the one before it closed
    CHECK(!upsert(b, bar(600, 10.5), 300));     // a late correction of the closed one
    CHECK(b.size() == 2 && b[0].c == 10.5 && b[1].c == 12);
    for (uint32_t i = 2; i < 400; i++) upsert(b, bar(600 + i * 60, 10 + i), 300);
    CHECK(b.size() <= 316 && b.back().t == 600 + 399 * 60);

    // the H1 bar that opened at 3600 as seen at 3600 + 190 s: three closed M1 bars + the one forming
    mkt::Bars m1;
    for (int i = 0; i < 4; i++) {
        mkt::Bar x = bar(3600 + i * 60, 100 + i);
        x.h = 100 + i + 0.5;
        x.l = 100 + i - 0.5;
        m1.push_back(x);
    }
    m1.insert(m1.begin(), bar(3540, 50));  // belongs to the hour before
    mkt::Bar f;
    uint32_t el = 0;
    CHECK(formingBar(m1, 3600, 3790, f, el));
    CHECK(f.t == 3600 && f.o == 100 && f.h == 103.5 && f.l == 99.5 && f.c == 103 && el == 190);
    CHECK(!formingBar(m1, 7200, 7230, f, el));  // no M1 bar of that hour yet
}

// T192: what four hours on the board showed with M1 + the Live judge
TEST(antic_busy_watch_rules) {
    // the list of pending events stays fair between the timeframes
    std::vector<wake::Pending> pend;
    auto pending = [](int tf, uint32_t t) {
        wake::Pending p;
        p.factor = wake::BOS, p.tf = (uint8_t)tf, p.dir = 1, p.t = t, p.px = 100, p.atr = 1;
        return p;
    };
    wake::addPending(pend, pending(wake::H1, 1), 6);
    wake::addPending(pend, pending(wake::M15, 2), 6);
    for (uint32_t i = 0; i < 20; i++) wake::addPending(pend, pending(wake::M1, 10 + i), 6);
    CHECK_EQ((int)pend.size(), 6);
    int h1 = 0, m15 = 0, m1 = 0;
    for (const wake::Pending& p : pend) h1 += p.tf == wake::H1, m15 += p.tf == wake::M15, m1 += p.tf == wake::M1;
    CHECK(h1 == 1 && m15 == 1 && m1 == 4);   // the minute bars pushed out their own oldest, not the H1 event
    CHECK(pend.back().t == 29);

    // the wakes of the last hour are kept short with the Live judge too
    wake::JobState js;
    wake::Usage u;
    wake::Config cfg;
    const uint32_t now = kT0 + 86400;
    for (int i = 0; i < 300; i++) {
        CHECK(wake::decide(js, u, cfg, now + i * 30).allowed);
        wake::registerWake(js, u, now + i * 30);
    }
    CHECK(js.wakes.size() <= 122);  // an hour of them at one every 30 s

    // the same trade is not told twice; other levels on the same side are a new idea
    wake::View open;
    open.sym = "OANDA:XAUUSD", open.notify = true, open.bias = -1, open.px = 3949.9, open.atr = 10, open.sl = 3969.29, open.tp = 3924.68;
    std::vector<wake::View> views = {open};
    wake::Verdict v;
    v.notify = true, v.bias = -1, v.sl = 3969.29, v.tp = 3924.68, v.reason = "x";
    wake::enforceNoRepeat(v, views, "OANDA:XAUUSD", 10);
    CHECK(!v.notify && v.reason.find("ไม่แจ้งซ้ำ") != std::string::npos);
    v = wake::Verdict();
    v.notify = true, v.bias = -1, v.sl = 3964.95, v.tp = 3924.68;  // a tighter stop: told
    wake::enforceNoRepeat(v, views, "OANDA:XAUUSD", 10);
    CHECK(v.notify);
    v = wake::Verdict();
    v.notify = true, v.bias = 1, v.sl = 3969.29, v.tp = 3924.68;  // the other side
    wake::enforceNoRepeat(v, views, "OANDA:XAUUSD", 10);
    CHECK(v.notify);
    v.bias = -1;
    wake::enforceNoRepeat(v, views, "BINANCE:BTCUSDT", 10);  // another symbol
    CHECK(v.notify);
    views[0].status = wake::ViewStatus::Tp;  // it has finished: the same levels are a new trade
    wake::enforceNoRepeat(v, views, "OANDA:XAUUSD", 10);
    CHECK(v.notify);
}

TEST(antic_money_usd) {  // T225: the results in USD with the account (balance, spread, lot, leverage)
    using namespace anticmoney;
    const Account a;  // 1000 USD, 32 points, 0.01 lot, 1:2000
    CHECK(a.balance == 1000 && a.spreadPoints == 32 && a.lot == 0.01 && a.leverage == 2000);
    const Spec gold = specOf("OANDA:XAUUSD");
    CHECK(gold.ok && gold.contract == 100 && gold.point == 0.01);
    CHECK(specOf("TVC:GOLD").ok && specOf("TVC:SILVER").contract == 5000 && specOf("BINANCE:BTCUSDT").ok);
    CHECK(specOf("FX:EURUSD").quote == Quote::Usd && specOf("FX_IDC:USDJPY").quote == Quote::UsdBase);
    CHECK(!specOf("FX:EURGBP").ok && !specOf("SET:PTT").ok && !specOf("NYMEX:CL1!").ok);
    // gold 0.01 lot: 1 USD a 1.00 move, the spread 32 points = 0.32 USD
    CHECK(fabs(usdPerUnit(gold, a, 4150) - 1) < 1e-9);
    CHECK(fabs(spreadUsd(gold, a, 4150) - 0.32) < 1e-9);
    CHECK(fabs(marginUsd(gold, a, 4150) - 2.075) < 1e-9);
    CHECK(fabs(pnlUsd(gold, a, 4150, 22, 26.0 / 22) - 25.68) < 1e-9);  // TP
    CHECK(fabs(pnlUsd(gold, a, 4150, 22, -1) + 22.32) < 1e-9);         // SL
    const Plan p = plan(gold, a, 4150, 4128, 4176);
    CHECK(p.ok && fabs(p.risk - 22.32) < 1e-9 && fabs(p.reward - 25.68) < 1e-9 && fabs(p.riskPct - 2.232) < 1e-9);
    CHECK(!plan(specOf("SET:PTT"), a, 30, 29, 32).ok);
    // FX: EURUSD 0.01 lot = 1000 units; USDJPY in USD through the price
    CHECK(fabs(spreadUsd(specOf("EURUSD"), a, 1.1) - 0.32) < 1e-9);
    CHECK(fabs(marginUsd(specOf("USDJPY"), a, 150) - 0.5) < 1e-9);
    CHECK(fabs(usdPerUnit(specOf("USDJPY"), a, 150) - 1000.0 / 150) < 1e-9);
    // a bigger lot scales it all
    Account b = a;
    b.lot = 0.1;
    CHECK(fabs(pnlUsd(gold, b, 4150, 22, -1) + 223.2) < 1e-9);
    // clamping: nonsense is held in range, the lot to 0.01 steps
    Account c;
    c.balance = -5, c.lot = 0.017, c.leverage = 0, c.spreadPoints = -1;
    c = clampAccount(c);
    CHECK(c.balance == 1 && fabs(c.lot - 0.02) < 1e-9 && c.leverage == 1 && c.spreadPoints == 0);
    CHECK(usd(3.32) == "+$3.32" && usd(-22.32) == "-$22.32");

    // the summary in USD: the TP and the SL above, gold
    const uint32_t now = kT0 + 10 * 86400;
    const int32_t th = 7 * 3600;
    wake::View tp = view(now - 3600, true, 1, 4150, 4128, 4176);
    tp.status = wake::ViewStatus::Tp, tp.r = 26.0 / 22;
    wake::View sl = view(now - 7200, true, 1, 4150, 4128, 4176);
    sl.status = wake::ViewStatus::Sl, sl.r = -1;
    const std::vector<wake::View> views = {tp, sl};
    const wake::Period p1 = wake::period("", now, th);
    const std::string s = wake::buildSummary(views, "", p1, now, th, nullptr, &a);
    CHECK(s.find("รวม +$3.36 จาก 2 ไม้") != std::string::npos);
    CHECK(s.find("ยอดเงิน $1003.36") != std::string::npos);
    CHECK(s.find("→ ชน TP (+1.18R) +$25.68") != std::string::npos);
    CHECK(s.find("→ ชน SL (-1R) -$22.32") != std::string::npos);
    CHECK(wake::buildSummary(views, "", p1, now, th).find("$") == std::string::npos);  // no account: R only
}

TEST(antic_history_usd) {  // T225: the days of antic_track.json in USD
    const anticmoney::Account a;
    const uint32_t now = kT0 + 10 * 86400;
    wake::TrackDay today;
    today.day = now / 86400, today.sym = "OANDA:XAUUSD";
    wake::View tp = view(now - 600, true, 1, 4150, 4128, 4176);
    tp.status = wake::ViewStatus::Tp, tp.r = 26.0 / 22;
    wake::View sl = view(now - 1200, true, -1, 4150, 4172, 4100);
    sl.status = wake::ViewStatus::Sl, sl.r = -1;
    wake::trackDayAdd(today, tp);
    wake::trackDayAdd(today, sl);
    wake::trackDayAdd(today, view(now, true, 1, 4150, 4128, 4176));  // still open: not counted
    CHECK(today.buy.n == 1 && today.sell.n == 1 && today.moved == 2 && fabs(today.move - 4) < 1e-9);
    double usd = 0;
    CHECK(wake::trackDayUsd(today, a, usd) && fabs(usd - 3.36) < 1e-9);  // +26 -22, the spread twice
    wake::TrackDay old;  // counted before T225: no move kept
    old.day = now / 86400 - 3, old.sym = "OANDA:XAUUSD", old.sell.n = 3, old.sell.tp = 1, old.sell.sl = 2, old.sell.r = -0.5;
    wake::TrackDay gone = old;  // older than 7 days
    gone.day = now / 86400 - 9;
    const std::vector<wake::TrackDay> rows = {old, today, gone};
    const std::string h = wake::historyUsd(rows, "ทอง", a, now, 7);
    CHECK(h.find("ประวัติ 7 วัน") == 0);
    CHECK(h.find("2 ไม้ (BUY 1 · SELL 1) · ชน TP 1 · ชน SL 1 · หมดเวลา 0 · +0.18R · +$3.36") != std::string::npos);
    CHECK(h.find("(ไม่มีข้อมูลเงิน)") != std::string::npos);
    CHECK(h.find("รวม 7 วัน: 5 ไม้ · ชน TP 2 · ชน SL 3") != std::string::npos);
    CHECK(h.find("ยอดเงิน $1003.36") != std::string::npos && h.find("คิดเป็นเงินได้ 2 จาก 5 ไม้") != std::string::npos);
    CHECK(h.find(" -0.50R") != std::string::npos);
    CHECK(wake::historyUsd(rows, "BTC", a, now, 7).empty());
    // a bigger lot: the same move, ten times the dollars
    anticmoney::Account b = a;
    b.lot = 0.1;
    CHECK(wake::trackDayUsd(today, b, usd) && fabs(usd - 33.6) < 1e-9);
}
