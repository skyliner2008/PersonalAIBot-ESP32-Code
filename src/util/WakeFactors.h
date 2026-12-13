/**
 * @file WakeFactors.h
 * @brief market_anticipation (T187): the "alarm clocks" that wake the AI - 60 factors in 14 groups, read from the
 *        closed candles of M5 / M15 / H1 / H4, and the per-timeframe picture the AI is shown
 * @see wiki/11-Data-Tools-and-Cards.md · the PersonalAIBot app's trading_signal_anticipation
 *      (automation/wake/triggers/*.kt, WakeTfProfile.kt - 115 factors on M1..H4 there)
 *
 * A factor only says what happened (an EVENT can wake the AI, a STATE is context); it never gives an entry, a stop or
 * a target - the AI decides. Pure C++ (host tested); the same file in src/util and firmware-p4/src/util.
 */

#pragma once

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

#include "MarketMath.h"
#include "MarketSignals.h"
#include "SmcMath.h"

namespace wake {

// ---------------------------------------------------------------- timeframes

constexpr int kTfCount = 5;  // T192: M1 added in front (the stored indexes of older files are moved up on load)
enum Tf : uint8_t { M1 = 0, M5 = 1, M15 = 2, H1 = 3, H4 = 4 };

inline const char* tfKey(int tf) {
    static const char* const k[kTfCount] = {"1m", "5m", "15m", "1h", "4h"};
    return k[tf >= 0 && tf < kTfCount ? tf : M15];
}
inline const char* tfLabel(int tf) {
    static const char* const k[kTfCount] = {"M1", "M5", "M15", "H1", "H4"};
    return k[tf >= 0 && tf < kTfCount ? tf : M15];
}
inline uint32_t tfSeconds(int tf) {
    static const uint32_t k[kTfCount] = {60, 300, 900, 3600, 14400};
    return k[tf >= 0 && tf < kTfCount ? tf : M15];
}
/** "15m" / "M15" / "h1" -> index, -1 = not one of the four. */
inline int tfIndex(const char* key) {
    const mkt::Timeframe* t = mkt::timeframe(key && *key ? key : "15m");
    if (!t) return -1;
    for (int i = 0; i < kTfCount; i++) {
        if (!strcmp(t->key, tfKey(i))) return i;
    }
    return -1;
}

// ---------------------------------------------------------------- the factors

enum class Kind : uint8_t { Event, State };
enum class Group : uint8_t {
    Structure, Level, Liquidity, Trend, Momentum, Volatility, Volume, Candle, Pattern, Mtf, Session, Engine,
    Intermarket, Anomaly, Live, Count
};

inline const char* groupTh(Group g) {
    static const char* const k[] = {"โครงสร้างตลาด", "จุดสำคัญ/โซน", "สภาพคล่อง", "เทรนด์/EMA", "โมเมนตัม",
                                    "ความผันผวน",    "Volume",       "แท่งเทียน",  "รูปแบบกราฟ", "หลายไทม์เฟรม",
                                    "เวลา/Session",  "Engine รวม",   "ตลาดเกี่ยวข้อง", "ผิดปกติ",   "ราคาสด (ระหว่างแท่ง)"};
    return k[(int)g < (int)Group::Count ? (int)g : 0];
}

enum Factor : uint8_t {
    BOS, CHOCH, RANGE_BREAKOUT, HL_LH_CONFIRMED, RANGE_FORMED,
    OB_TOUCH, FVG_ENTER, FVG_FILLED, BREAKER_RETEST, KEY_LEVEL_TOUCH, FIB_RETRACEMENT, PREMIUM_DISCOUNT_EXTREME,
    LIQUIDITY_SWEEP_REJECTION, EQ_POOL_FORMED, LIQUIDITY_VOID, SESSION_LEVEL_SWEEP,
    EMA_CROSS, GOLDEN_DEATH_CROSS, PRICE_CROSS_EMA200, EMA_RIBBON_ALIGN, ADX_TREND_BIRTH, ADX_EXHAUSTION,
    ICHIMOKU_TK_CROSS, ICHIMOKU_CLOUD_BREAK,
    RSI_EXIT_EXTREME, RSI_50_CROSS, RSI_DIVERGENCE, MACD_SIGNAL_CROSS, MACD_ZERO_CROSS, MACD_HISTOGRAM_TURN,
    MACD_DIVERGENCE, STOCH_EXTREME_CROSS, CCI_100_CROSS, MOMENTUM_EXHAUSTION,
    VOLATILITY_SQUEEZE, SQUEEZE_FIRE, BAND_REJECTION, BAND_WALK, ATR_CONTRACTION, NR7_INSIDE_BAR,
    VOLUME_SPIKE, VOLUME_ABSORPTION, VWAP_RECLAIM,
    ENGULFING_AT_LEVEL, PIN_BAR, INSIDE_BAR_BREAK, IMPULSE_CANDLE, STAR_PATTERN, THREE_SOLDIERS_CROWS,
    DOUBLE_TOP_BOTTOM, HEAD_SHOULDERS,
    ALL_TF_ALIGNED, HTF_CONFLICT, LTF_PULLBACK_END, MTF_RSI_CONFLUENCE,
    SESSION_OPEN,
    STRATEGY_VOTE,
    DXY_MOVE, CRYPTO_BROAD_MOVE,
    PRICE_ANOMALY,
    LIVE_LEVEL, LIVE_FAST_MOVE,  // T192: between the closes, from the live price (agent/TvStream.cpp)
    kFactorCount
};

constexpr uint8_t kBitM1 = 1, kBitM5 = 2, kBitM15 = 4, kBitH1 = 8, kBitH4 = 16;
constexpr uint8_t kConfirmUp = kBitM5 | kBitM15 | kBitH1 | kBitH4, kSetupUp = kBitM15 | kBitH1 | kBitH4, kSetupH1 = kBitM15 | kBitH1,
                  kToH1 = kBitM5 | kBitM15 | kBitH1;
// M1 = timing (the app's WakeTfProfile): touching / sweeping a level and a bar far out of the ordinary; oscillators on M1 are
// noise - recorded and learned, they wake only once the statistics promote them
constexpr uint8_t kTiming = kBitM1;
constexpr uint8_t kFixed = 0x80;  // read once a scan (from all timeframes / the clock / another market)

struct FactorInfo {
    const char* id;      // the app's id where it is the same idea
    const char* nameTh;
    Kind kind;
    Group group;
    uint8_t wakeTfs;     // the timeframes it may wake the AI on before it has statistics (WakeTfProfile)
};

inline const FactorInfo& info(int f) {
    static const FactorInfo k[kFactorCount] = {
        {"BOS", "ทะลุโครงสร้าง (BOS)", Kind::Event, Group::Structure, kConfirmUp},
        {"CHOCH", "เปลี่ยนโครงสร้าง (CHoCH)", Kind::Event, Group::Structure, kConfirmUp},
        {"RANGE_BREAKOUT", "ทะลุกรอบ 20 แท่ง", Kind::Event, Group::Structure, kConfirmUp},
        {"HL_LH_CONFIRMED", "ยืนยัน Higher Low / Lower High", Kind::Event, Group::Structure, kSetupUp},
        {"RANGE_FORMED", "ราคาบีบในกรอบแคบ 20 แท่ง", Kind::State, Group::Structure, kSetupUp},
        {"OB_TOUCH", "แตะ Order Block", Kind::Event, Group::Level, kToH1 | kTiming},
        {"FVG_ENTER", "เข้าโซน FVG", Kind::Event, Group::Level, kConfirmUp},
        {"FVG_FILLED", "เติมเต็มช่องว่าง FVG", Kind::Event, Group::Level, kConfirmUp},
        {"BREAKER_RETEST", "ทดสอบระดับเปลี่ยนโครงสร้าง (Breaker)", Kind::Event, Group::Level, kSetupUp},
        {"KEY_LEVEL_TOUCH", "แตะแนวรับ/แนวต้าน", Kind::Event, Group::Level, kSetupUp},
        {"FIB_RETRACEMENT", "ย่อตัวแตะโซน Fibonacci 61.8%", Kind::Event, Group::Level, kSetupUp},
        {"PREMIUM_DISCOUNT_EXTREME", "ราคาสุดขอบ Premium/Discount", Kind::State, Group::Level, kSetupUp},
        {"LIQUIDITY_SWEEP_REJECTION", "กวาดสภาพคล่องแล้วดีดกลับ", Kind::Event, Group::Liquidity, kConfirmUp | kTiming},
        {"EQ_POOL_FORMED", "เกิดจุดสูงสุด/ต่ำสุดเท่ากัน (EQH/EQL)", Kind::State, Group::Liquidity, kSetupUp},
        {"LIQUIDITY_VOID", "เกิดช่องว่างสภาพคล่อง (Imbalance ใหญ่)", Kind::Event, Group::Liquidity, kConfirmUp},
        {"SESSION_LEVEL_SWEEP", "กวาด High/Low ของช่วงก่อนหน้าแล้วปิดกลับ", Kind::Event, Group::Liquidity, kConfirmUp | kTiming},
        {"EMA_CROSS", "EMA20 ตัด EMA50", Kind::Event, Group::Trend, kSetupUp},
        {"GOLDEN_DEATH_CROSS", "EMA50 ตัด EMA200", Kind::Event, Group::Trend, kSetupUp},
        {"PRICE_CROSS_EMA200", "ราคาตัด EMA200", Kind::Event, Group::Trend, kSetupUp},
        {"EMA_RIBBON_ALIGN", "EMA 20/50/200 เรียงตัว", Kind::State, Group::Trend, kSetupUp},
        {"ADX_TREND_BIRTH", "ADX ขึ้นเหนือ 25 (เทรนด์เริ่ม)", Kind::Event, Group::Trend, kSetupUp},
        {"ADX_EXHAUSTION", "ADX หักหัวลงจากโซนร้อนแรง", Kind::Event, Group::Trend, kSetupUp},
        {"ICHIMOKU_TK_CROSS", "Ichimoku Tenkan ตัด Kijun", Kind::Event, Group::Trend, kSetupUp},
        {"ICHIMOKU_CLOUD_BREAK", "ราคาปิดทะลุเมฆ Ichimoku", Kind::Event, Group::Trend, kSetupUp},
        {"RSI_EXIT_EXTREME", "RSI ออกจาก overbought/oversold", Kind::Event, Group::Momentum, kConfirmUp},
        {"RSI_50_CROSS", "RSI ตัดเส้น 50", Kind::Event, Group::Momentum, kSetupH1},
        {"RSI_DIVERGENCE", "RSI divergence", Kind::Event, Group::Momentum, kConfirmUp},
        {"MACD_SIGNAL_CROSS", "MACD ตัดเส้นสัญญาณ", Kind::Event, Group::Momentum, kSetupUp},
        {"MACD_ZERO_CROSS", "MACD ตัดเส้นศูนย์", Kind::Event, Group::Momentum, kSetupUp},
        {"MACD_HISTOGRAM_TURN", "MACD Histogram กลับทิศ", Kind::Event, Group::Momentum, kConfirmUp},
        {"MACD_DIVERGENCE", "MACD divergence", Kind::Event, Group::Momentum, kSetupUp},
        {"STOCH_EXTREME_CROSS", "Stochastic ตัดกันในโซนสุดโต่ง", Kind::Event, Group::Momentum, kConfirmUp},
        {"CCI_100_CROSS", "CCI ทะลุ ±100", Kind::Event, Group::Momentum, kSetupUp},
        {"MOMENTUM_EXHAUSTION", "แท่งเทียนวิ่งทิศเดียวต่อเนื่อง + RSI ตึง", Kind::State, Group::Momentum, kConfirmUp},
        {"VOLATILITY_SQUEEZE", "Bollinger บีบตัว", Kind::State, Group::Volatility, kSetupUp},
        {"SQUEEZE_FIRE", "ระเบิดออกจากการบีบตัว", Kind::Event, Group::Volatility, kConfirmUp},
        {"BAND_REJECTION", "ทะลุ Bollinger แล้วปิดกลับ", Kind::Event, Group::Volatility, kToH1},
        {"BAND_WALK", "ราคาปิดเกาะขอบ Bollinger ต่อเนื่อง", Kind::State, Group::Volatility, kSetupUp},
        {"ATR_CONTRACTION", "ความผันผวนหดตัวต่ำสุดในรอบ 40 แท่ง", Kind::State, Group::Volatility, kSetupUp},
        {"NR7_INSIDE_BAR", "แท่งแคบสุดในรอบ 7 แท่ง (NR7)", Kind::Event, Group::Volatility, kSetupUp},
        {"VOLUME_SPIKE", "Volume พุ่ง", Kind::Event, Group::Volume, kToH1},
        {"VOLUME_ABSORPTION", "Volume พุ่งแต่แท่งแคบ (ดูดซับแรง)", Kind::Event, Group::Volume, kConfirmUp},
        {"VWAP_RECLAIM", "ราคาตัดผ่าน VWAP", Kind::Event, Group::Volume, kToH1},
        {"ENGULFING_AT_LEVEL", "แท่งกลืนกินที่แนวสำคัญ", Kind::Event, Group::Candle, kConfirmUp},
        {"PIN_BAR", "Pin bar (ไส้ยาวปฏิเสธราคา)", Kind::Event, Group::Candle, kConfirmUp},
        {"INSIDE_BAR_BREAK", "ทะลุ inside bar", Kind::Event, Group::Candle, kSetupUp},
        {"IMPULSE_CANDLE", "แท่งแรงผิดปกติ", Kind::Event, Group::Candle, kConfirmUp},
        {"STAR_PATTERN", "Morning / Evening Star (กลับตัว 3 แท่ง)", Kind::Event, Group::Candle, kConfirmUp},
        {"THREE_SOLDIERS_CROWS", "3 แท่งเรียงทิศเดียวกัน (Soldiers/Crows)", Kind::Event, Group::Candle, kSetupUp},
        {"DOUBLE_TOP_BOTTOM", "Double top/bottom หลุด neckline", Kind::Event, Group::Pattern, kSetupUp},
        {"HEAD_SHOULDERS", "Head & Shoulders หลุด neckline", Kind::Event, Group::Pattern, kSetupUp},
        {"ALL_TF_ALIGNED", "H4/H1/M15 เรียงทิศเดียวกัน", Kind::State, Group::Mtf, kFixed},
        {"HTF_CONFLICT", "M15 สวนทาง H4", Kind::State, Group::Mtf, kFixed},
        {"LTF_PULLBACK_END", "จบการย่อตามเทรนด์ใหญ่", Kind::Event, Group::Mtf, kFixed},
        {"MTF_RSI_CONFLUENCE", "RSI หลายไทม์เฟรมตึงพร้อมกัน", Kind::State, Group::Mtf, kFixed},
        {"SESSION_OPEN", "เปิด session (Asia/London/NY)", Kind::Event, Group::Session, kFixed},
        {"STRATEGY_VOTE", "5 กลยุทธ์โหวตแรง", Kind::Event, Group::Engine, kSetupUp},
        {"DXY_MOVE", "ดอลลาร์ (DXY) ขยับแรง", Kind::Event, Group::Intermarket, kFixed},
        {"CRYPTO_BROAD_MOVE", "Bitcoin ขยับแรง", Kind::Event, Group::Intermarket, kFixed},
        {"PRICE_ANOMALY", "แท่งกว้างผิดปกติ (> 3 ATR)", Kind::Event, Group::Anomaly, kConfirmUp | kTiming},
        // not read from candles: the stream tells them the second they happen (counted on M1: measured 12 minutes on)
        {"LIVE_LEVEL", "ราคาสดถึงแนวสำคัญ (แนวรับ/ต้าน, Order Block, ขอบกรอบ)", Kind::Event, Group::Live, kTiming},
        {"LIVE_FAST_MOVE", "ราคาวิ่งแรงในไม่กี่วินาที", Kind::Event, Group::Live, kTiming},
    };
    return k[f >= 0 && f < kFactorCount ? f : 0];
}

/** Factor by id (any case), -1 = unknown. */
inline int findFactor(const char* id) {
    if (!id) return -1;
    for (int f = 0; f < kFactorCount; f++) {
        const char *a = info(f).id, *b = id;
        while (*a && *b && toupper((unsigned char)*b) == *a) a++, b++;
        if (!*a && !*b) return f;
    }
    return -1;
}

inline bool isFixed(int f) { return (info(f).wakeTfs & kFixed) != 0; }
/** May wake on this timeframe from the start: its own set, and always the job's timeframe. */
inline bool isDefaultWakeTf(int f, int tf, int jobTf) {
    return isFixed(f) || tf == jobTf || (info(f).wakeTfs & (1u << tf)) != 0;
}

struct Hit {
    uint8_t factor = 0;
    uint8_t tf = M15;
    int8_t dir = 0;      // +1 points to BUY, -1 SELL, 0 neutral
    char what[176] = "";  // (Thai: 3 bytes a character)
};

inline const char* dirWord(int dir) { return dir > 0 ? "BUY" : (dir < 0 ? "SELL" : "NEUTRAL"); }

/** 4,150.25 / 84,844 / 1.08532 without the separators (the AI and the voice read it). */
inline std::string px(double v) {
    char b[32];
    const double a = fabs(v);
    snprintf(b, sizeof(b), a >= 100 ? "%.2f" : (a >= 10 ? "%.3f" : (a >= 1 ? "%.4f" : "%.5f")), v);
    return b;
}

// ---------------------------------------------------------------- one timeframe

/** What one timeframe's closed candles say - the picture the AI is shown, and what the fixed factors read. */
struct TfView {
    bool ok = false;      // >= 60 closed bars
    int n = 0;
    uint32_t barT = 0;    // the last closed bar's open
    double close = 0, atr = 0, rsi = NAN, adx = NAN;
    double e20 = NAN, e50 = NAN, e200 = NAN;
    int trend = 0;        // the structure's direction (swing / BOS / CHoCH): +1 up, -1 down
    smc::Event lastEvent = smc::Event::None;
    int lastSide = 0, lastAgo = -1;
    double zonePct = 50;
    mkt::Levels lv;
    double obBull[2] = {0, 0}, obBear[2] = {0, 0};  // the nearest order block each side: bottom, top (0 = none)
    bool squeeze = false;
    bool pullbackUp = false, pullbackDown = false;   // M15: dipped to EMA50 and closed back over EMA20 (mirror)
    double lastBody = 0, lastRange = 0;              // the last closed bar (the other-market factors)
    int lastDir = 0;
};

/** The bars that are closed at `now` (TradingView's last bar is still forming while the market is open). */
inline void closedBars(const mkt::Bars& all, uint32_t tfSec, uint32_t now, mkt::Bars& out) {
    out.assign(all.begin(), all.end());
    if (out.empty()) return;
    if (!now || out.back().t + tfSec > now) out.pop_back();
}

namespace detail {

inline void add(std::vector<Hit>& out, int factor, int tf, int dir, const char* fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 5, 6)))
#endif
    ;
inline void add(std::vector<Hit>& out, int factor, int tf, int dir, const char* fmt, ...) {
    Hit h;
    h.factor = (uint8_t)factor;
    h.tf = (uint8_t)tf;
    h.dir = (int8_t)dir;
    va_list ap;
    va_start(ap, fmt);
    const int len = vsnprintf(h.what, sizeof(h.what), fmt, ap);
    va_end(ap);
    if (len >= (int)sizeof(h.what)) {  // cut short: never inside a UTF-8 character
        int n = (int)strlen(h.what);
        while (n > 0 && ((unsigned char)h.what[n - 1] & 0xC0) == 0x80) n--;  // the tail's continuation bytes
        if (n > 0 && ((unsigned char)h.what[n - 1] & 0x80)) n--;             // and its lead byte
        h.what[n] = '\0';
    }
    out.push_back(h);
}

inline int sign(double v) { return v > 0 ? 1 : (v < 0 ? -1 : 0); }
inline bool on(uint64_t enabled, int f) { return (enabled >> f) & 1u; }

}  // namespace detail

constexpr uint64_t kAllFactors = (1ull << kFactorCount) - 1;

/**
 * Every per-timeframe factor on the closed bars `b` of timeframe `tf` (the event = on the last closed bar), and the
 * timeframe's picture in `v`. `enabled`: bit per Factor.
 */
inline void scanTf(const mkt::Bars& b, int tf, uint64_t enabled, TfView& v, std::vector<Hit>& out) {
    using detail::add;
    using detail::on;
    using detail::sign;
    v = TfView();
    const int n = (int)b.size();
    v.n = n;
    if (n < 60) return;
    v.ok = true;
    const mkt::Bar &L = b[n - 1], &P = b[n - 2];
    const mkt::Bars prev(b.begin(), b.end() - 1);
    v.barT = L.t;
    v.close = L.c;
    const double atr = mkt::atr(b, 14), atrPrev = mkt::atr(prev, 14);
    v.atr = atr;
    if (!(atr > 0) || !(atrPrev > 0)) {
        v.ok = false;
        return;
    }
    const std::string cs = px(L.c);
    const char* c = cs.c_str();
    const double body = fabs(L.c - L.o), range = L.h - L.l;
    v.lastBody = body, v.lastRange = range, v.lastDir = sign(L.c - L.o);

    // ---- structure
    const smc::Snapshot s = smc::analyze(b);
    PsVector<smc::Swing> hs, ls;
    smc::swings(b, 3, hs, ls);
    v.trend = (int)s.st.dir;
    v.lastEvent = s.st.last;
    v.lastSide = s.st.lastSide;
    v.lastAgo = s.st.lastBar >= 0 ? n - 1 - s.st.lastBar : -1;
    v.zonePct = s.zonePct;
    if (on(enabled, CHOCH) && s.st.chochBar == n - 1) {
        add(out, CHOCH, tf, s.st.chochSide, "CHoCH เปลี่ยนโครงสร้างเป็น%s ปิดที่ %s", s.st.chochSide > 0 ? "ขาขึ้น" : "ขาลง", c);
    } else if (on(enabled, BOS) && s.st.lastBar == n - 1 && s.st.last != smc::Event::CHoCH && s.st.last != smc::Event::None) {
        add(out, BOS, tf, s.st.lastSide, "BOS ทะลุโครงสร้าง%s ปิดที่ %s (ครั้งที่ %d ของขานี้)", s.st.lastSide > 0 ? "ขึ้น" : "ลง", c,
            s.st.streak);
    }
    if (on(enabled, HL_LH_CONFIRMED)) {
        if (s.st.dir == smc::Dir::Bullish && ls.size() >= 2 && ls.back().index == n - 4) {
            const smc::Swing &a = ls[ls.size() - 2], &z = ls.back();
            if (z.price > a.price + atr * 0.1) add(out, HL_LH_CONFIRMED, tf, 1, "ยืนยัน Higher Low ที่ %s (ยกขึ้นจาก %s)", px(z.price).c_str(), px(a.price).c_str());
        } else if (s.st.dir == smc::Dir::Bearish && hs.size() >= 2 && hs.back().index == n - 4) {
            const smc::Swing &a = hs[hs.size() - 2], &z = hs.back();
            if (z.price < a.price - atr * 0.1) add(out, HL_LH_CONFIRMED, tf, -1, "ยืนยัน Lower High ที่ %s (ลดลงจาก %s)", px(z.price).c_str(), px(a.price).c_str());
        }
    }
    if (n >= 23) {
        double hi = -INFINITY, lo = INFINITY;
        for (int i = n - 21; i < n - 1; i++) hi = std::max(hi, b[i].h), lo = std::min(lo, b[i].l);
        if (on(enabled, RANGE_BREAKOUT)) {
            if (L.c > hi && P.c <= hi) add(out, RANGE_BREAKOUT, tf, 1, "ปิดเหนือกรอบสูงสุด 20 แท่ง (%s)", px(hi).c_str());
            else if (L.c < lo && P.c >= lo) add(out, RANGE_BREAKOUT, tf, -1, "ปิดใต้กรอบต่ำสุด 20 แท่ง (%s)", px(lo).c_str());
        }
        const double hi20 = std::max(hi, L.h), lo20 = std::min(lo, L.l);
        if (on(enabled, RANGE_FORMED) && hi20 - lo20 <= atr * 2.5) {
            add(out, RANGE_FORMED, tf, 0, "ราคาบีบในกรอบแคบ 20 แท่ง (%s-%s, %.1f ATR)", px(lo20).c_str(), px(hi20).c_str(), (hi20 - lo20) / atr);
        }
    }

    // ---- levels / zones
    auto touches = [](const mkt::Bar& x, double bottom, double top) { return x.l <= top && x.h >= bottom; };
    for (int pass = 0; pass < 2; pass++) {
        const bool bull = pass == 0;
        const PsVector<smc::OrderBlock>& obs = bull ? s.bullObs : s.bearObs;
        double* near = bull ? v.obBull : v.obBear;
        bool said = false;
        for (const smc::OrderBlock& o : obs) {
            const bool right = bull ? o.top <= L.c + atr : o.bottom >= L.c - atr;
            if (right && (!near[1] || fabs((o.top + o.bottom) / 2 - L.c) < fabs((near[0] + near[1]) / 2 - L.c))) {
                near[0] = o.bottom, near[1] = o.top;
            }
            if (said || !on(enabled, OB_TOUCH) || o.breakBar >= n - 2) continue;
            if (touches(L, o.bottom, o.top) && !touches(P, o.bottom, o.top)) {
                add(out, OB_TOUCH, tf, bull ? 1 : -1, "ราคาแตะ Order Block ฝั่ง%s %s-%s", bull ? "รับ" : "ต้าน", px(o.bottom).c_str(),
                    px(o.top).c_str());
                said = true;
            }
        }
    }
    if (on(enabled, FVG_ENTER) || on(enabled, FVG_FILLED)) {
        PsVector<smc::Fvg> fv;
        smc::fvgs(prev, 30, fv);  // the gaps as they stood before the last bar
        bool enterSaid = false, fillSaid = false;
        for (const smc::Fvg& f : fv) {
            if (f.mitigated || f.bar >= n - 2) continue;
            const bool filled = f.bull ? (L.l <= f.bottom && L.c >= f.bottom) : (L.h >= f.top && L.c <= f.top);
            if (!fillSaid && on(enabled, FVG_FILLED) && filled) {
                add(out, FVG_FILLED, tf, f.bull ? 1 : -1, "เติมเต็มช่องว่าง FVG ฝั่ง%s %s-%s แล้วปิดรับอยู่", f.bull ? "รับ" : "ต้าน",
                    px(f.bottom).c_str(), px(f.top).c_str());
                fillSaid = true;
            } else if (!enterSaid && on(enabled, FVG_ENTER) && touches(L, f.bottom, f.top) && !touches(P, f.bottom, f.top)) {
                add(out, FVG_ENTER, tf, f.bull ? 1 : -1, "ราคาเข้าโซน FVG ฝั่ง%s %s-%s", f.bull ? "รับ" : "ต้าน", px(f.bottom).c_str(),
                    px(f.top).c_str());
                enterSaid = true;
            }
        }
    }
    if (on(enabled, BREAKER_RETEST) && s.st.chochBar >= n - 25 && s.st.chochBar < n - 2) {
        const bool up = s.st.chochSide > 0;
        const PsVector<smc::Swing>& sw = up ? hs : ls;
        for (int i = (int)sw.size() - 1; i >= 0; i--) {
            if (sw[i].index >= s.st.chochBar) continue;
            const double lv = sw[i].price, band = atr * 0.2;
            if (touches(L, lv - band, lv + band) && !touches(P, lv - band, lv + band) && (up ? L.c >= lv : L.c <= lv)) {
                add(out, BREAKER_RETEST, tf, up ? 1 : -1, "ย่อทดสอบระดับเปลี่ยนโครงสร้าง (Breaker) ที่ %s แล้วยืนได้", px(lv).c_str());
            }
            break;
        }
    }
    v.lv = mkt::levels(b, atr);
    const mkt::Level &sup = v.lv.support[0], &res = v.lv.resistance[0];
    const double tol = atr * 0.15;
    if (on(enabled, KEY_LEVEL_TOUCH)) {
        if (sup.touches >= 2 && L.l <= sup.price + tol && P.l > sup.price + tol) {
            add(out, KEY_LEVEL_TOUCH, tf, 1, "ลงมาแตะแนวรับ %s (เคยกลับตัว %d ครั้ง)", px(sup.price).c_str(), sup.touches);
        } else if (res.touches >= 2 && L.h >= res.price - tol && P.h < res.price - tol) {
            add(out, KEY_LEVEL_TOUCH, tf, -1, "ขึ้นไปแตะแนวต้าน %s (เคยกลับตัว %d ครั้ง)", px(res.price).c_str(), res.touches);
        }
    }
    if (on(enabled, FIB_RETRACEMENT) && s.st.high > s.st.low + atr * 2 && s.st.dir != smc::Dir::Init) {
        const double span = s.st.high - s.st.low;
        const bool up = s.st.dir == smc::Dir::Bullish;
        const double gpLo = up ? s.st.high - span * 0.65 : s.st.low + span * 0.50;
        const double gpHi = up ? s.st.high - span * 0.50 : s.st.low + span * 0.65;
        if (touches(L, gpLo, gpHi) && !touches(P, gpLo, gpHi) && (up ? L.c >= gpLo : L.c <= gpHi)) {
            add(out, FIB_RETRACEMENT, tf, up ? 1 : -1, "แตะโซน Fibonacci Golden Pocket (50-61.8%%) %s-%s", px(gpLo).c_str(), px(gpHi).c_str());
        }
    }
    if (on(enabled, PREMIUM_DISCOUNT_EXTREME) && s.st.high > s.st.low) {
        if (s.zonePct >= 90) add(out, PREMIUM_DISCOUNT_EXTREME, tf, -1, "ราคาอยู่ Premium สุดขอบ (%.0f%% ของกรอบโครงสร้าง)", s.zonePct);
        else if (s.zonePct <= 10) add(out, PREMIUM_DISCOUNT_EXTREME, tf, 1, "ราคาอยู่ Discount สุดขอบ (%.0f%% ของกรอบโครงสร้าง)", s.zonePct);
    }

    // ---- liquidity
    if (on(enabled, LIQUIDITY_SWEEP_REJECTION)) {
        if (s.bull.event == smc::Liq::Sweep || s.sweepBull) {
            add(out, LIQUIDITY_SWEEP_REJECTION, tf, 1, "กวาดสภาพคล่องด้านล่าง (ต่ำสุด %s) แล้วปิดกลับที่ %s", px(L.l).c_str(), c);
        } else if (s.bear.event == smc::Liq::Sweep || s.sweepBear) {
            add(out, LIQUIDITY_SWEEP_REJECTION, tf, -1, "กวาดสภาพคล่องด้านบน (สูงสุด %s) แล้วปิดกลับที่ %s", px(L.h).c_str(), c);
        }
    }
    if (on(enabled, EQ_POOL_FORMED)) {
        for (const smc::LiquidityZone& z : s.liquidity) {
            if (z.equal && fabs(z.price - L.c) <= atr * 1.5) {
                add(out, EQ_POOL_FORMED, tf, z.high ? 1 : -1, "สะสมสภาพคล่อง %s ที่ %s (%d จุดเท่ากัน)", z.high ? "EQH" : "EQL", px(z.price).c_str(),
                    z.strength);
                break;
            }
        }
    }
    if (on(enabled, LIQUIDITY_VOID) && n >= 4) {
        const mkt::Bar& M = b[n - 3];
        if (L.l - M.h > atr * 0.8 && P.c > P.o) {
            add(out, LIQUIDITY_VOID, tf, 1, "เกิดช่องว่างสภาพคล่องขาขึ้น %s-%s (%.1f ATR)", px(M.h).c_str(), px(L.l).c_str(), (L.l - M.h) / atr);
        } else if (M.l - L.h > atr * 0.8 && P.c < P.o) {
            add(out, LIQUIDITY_VOID, tf, -1, "เกิดช่องว่างสภาพคล่องขาลง %s-%s (%.1f ATR)", px(L.h).c_str(), px(M.l).c_str(), (M.l - L.h) / atr);
        }
    }
    if (on(enabled, SESSION_LEVEL_SWEEP) && n >= 28) {
        double sHi = -INFINITY, sLo = INFINITY;
        for (int i = n - 26; i < n - 2; i++) sHi = std::max(sHi, b[i].h), sLo = std::min(sLo, b[i].l);
        if (P.h <= sHi && L.h > sHi + atr * 0.1 && L.c < sHi) {
            add(out, SESSION_LEVEL_SWEEP, tf, -1, "กวาด High ช่วงก่อนหน้า (%s) แล้วปิดกลับที่ %s", px(sHi).c_str(), c);
        } else if (P.l >= sLo && L.l < sLo - atr * 0.1 && L.c > sLo) {
            add(out, SESSION_LEVEL_SWEEP, tf, 1, "กวาด Low ช่วงก่อนหน้า (%s) แล้วปิดกลับที่ %s", px(sLo).c_str(), c);
        }
    }

    // ---- trend
    const mkt::Series e20 = mkt::ema(b, 20), e50 = mkt::ema(b, 50), e200 = mkt::ema(b, 200);
    v.e20 = e20[n - 1], v.e50 = e50[n - 1], v.e200 = e200[n - 1];
    auto crossed = [&](double now, double before) { return !isnan(now) && !isnan(before) && sign(now) && sign(before) && sign(now) != sign(before); };
    if (on(enabled, EMA_CROSS) && crossed(e20[n - 1] - e50[n - 1], e20[n - 2] - e50[n - 2])) {
        const int d = sign(e20[n - 1] - e50[n - 1]);
        add(out, EMA_CROSS, tf, d, "EMA20 ตัด%s EMA50", d > 0 ? "ขึ้นเหนือ" : "ลงใต้");
    }
    if (on(enabled, GOLDEN_DEATH_CROSS) && crossed(e50[n - 1] - e200[n - 1], e50[n - 2] - e200[n - 2])) {
        const int d = sign(e50[n - 1] - e200[n - 1]);
        add(out, GOLDEN_DEATH_CROSS, tf, d, "%s: EMA50 ตัด%s EMA200", d > 0 ? "Golden cross" : "Death cross", d > 0 ? "ขึ้นเหนือ" : "ลงใต้");
    }
    if (on(enabled, PRICE_CROSS_EMA200) && crossed(L.c - e200[n - 1], P.c - e200[n - 2])) {
        const int d = sign(L.c - e200[n - 1]);
        add(out, PRICE_CROSS_EMA200, tf, d, "ราคาปิด%s EMA200 (%s)", d > 0 ? "ขึ้นเหนือ" : "ลงใต้", px(e200[n - 1]).c_str());
    }
    if (on(enabled, EMA_RIBBON_ALIGN) && !isnan(v.e200)) {
        if (L.c > v.e20 && v.e20 > v.e50 && v.e50 > v.e200) add(out, EMA_RIBBON_ALIGN, tf, 1, "ราคา > EMA20 > EMA50 > EMA200 (เรียงขาขึ้น)");
        else if (L.c < v.e20 && v.e20 < v.e50 && v.e50 < v.e200) add(out, EMA_RIBBON_ALIGN, tf, -1, "ราคา < EMA20 < EMA50 < EMA200 (เรียงขาลง)");
    }
    const mkt::Adx ax = mkt::adx(b), axPrev = mkt::adx(prev);
    v.adx = ax.adx;
    if (on(enabled, ADX_TREND_BIRTH) && !isnan(ax.adx) && !isnan(axPrev.adx) && axPrev.adx < 25 && ax.adx >= 25) {
        const int d = ax.plusDi > ax.minusDi ? 1 : -1;
        add(out, ADX_TREND_BIRTH, tf, d, "ADX ขึ้นเหนือ 25 (%.0f) ฝั่ง%s", ax.adx, d > 0 ? "ขึ้น (+DI นำ)" : "ลง (-DI นำ)");
    }
    if (on(enabled, ADX_EXHAUSTION) && !isnan(ax.adx) && !isnan(axPrev.adx) && axPrev.adx >= 40 && ax.adx < axPrev.adx - 0.8) {
        const int d = ax.plusDi > ax.minusDi ? -1 : 1;
        add(out, ADX_EXHAUSTION, tf, d, "ADX หักหัวลงจากโซนร้อนแรง (%.0f -> %.0f) เทรนด์เริ่มอ่อนแรง", axPrev.adx, ax.adx);
    }
    if (on(enabled, ICHIMOKU_TK_CROSS) || on(enabled, ICHIMOKU_CLOUD_BREAK)) {
        auto midHL = [&](int end, int len) {
            double hi = -INFINITY, lo = INFINITY;
            for (int i = std::max(0, end - len); i < end; i++) hi = std::max(hi, b[i].h), lo = std::min(lo, b[i].l);
            return (hi + lo) / 2;
        };
        const double tkNow = midHL(n, 9) - midHL(n, 26), tkPrev = midHL(n - 1, 9) - midHL(n - 1, 26);
        if (on(enabled, ICHIMOKU_TK_CROSS) && crossed(tkNow, tkPrev)) {
            const int d = sign(tkNow);
            add(out, ICHIMOKU_TK_CROSS, tf, d, "Ichimoku Tenkan ตัด%s Kijun", d > 0 ? "ขึ้นเหนือ" : "ลงใต้");
        }
        if (on(enabled, ICHIMOKU_CLOUD_BREAK) && n >= 78) {
            const double sa = (midHL(n - 25, 9) + midHL(n - 25, 26)) / 2, sb = midHL(n - 25, 52);
            const double saP = (midHL(n - 26, 9) + midHL(n - 26, 26)) / 2, sbP = midHL(n - 26, 52);
            const double cTop = std::max(sa, sb), cBot = std::min(sa, sb), cTopP = std::max(saP, sbP), cBotP = std::min(saP, sbP);
            if (L.c > cTop && P.c <= cTopP) add(out, ICHIMOKU_CLOUD_BREAK, tf, 1, "ราคาปิดทะลุเหนือเมฆ Ichimoku (%s)", px(cTop).c_str());
            else if (L.c < cBot && P.c >= cBotP) add(out, ICHIMOKU_CLOUD_BREAK, tf, -1, "ราคาปิดหลุดใต้เมฆ Ichimoku (%s)", px(cBot).c_str());
        }
    }

    // ---- momentum
    const double rsi = mkt::rsi(b, 14), rsiPrev = mkt::rsi(b, 14, n - 1);
    v.rsi = rsi;
    if (!isnan(rsi) && !isnan(rsiPrev)) {
        if (on(enabled, RSI_EXIT_EXTREME)) {
            if (rsiPrev < 30 && rsi >= 30) add(out, RSI_EXIT_EXTREME, tf, 1, "RSI ออกจาก oversold (%.0f -> %.0f)", rsiPrev, rsi);
            else if (rsiPrev > 70 && rsi <= 70) add(out, RSI_EXIT_EXTREME, tf, -1, "RSI ออกจาก overbought (%.0f -> %.0f)", rsiPrev, rsi);
        }
        if (on(enabled, RSI_50_CROSS)) {
            if (rsiPrev < 50 && rsi >= 50) add(out, RSI_50_CROSS, tf, 1, "RSI ตัดขึ้นเหนือ 50 (%.0f)", rsi);
            else if (rsiPrev > 50 && rsi <= 50) add(out, RSI_50_CROSS, tf, -1, "RSI ตัดลงใต้ 50 (%.0f)", rsi);
        }
    }
    if (on(enabled, RSI_DIVERGENCE)) {
        // a swing confirmed by the last closed bar, against the swing before it
        if (ls.size() >= 2 && ls.back().index == n - 4) {
            const smc::Swing &a = ls[ls.size() - 2], &z = ls.back();
            const double ra = mkt::rsi(b, 14, a.index + 1), rz = mkt::rsi(b, 14, z.index + 1);
            if (z.index - a.index <= 60 && z.price < a.price && !isnan(ra) && rz > ra + 2) {
                add(out, RSI_DIVERGENCE, tf, 1, "Bullish divergence: ราคาทำ low ต่ำลง (%s) แต่ RSI ยกขึ้น (%.0f -> %.0f)", px(z.price).c_str(), ra, rz);
            }
        }
        if (hs.size() >= 2 && hs.back().index == n - 4) {
            const smc::Swing &a = hs[hs.size() - 2], &z = hs.back();
            const double ra = mkt::rsi(b, 14, a.index + 1), rz = mkt::rsi(b, 14, z.index + 1);
            if (z.index - a.index <= 60 && z.price > a.price && !isnan(ra) && rz < ra - 2) {
                add(out, RSI_DIVERGENCE, tf, -1, "Bearish divergence: ราคาทำ high สูงขึ้น (%s) แต่ RSI ลดลง (%.0f -> %.0f)", px(z.price).c_str(), ra, rz);
            }
        }
    }
    const mkt::Macd m = mkt::macd(b), mp = mkt::macd(prev);
    const mkt::Series e12 = mkt::ema(b, 12), e26 = mkt::ema(b, 26);
    if (on(enabled, MACD_SIGNAL_CROSS) && m.barsSinceCross == 0 && !isnan(m.hist)) {
        add(out, MACD_SIGNAL_CROSS, tf, sign(m.hist), "MACD ตัด%sเส้นสัญญาณ", m.hist > 0 ? "ขึ้นเหนือ" : "ลงใต้");
    }
    if (on(enabled, MACD_ZERO_CROSS) && crossed(e12[n - 1] - e26[n - 1], e12[n - 2] - e26[n - 2])) {
        const int d = sign(e12[n - 1] - e26[n - 1]);
        add(out, MACD_ZERO_CROSS, tf, d, "MACD ตัด%sเส้นศูนย์", d > 0 ? "ขึ้นเหนือ" : "ลงใต้");
    }
    if (on(enabled, MACD_HISTOGRAM_TURN) && n >= 40 && !isnan(m.hist) && !isnan(mp.hist)) {
        const mkt::Macd mpp = mkt::macd(mkt::Bars(b.begin(), b.end() - 2));
        if (!isnan(mpp.hist) && sign(m.hist) == sign(mp.hist) && sign(mp.hist) == sign(mpp.hist) &&
            fabs(mp.hist) > fabs(mpp.hist) && fabs(m.hist) < fabs(mp.hist) * 0.85 && fabs(mp.hist) > atr * 0.04) {
            const int d = m.hist < 0 ? 1 : -1;
            add(out, MACD_HISTOGRAM_TURN, tf, d, "MACD Histogram หดตัวกลับทิศจากจุดพีค (%s)", d > 0 ? "แรงขายชะลอ" : "แรงซื้อชะลอ");
        }
    }
    if (on(enabled, MACD_DIVERGENCE)) {
        if (ls.size() >= 2 && ls.back().index == n - 4) {
            const smc::Swing &a = ls[ls.size() - 2], &z = ls.back();
            const double ma = e12[a.index] - e26[a.index], mz = e12[z.index] - e26[z.index];
            if (z.index - a.index <= 60 && z.price < a.price && !isnan(ma) && !isnan(mz) && mz > ma && ma < 0) {
                add(out, MACD_DIVERGENCE, tf, 1, "MACD Bullish divergence: ราคาทำ low ต่ำลง (%s) แต่ MACD ยกตัวขึ้น", px(z.price).c_str());
            }
        }
        if (hs.size() >= 2 && hs.back().index == n - 4) {
            const smc::Swing &a = hs[hs.size() - 2], &z = hs.back();
            const double ma = e12[a.index] - e26[a.index], mz = e12[z.index] - e26[z.index];
            if (z.index - a.index <= 60 && z.price > a.price && !isnan(ma) && !isnan(mz) && mz < ma && ma > 0) {
                add(out, MACD_DIVERGENCE, tf, -1, "MACD Bearish divergence: ราคาทำ high สูงขึ้น (%s) แต่ MACD ลดลง", px(z.price).c_str());
            }
        }
    }
    if (on(enabled, STOCH_EXTREME_CROSS) && n >= 20) {
        double k[4] = {};
        for (int s2 = 0; s2 < 4; s2++) {
            const int end = n - 3 + s2;
            double hi = -INFINITY, lo = INFINITY;
            for (int i = end - 14; i < end; i++) hi = std::max(hi, b[i].h), lo = std::min(lo, b[i].l);
            k[s2] = hi > lo ? (b[end - 1].c - lo) / (hi - lo) * 100.0 : 50.0;
        }
        const double dPrev = (k[0] + k[1] + k[2]) / 3.0, dNow = (k[1] + k[2] + k[3]) / 3.0;
        if (k[2] <= dPrev && k[3] > dNow && dNow < 20) {
            add(out, STOCH_EXTREME_CROSS, tf, 1, "Stochastic %%K ตัดขึ้นเหนือ %%D ในโซน oversold (%.0f)", dNow);
        } else if (k[2] >= dPrev && k[3] < dNow && dNow > 80) {
            add(out, STOCH_EXTREME_CROSS, tf, -1, "Stochastic %%K ตัดลงใต้ %%D ในโซน overbought (%.0f)", dNow);
        }
    }
    if (on(enabled, CCI_100_CROSS) && n >= 22) {
        auto cciAt = [&](int end) {
            double s2 = 0;
            for (int i = end - 20; i < end; i++) s2 += (b[i].h + b[i].l + b[i].c) / 3.0;
            const double sma = s2 / 20.0;
            double mad = 0;
            for (int i = end - 20; i < end; i++) mad += fabs((b[i].h + b[i].l + b[i].c) / 3.0 - sma);
            mad /= 20.0;
            const double tp = (b[end - 1].h + b[end - 1].l + b[end - 1].c) / 3.0;
            return mad > 0 ? (tp - sma) / (0.015 * mad) : 0.0;
        };
        const double cNow = cciAt(n), cPrev = cciAt(n - 1);
        if (cPrev <= 100 && cNow > 100) add(out, CCI_100_CROSS, tf, 1, "CCI ทะลุ +100 ขึ้น (%.0f)", cNow);
        else if (cPrev >= -100 && cNow < -100) add(out, CCI_100_CROSS, tf, -1, "CCI หลุด -100 ลง (%.0f)", cNow);
    }
    if (on(enabled, MOMENTUM_EXHAUSTION) && !isnan(rsi) && n >= 6) {
        int streak = 0;
        for (int i = n - 5; i < n; i++) streak += sign(b[i].c - b[i].o);
        if (streak == 5 && rsi >= 72) add(out, MOMENTUM_EXHAUSTION, tf, -1, "แท่งเขียว 5 แท่งติด + RSI ตึง (%.0f) เสี่ยงหมดแรงซื้อ", rsi);
        else if (streak == -5 && rsi <= 28) add(out, MOMENTUM_EXHAUSTION, tf, 1, "แท่งแดง 5 แท่งติด + RSI ตึง (%.0f) เสี่ยงหมดแรงขาย", rsi);
    }

    // ---- volatility
    const mkt::Bollinger bb = mkt::bollinger(b), bbPrev = mkt::bollinger(prev);
    v.squeeze = bb.squeeze;
    if (on(enabled, VOLATILITY_SQUEEZE) && bb.squeeze) add(out, VOLATILITY_SQUEEZE, tf, 0, "Bollinger บีบตัว (กว้าง %.2f%%) รอระเบิด", bb.widthPct);
    if (on(enabled, SQUEEZE_FIRE) && bbPrev.squeeze && !isnan(bbPrev.upper)) {
        if (L.c > bbPrev.upper) add(out, SQUEEZE_FIRE, tf, 1, "ระเบิดขึ้นจากการบีบตัว ปิด %s เหนือขอบบน", c);
        else if (L.c < bbPrev.lower) add(out, SQUEEZE_FIRE, tf, -1, "ระเบิดลงจากการบีบตัว ปิด %s ใต้ขอบล่าง", c);
    }
    if (on(enabled, BAND_REJECTION) && !isnan(bb.upper)) {
        if (L.h > bb.upper && L.c < bb.upper && L.c < L.o) add(out, BAND_REJECTION, tf, -1, "ทะลุขอบบน Bollinger (%s) แล้วปิดกลับ", px(bb.upper).c_str());
        else if (L.l < bb.lower && L.c > bb.lower && L.c > L.o) add(out, BAND_REJECTION, tf, 1, "ทะลุขอบล่าง Bollinger (%s) แล้วปิดกลับ", px(bb.lower).c_str());
    }
    if (on(enabled, BAND_WALK) && !isnan(bb.percentB) && !isnan(bbPrev.percentB) && n >= 4) {
        if (L.c > P.c && P.c > b[n - 3].c && bb.percentB >= 0.85 && bbPrev.percentB >= 0.80) {
            add(out, BAND_WALK, tf, 1, "ราคาปิดเกาะขอบบน Bollinger ต่อเนื่อง (%%B %.0f%%)", bb.percentB * 100);
        } else if (L.c < P.c && P.c < b[n - 3].c && bb.percentB <= 0.15 && bbPrev.percentB <= 0.20) {
            add(out, BAND_WALK, tf, -1, "ราคาปิดเกาะขอบล่าง Bollinger ต่อเนื่อง (%%B %.0f%%)", bb.percentB * 100);
        }
    }
    if (on(enabled, ATR_CONTRACTION) && n >= 45) {
        auto avgRange5 = [&](int end) {
            double s2 = 0;
            for (int i = end - 5; i < end; i++) s2 += b[i].h - b[i].l;
            return s2 / 5.0;
        };
        const double cur5 = avgRange5(n);
        bool lowest = cur5 <= atr * 0.75;
        for (int j = 1; lowest && j < 40; j++) lowest = cur5 <= avgRange5(n - j);
        if (lowest) add(out, ATR_CONTRACTION, tf, 0, "ความผันผวนหดตัวต่ำสุดในรอบ 40 แท่ง (เฉลี่ย 5 แท่ง %.2f ATR)", cur5 / atr);
    }
    if (on(enabled, NR7_INSIDE_BAR) && n >= 7 && range > 0 && L.h <= P.h && L.l >= P.l) {
        bool nr7 = true;
        for (int i = n - 7; i < n - 1; i++) nr7 = nr7 && range < (b[i].h - b[i].l);
        if (nr7) add(out, NR7_INSIDE_BAR, tf, 0, "แท่ง NR7 + Inside bar แคบสุดใน 7 แท่ง (%s-%s) รอเลือกทาง", px(L.l).c_str(), px(L.h).c_str());
    }

    // ---- volume
    const double avgVol = mkt::avgVolume(b, 20);
    if (on(enabled, VOLUME_SPIKE) && avgVol > 0 && L.v > avgVol * 2.5) {
        add(out, VOLUME_SPIKE, tf, v.lastDir, "Volume %.1f เท่าของค่าเฉลี่ย 20 แท่ง (แท่ง%s)", L.v / avgVol, v.lastDir > 0 ? "เขียว" : (v.lastDir < 0 ? "แดง" : "โดจิ"));
    }
    if (on(enabled, VOLUME_ABSORPTION) && avgVol > 0 && L.v >= avgVol * 1.8 && range <= atr * 0.45) {
        const int d = (L.c - L.l >= L.h - L.c) ? 1 : -1;
        add(out, VOLUME_ABSORPTION, tf, d, "Volume พุ่ง %.1f เท่าแต่แท่งแคบ %.2f ATR (ดูดซับแรง%s)", L.v / avgVol, range / atr, d > 0 ? "ขาย" : "ซื้อ");
    }
    if (on(enabled, VWAP_RECLAIM) && avgVol > 0 && n >= 22) {
        auto vwapAt = [&](int end) {
            double pv = 0, vv = 0;
            for (int i = end - 20; i < end; i++) {
                pv += ((b[i].h + b[i].l + b[i].c) / 3.0) * b[i].v;
                vv += b[i].v;
            }
            return vv > 0 ? pv / vv : NAN;
        };
        const double vwNow = vwapAt(n), vwPrev = vwapAt(n - 1);
        if (crossed(L.c - vwNow, P.c - vwPrev) && fabs(L.c - vwNow) >= atr * 0.25 && body >= atr * 0.4) {
            const int d = L.c > vwNow ? 1 : -1;
            add(out, VWAP_RECLAIM, tf, d, "ราคาปิดตัด%s VWAP (%s)", d > 0 ? "ขึ้นเหนือ" : "ลงใต้", px(vwNow).c_str());
        }
    }

    // ---- candles
    const double upper = L.h - std::max(L.c, L.o), lower = std::min(L.c, L.o) - L.l, pBody = fabs(P.c - P.o);
    if (on(enabled, ENGULFING_AT_LEVEL) && body > pBody && body >= atr * 0.3) {
        const bool bullE = L.c > L.o && P.c < P.o && L.c >= P.o && L.o <= P.c;
        const bool bearE = L.c < L.o && P.c > P.o && L.c <= P.o && L.o >= P.c;
        const double lowest = std::min(L.l, P.l), highest = std::max(L.h, P.h);
        const bool atSup = (sup.touches && lowest <= sup.price + atr * 0.5) || (v.obBull[1] && lowest <= v.obBull[1]);
        const bool atRes = (res.touches && highest >= res.price - atr * 0.5) || (v.obBear[1] && highest >= v.obBear[0]);
        if (bullE && atSup) add(out, ENGULFING_AT_LEVEL, tf, 1, "แท่งกลืนกินขาขึ้นที่แนวรับ ปิด %s", c);
        else if (bearE && atRes) add(out, ENGULFING_AT_LEVEL, tf, -1, "แท่งกลืนกินขาลงที่แนวต้าน ปิด %s", c);
    }
    if (on(enabled, PIN_BAR) && range >= atr * 0.8) {
        if (lower >= range * 0.6 && upper <= range * 0.2) add(out, PIN_BAR, tf, 1, "Pin bar ไส้ล่างยาว (ต่ำสุด %s ปิด %s)", px(L.l).c_str(), c);
        else if (upper >= range * 0.6 && lower <= range * 0.2) add(out, PIN_BAR, tf, -1, "Pin bar ไส้บนยาว (สูงสุด %s ปิด %s)", px(L.h).c_str(), c);
    }
    if (on(enabled, INSIDE_BAR_BREAK) && n >= 4) {
        const mkt::Bar& M = b[n - 3];
        if (P.h <= M.h && P.l >= M.l) {
            if (L.c > M.h) add(out, INSIDE_BAR_BREAK, tf, 1, "ทะลุ inside bar ขึ้น (เหนือ %s)", px(M.h).c_str());
            else if (L.c < M.l) add(out, INSIDE_BAR_BREAK, tf, -1, "ทะลุ inside bar ลง (ใต้ %s)", px(M.l).c_str());
        }
    }
    if (on(enabled, IMPULSE_CANDLE) && body > atrPrev * 1.5 && range > 0 && body >= range * 0.7) {
        add(out, IMPULSE_CANDLE, tf, v.lastDir, "แท่งแรง%s ตัวแท่ง %.1f ATR ปิด %s", v.lastDir > 0 ? "ขึ้น" : "ลง", body / atrPrev, c);
    }
    if (on(enabled, STAR_PATTERN) && n >= 4) {
        const mkt::Bar& M = b[n - 3];
        const double mBody = fabs(M.c - M.o);
        if (mBody >= atr * 0.6 && pBody <= mBody * 0.35 && body >= mBody * 0.5) {
            if (M.c < M.o && L.c > L.o && L.c >= (M.o + M.c) / 2) add(out, STAR_PATTERN, tf, 1, "Morning Star (กลับตัวขึ้น 3 แท่ง) ปิด %s", c);
            else if (M.c > M.o && L.c < L.o && L.c <= (M.o + M.c) / 2) add(out, STAR_PATTERN, tf, -1, "Evening Star (กลับตัวลง 3 แท่ง) ปิด %s", c);
        }
    }
    if (on(enabled, THREE_SOLDIERS_CROWS) && n >= 5) {
        const mkt::Bar &M = b[n - 3], &B4 = b[n - 4];
        if (M.c > M.o && P.c > P.o && L.c > L.o && P.c > M.c && L.c > P.c && (L.c - M.o) >= atr * 1.4 && B4.c <= B4.o) {
            add(out, THREE_SOLDIERS_CROWS, tf, 1, "Three White Soldiers (เขียวเรียง 3 แท่ง) ปิด %s", c);
        } else if (M.c < M.o && P.c < P.o && L.c < L.o && P.c < M.c && L.c < P.c && (M.o - L.c) >= atr * 1.4 && B4.c >= B4.o) {
            add(out, THREE_SOLDIERS_CROWS, tf, -1, "Three Black Crows (แดงเรียง 3 แท่ง) ปิด %s", c);
        }
    }

    // ---- chart pattern
    if (on(enabled, DOUBLE_TOP_BOTTOM)) {
        for (int pass = 0; pass < 2; pass++) {
            const bool top = pass == 0;
            const PsVector<smc::Swing>& sw = top ? hs : ls;
            if (sw.size() < 2) continue;
            const smc::Swing &a = sw[sw.size() - 2], &z = sw.back();
            if (z.index - a.index < 5 || z.index < n - 40 || fabs(z.price - a.price) > atr * 0.3) continue;
            double neck = top ? INFINITY : -INFINITY;
            for (int i = a.index; i <= z.index; i++) neck = top ? std::min(neck, b[i].l) : std::max(neck, b[i].h);
            if (top && L.c < neck && P.c >= neck) add(out, DOUBLE_TOP_BOTTOM, tf, -1, "Double top ที่ %s หลุด neckline %s", px(z.price).c_str(), px(neck).c_str());
            if (!top && L.c > neck && P.c <= neck) add(out, DOUBLE_TOP_BOTTOM, tf, 1, "Double bottom ที่ %s ทะลุ neckline %s", px(z.price).c_str(), px(neck).c_str());
        }
    }
    if (on(enabled, HEAD_SHOULDERS)) {
        for (int pass = 0; pass < 2; pass++) {
            const bool top = pass == 0;
            const PsVector<smc::Swing>& sw = top ? hs : ls;
            if (sw.size() < 3) continue;
            const smc::Swing &s1 = sw[sw.size() - 3], &hd = sw[sw.size() - 2], &s2 = sw.back();
            if (s2.index < n - 30 || fabs(s1.price - s2.price) > atr * 0.6) continue;
            const bool headOk = top ? (hd.price > s1.price + atr * 0.3 && hd.price > s2.price + atr * 0.3)
                                    : (hd.price < s1.price - atr * 0.3 && hd.price < s2.price - atr * 0.3);
            if (!headOk) continue;
            double n1 = top ? INFINITY : -INFINITY, n2 = n1;
            for (int i = s1.index; i <= hd.index; i++) n1 = top ? std::min(n1, b[i].l) : std::max(n1, b[i].h);
            for (int i = hd.index; i <= s2.index; i++) n2 = top ? std::min(n2, b[i].l) : std::max(n2, b[i].h);
            const double neck = top ? std::min(n1, n2) : std::max(n1, n2);
            if (top && L.c < neck && P.c >= neck) add(out, HEAD_SHOULDERS, tf, -1, "Head & Shoulders (หัวที่ %s) หลุด neckline %s", px(hd.price).c_str(), px(neck).c_str());
            if (!top && L.c > neck && P.c <= neck) add(out, HEAD_SHOULDERS, tf, 1, "Inverse Head & Shoulders (หัวที่ %s) ทะลุ neckline %s", px(hd.price).c_str(), px(neck).c_str());
        }
    }

    // ---- the five-strategy engine
    if (on(enabled, STRATEGY_VOTE)) {
        const mkt::Signals g = mkt::signals(b);
        if (g.valid && abs(g.consensus) >= 2) {
            const mkt::Signals gp = mkt::signals(prev);
            if (!gp.valid || gp.consensus != g.consensus) {
                add(out, STRATEGY_VOTE, tf, sign(g.consensus), "5 กลยุทธ์โหวต%sแรง (%d ซื้อ / %d ขาย, %s)", g.consensus > 0 ? "ซื้อ" : "ขาย", g.buys, g.sells,
                    mkt::regimeTh(g.regime));
            }
        }
    }

    // ---- anomaly
    if (on(enabled, PRICE_ANOMALY) && range > atrPrev * 3) add(out, PRICE_ANOMALY, tf, 0, "แท่งกว้าง %.1f ATR (%s-%s)", range / atrPrev, px(L.l).c_str(), px(L.h).c_str());

    // ---- for LTF_PULLBACK_END (read on M15)
    if (!isnan(e50[n - 1]) && !isnan(e20[n - 2])) {
        double lo5 = INFINITY, hi5 = -INFINITY;
        for (int i = n - 5; i < n; i++) lo5 = std::min(lo5, b[i].l), hi5 = std::max(hi5, b[i].h);
        v.pullbackUp = lo5 <= e50[n - 1] + atr * 0.1 && P.c < e20[n - 2] && L.c > e20[n - 1];
        v.pullbackDown = hi5 >= e50[n - 1] - atr * 0.1 && P.c > e20[n - 2] && L.c < e20[n - 1];
    }
}

// ---------------------------------------------------------------- the fixed factors

enum class Market : uint8_t { Crypto, Fx, Other };  // Fx = currencies + metals (closed at the weekend)

/** From the TradingView symbol (EXCHANGE:SYMBOL). */
inline Market marketOf(const char* tvSymbol) {
    std::string s = tvSymbol ? tvSymbol : "";
    for (char& ch : s) ch = (char)toupper((unsigned char)ch);
    const size_t colon = s.find(':');
    const std::string ex = colon == std::string::npos ? "" : s.substr(0, colon), sym = colon == std::string::npos ? s : s.substr(colon + 1);
    for (const char* e : {"BINANCE", "BITSTAMP", "COINBASE", "KRAKEN", "BYBIT", "OKX", "CRYPTOCAP", "CRYPTO", "KUCOIN", "BITFINEX"}) {
        if (ex == e) return Market::Crypto;
    }
    for (const char* e : {"OANDA", "FX", "FX_IDC", "FOREXCOM", "SAXO", "PEPPERSTONE", "ICMARKETS"}) {
        if (ex == e) return Market::Fx;
    }
    if (sym.rfind("XAU", 0) == 0 || sym.rfind("XAG", 0) == 0 || sym == "GOLD" || sym == "SILVER") return Market::Fx;
    if (sym.size() >= 6 && sym.compare(sym.size() - 4, 4, "USDT") == 0) return Market::Crypto;
    return Market::Other;
}

/** The symbol without its exchange: "OANDA:XAUUSD" -> "XAUUSD". */
inline std::string bareSymbol(const char* tvSymbol) {
    const std::string s = tvSymbol ? tvSymbol : "";
    const size_t colon = s.find(':');
    return colon == std::string::npos ? s : s.substr(colon + 1);
}

/** The other market a symbol is read against ("" = none): gold / currencies -> the dollar index, coins -> bitcoin. */
inline const char* intermarketSymbol(const char* tvSymbol) {
    const Market m = marketOf(tvSymbol);
    const std::string s = bareSymbol(tvSymbol);
    if (m == Market::Fx) return "TVC:DXY";
    if (m == Market::Crypto && s.rfind("BTC", 0) != 0) return "BINANCE:BTCUSDT";
    return "";
}

/**
 * The factors read once a scan: the timeframes together, the clock, the other market.
 * `v`: the four timeframes' pictures; `jobTf`: the job's timeframe (what these events are counted on);
 * `inter`: the other market's closed H1 bars (may be empty).
 */
inline void scanFixed(const TfView v[kTfCount], int jobTf, const char* tvSymbol, uint32_t now, const mkt::Bars& inter, uint64_t enabled,
                      uint32_t checkSec, std::vector<Hit>& out) {
    using detail::add;
    using detail::on;
    const int t15 = v[M15].ok ? v[M15].trend : 0, t1 = v[H1].ok ? v[H1].trend : 0, t4 = v[H4].ok ? v[H4].trend : 0;
    if (on(enabled, ALL_TF_ALIGNED) && t4 && t4 == t1 && t1 == t15) {
        add(out, ALL_TF_ALIGNED, jobTf, t4, "โครงสร้าง H4/H1/M15 เรียงเป็น%sทั้งหมด", t4 > 0 ? "ขาขึ้น" : "ขาลง");
    }
    if (on(enabled, HTF_CONFLICT) && t4 && t15 == -t4) {
        add(out, HTF_CONFLICT, jobTf, 0, "M15 เป็น%s สวนทาง H4 ที่เป็น%s", t15 > 0 ? "ขาขึ้น" : "ขาลง", t4 > 0 ? "ขาขึ้น" : "ขาลง");
    }
    if (on(enabled, LTF_PULLBACK_END) && t4 && t4 == t1 && v[M15].ok) {
        if (t4 > 0 && v[M15].pullbackUp) add(out, LTF_PULLBACK_END, M15, 1, "M15 ย่อถึง EMA50 แล้วปิดกลับเหนือ EMA20 ตามเทรนด์ขาขึ้นของ H4/H1");
        if (t4 < 0 && v[M15].pullbackDown) add(out, LTF_PULLBACK_END, M15, -1, "M15 เด้งถึง EMA50 แล้วปิดกลับใต้ EMA20 ตามเทรนด์ขาลงของ H4/H1");
    }
    if (on(enabled, MTF_RSI_CONFLUENCE) && v[M5].ok && v[M15].ok && v[H1].ok) {
        if (v[M5].rsi <= 32 && v[M15].rsi <= 35 && v[H1].rsi <= 38) {
            add(out, MTF_RSI_CONFLUENCE, jobTf, 1, "RSI โซนขายมากเกินไปพร้อมกัน 3 TF (M5 %.0f / M15 %.0f / H1 %.0f)", v[M5].rsi, v[M15].rsi, v[H1].rsi);
        } else if (v[M5].rsi >= 68 && v[M15].rsi >= 65 && v[H1].rsi >= 62) {
            add(out, MTF_RSI_CONFLUENCE, jobTf, -1, "RSI โซนซื้อมากเกินไปพร้อมกัน 3 TF (M5 %.0f / M15 %.0f / H1 %.0f)", v[M5].rsi, v[M15].rsi, v[H1].rsi);
        }
    }
    if (on(enabled, SESSION_OPEN) && now && marketOf(tvSymbol) != Market::Other) {
        const uint32_t sod = now % 86400u, window = std::max<uint32_t>(checkSec * 2, 600);
        struct S {
            uint32_t at;
            const char* name;
        };
        for (const S& x : {S{0, "Asia"}, S{7 * 3600, "London"}, S{12 * 3600, "New York"}}) {
            if (sod >= x.at && sod - x.at < window) add(out, SESSION_OPEN, jobTf, 0, "เปิด session %s", x.name);
        }
    }
    const int n = (int)inter.size();
    if (n >= 20) {
        const mkt::Bar& L = inter[n - 1];
        const mkt::Bars prev(inter.begin(), inter.end() - 1);
        const double a = mkt::atr(prev, 14), body = L.c - L.o;
        if (a > 0 && fabs(body) > a * 1.5) {
            const Market m = marketOf(tvSymbol);
            const std::string s = bareSymbol(tvSymbol);
            if (m == Market::Fx && on(enabled, DXY_MOVE)) {
                // a stronger dollar: down for gold and XXXUSD, up for USDXXX
                const int d = (body > 0 ? 1 : -1) * (s.rfind("USD", 0) == 0 ? 1 : -1);
                add(out, DXY_MOVE, H1, d, "ดอลลาร์ (DXY) %sแรง %.1f ATR ในแท่ง H1 ล่าสุด", body > 0 ? "แข็ง" : "อ่อน", fabs(body) / a);
            } else if (m == Market::Crypto && on(enabled, CRYPTO_BROAD_MOVE)) {
                add(out, CRYPTO_BROAD_MOVE, H1, body > 0 ? 1 : -1, "Bitcoin %sแรง %.1f ATR ในแท่ง H1 ล่าสุด", body > 0 ? "ขึ้น" : "ลง", fabs(body) / a);
            }
        }
    }
}

/** H4 / H1 / M15 all the same way: +1 / -1, else 0 (the AI may not alert against it). */
inline int htfAlignment(const TfView v[kTfCount]) {
    if (!v[H4].ok || !v[H1].ok || !v[M15].ok) return 0;
    return v[H4].trend && v[H4].trend == v[H1].trend && v[H1].trend == v[M15].trend ? v[H4].trend : 0;
}

inline const char* trendTh(int t) { return t > 0 ? "ขาขึ้น" : (t < 0 ? "ขาลง" : "ไม่มีทิศ"); }

/** "D1 ขาลง · H4 ขาขึ้น · H1 ขาลง · M15 ขาลง · M5 ไม่มีทิศ" (`d1`: T217, the daily bars' picture - may be null) */
inline std::string trendLine(const TfView v[kTfCount], const TfView* d1 = nullptr) {
    std::string s;
    if (d1 && d1->ok) s = std::string("D1 ") + trendTh(d1->trend);
    for (int tf = H4; tf >= M5; tf--) {
        if (!v[tf].ok) continue;
        if (!s.empty()) s += " · ";
        s += tfLabel(tf);
        s += ' ';
        s += trendTh(v[tf].trend);
    }
    return s;
}

/** One timeframe of the market picture: structure + momentum, then its levels. */
inline std::string digestTf(const TfView& x, const char* label) {
    if (!x.ok) return "";
    std::string s;
    char b[448];
    char ev[112] = "";
    if (x.lastEvent != smc::Event::None) {
        snprintf(ev, sizeof(ev), " (ล่าสุด %s %s %d แท่งก่อน)", smc::eventName(x.lastEvent), x.lastSide > 0 ? "ขึ้น" : "ลง", x.lastAgo);
    }
    const char* ema = isnan(x.e200) ? "EMA200 ยังไม่พอแท่ง"
                      : (x.close > x.e20 && x.e20 > x.e50 && x.e50 > x.e200 ? "EMA เรียงขาขึ้น"
                         : (x.close < x.e20 && x.e20 < x.e50 && x.e50 < x.e200 ? "EMA เรียงขาลง"
                            : (x.close > x.e200 ? "ราคาเหนือ EMA200 (EMA ไม่เรียง)" : "ราคาใต้ EMA200 (EMA ไม่เรียง)")));
    snprintf(b, sizeof(b), "[%s] โครงสร้าง%s%s · ปิด %s · โซน %.0f%% (0 = ถูกสุด, 100 = แพงสุด) · %s · RSI %.0f · ADX %.0f · ATR %s%s\n", label,
             trendTh(x.trend), ev, px(x.close).c_str(), x.zonePct, ema, x.rsi, isnan(x.adx) ? 0.0 : x.adx, px(x.atr).c_str(),
             x.squeeze ? " · Bollinger บีบตัว" : "");
    s += b;
    std::string lv = "   ";
    auto level = [&](const char* name, const mkt::Level* l) {
        if (!l[0].touches) return;
        lv += name;
        lv += ' ';
        lv += px(l[0].price);
        if (l[1].touches) lv += " / " + px(l[1].price);
        lv += " · ";
    };
    level("แนวรับ", x.lv.support);
    level("แนวต้าน", x.lv.resistance);
    if (x.obBull[1]) lv += "OB รับ " + px(x.obBull[0]) + "-" + px(x.obBull[1]) + " · ";
    if (x.obBear[1]) lv += "OB ต้าน " + px(x.obBear[0]) + "-" + px(x.obBear[1]) + " · ";
    if (lv.size() > 3) {
        lv.erase(lv.size() - 4);  // the last " · " (the dot is 2 bytes)
        s += lv + "\n";
    }
    return s;
}

/** The market picture, the biggest timeframe first: two lines each (structure + momentum, then the levels).
 *  T217: the daily bars' picture first when there is one (the app's D1 line). */
inline std::string digest(const TfView v[kTfCount], const TfView* d1 = nullptr) {
    std::string s = d1 ? digestTf(*d1, "D1") : std::string();
    for (int tf = H4; tf >= M5; tf--) s += digestTf(v[tf], tfLabel(tf));
    return s;
}

// ---------------------------------------------------------------- T217: the day's and the week's levels

/**
 * The previous day's and week's high / low (PDH / PDL / PWH / PWL, the app's MarketContextDigest) and today's range
 * so far. Seen on the S3 (2026-11-17): every one of 92 alerts was a SELL, and the SELLs in the bottom third of the
 * day's range won 1 in 13 - the AI was not shown where the day's low was.
 */
struct DayLevels {
    bool prevDay = false, prevWeek = false, today = false;
    double pdh = 0, pdl = 0, pwh = 0, pwl = 0, dh = 0, dl = 0;
    uint32_t dayStart = 0;  // the open of today's daily bar (0 = not known)
};

/** The week (Monday first) a daily bar belongs to: +12 h, so a session opening Sunday evening is Monday's. */
inline int64_t weekOf(uint32_t t) { return ((int64_t)(t + 43200u) / 86400 + 3) / 7; }

/** From the closed daily bars (oldest first); `dayStart` = today's bar open (0 = unknown: `now` names the week). */
inline DayLevels dayLevels(const mkt::Bars& d1Closed, uint32_t dayStart, uint32_t now) {
    DayLevels d;
    d.dayStart = dayStart;
    if (d1Closed.empty()) return d;
    d.prevDay = true;
    d.pdh = d1Closed.back().h, d.pdl = d1Closed.back().l;
    const int64_t cur = weekOf(dayStart ? dayStart : now);
    int64_t pw = 0;
    bool any = false;
    for (size_t i = d1Closed.size(); i-- > 0;) {
        const mkt::Bar& b = d1Closed[i];
        const int64_t w = weekOf(b.t);
        if (w >= cur) continue;
        if (!any) pw = w, any = true, d.pwh = b.h, d.pwl = b.l;
        if (w != pw) break;
        d.pwh = std::max(d.pwh, b.h), d.pwl = std::min(d.pwl, b.l);
    }
    d.prevWeek = any;
    return d;
}

/** Today's range: the bars opened since today's daily bar opened, then the price of now. */
inline void addToday(DayLevels& d, const mkt::Bars& bars) {
    if (!d.dayStart) return;
    for (const mkt::Bar& b : bars) {
        if (b.t < d.dayStart) continue;
        if (!d.today) d.dh = b.h, d.dl = b.l, d.today = true;
        d.dh = std::max(d.dh, b.h), d.dl = std::min(d.dl, b.l);
    }
}
inline void addToday(DayLevels& d, double price) {
    if (!d.dayStart || !(price > 0)) return;
    if (!d.today) d.dh = d.dl = price, d.today = true;
    d.dh = std::max(d.dh, price), d.dl = std::min(d.dl, price);
}

/**
 * The prompt's line: each level with its distance in ATR of `atrTf` (+ = above the price), where the price sits in
 * today's range, and the levels it is within half an ATR of. "" = nothing known.
 */
inline std::string dayLine(const DayLevels& d, double price, double atr, const char* atrTf) {
    if (!(price > 0) || !(atr > 0) || !(d.prevDay || d.today)) return "";
    std::string s = std::string("ระดับรายวัน/รายสัปดาห์ (วงเล็บ = ระยะจากราคาเป็น ATR ของ ") + atrTf + ", + = อยู่เหนือราคา):", near;
    char b[160];
    auto one = [&](const char* name, double lvl, const char* nearName = nullptr) {
        const double k = (lvl - price) / atr;
        snprintf(b, sizeof(b), " %s %s (%+.1f)", name, px(lvl).c_str(), k);
        s += b;
        if (fabs(k) <= 0.5) near += std::string(near.empty() ? "" : ", ") + (nearName ? nearName : name);
    };
    if (d.today && d.dh > d.dl) {
        s += " วันนี้";
        one("สูงสุด", d.dh, "สูงสุดของวันนี้");
        one("ต่ำสุด", d.dl, "ต่ำสุดของวันนี้");
        snprintf(b, sizeof(b), " = ราคาอยู่ %.0f%% ของกรอบวันนี้ (0 = ต่ำสุดของวัน) ·", (price - d.dl) / (d.dh - d.dl) * 100);
        s += b;
    }
    if (d.prevDay) {
        s += " เมื่อวาน";
        one("PDH", d.pdh);
        one("PDL", d.pdl);
        if (d.prevWeek) s += " ·";
    }
    if (d.prevWeek) {
        s += " สัปดาห์ก่อน";
        one("PWH", d.pwh);
        one("PWL", d.pwl);
    }
    s += "\n";
    if (!near.empty()) s += "ราคาอยู่ใกล้ " + near + " (ไม่เกินครึ่ง ATR)\n";
    return s;
}

/**
 * T216 (the audit of a wake): of the levels the AI was shown (digest(): support / resistance x2, the order blocks'
 * edges, each timeframe), the one nearest `price` - which level a stop or a target was set at. kind: "S" support,
 * "R" resistance, "OBb" / "OBs" a demand / supply block's edge. tf < 0 = none shown.
 */
constexpr int kNearD1 = kTfCount, kNearDay = kTfCount + 1;  // T217: NearLevel::tf of a daily-bar level / PDH..PWL

struct NearLevel {
    int tf = -1;           // H4..M5, kNearD1, kNearDay
    const char* kind = "";
    double price = 0;
    double distAtr = 0;  // (price asked - the level) / atr: + = the asked price is above the level
    const char* tfName() const { return tf == kNearD1 ? "D1" : (tf == kNearDay ? "day" : tfLabel(tf)); }
};

/** T217: `d1` / `day` (may be null) add the daily bars' levels and PDH / PDL / PWH / PWL / today's high and low
 *  ("dH" / "dL"), shown in the prompt since then. */
inline NearLevel nearestLevel(const TfView v[kTfCount], double price, double atr, const TfView* d1 = nullptr,
                              const DayLevels* day = nullptr) {
    NearLevel best;
    if (!(price > 0) || !(atr > 0)) return best;
    double bestDist = 1e30;
    auto consider = [&](int tf, const char* kind, double lvl) {
        if (!(lvl > 0)) return;
        const double d = fabs(price - lvl);
        if (d < bestDist) bestDist = d, best = {tf, kind, lvl, (price - lvl) / atr};
    };
    auto view = [&](int tf, const TfView& x) {
        if (!x.ok) return;
        for (int k = 0; k < 2; k++) {
            if (x.lv.support[k].touches) consider(tf, "S", x.lv.support[k].price);
            if (x.lv.resistance[k].touches) consider(tf, "R", x.lv.resistance[k].price);
        }
        if (x.obBull[1]) consider(tf, "OBb", x.obBull[0]), consider(tf, "OBb", x.obBull[1]);
        if (x.obBear[1]) consider(tf, "OBs", x.obBear[0]), consider(tf, "OBs", x.obBear[1]);
    };
    if (d1) view(kNearD1, *d1);
    for (int tf = H4; tf >= M5; tf--) view(tf, v[tf]);  // (digest() shows H4..M5)
    if (day) {
        if (day->prevDay) consider(kNearDay, "PDH", day->pdh), consider(kNearDay, "PDL", day->pdl);
        if (day->prevWeek) consider(kNearDay, "PWH", day->pwh), consider(kNearDay, "PWL", day->pwl);
        if (day->today) consider(kNearDay, "dH", day->dh), consider(kNearDay, "dL", day->dl);
    }
    return best;
}

}  // namespace wake
