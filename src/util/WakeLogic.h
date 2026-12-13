/**
 * @file WakeLogic.h
 * @brief market_anticipation (T187) after the factors: when the market is open, the wake budget (cooldown per factor x
 *        timeframe, hourly / daily limits, events carried to the next wake), what each factor's past wakes led to,
 *        the prompt the AI is woken with, its seven-line answer and the rules checked again on it, how each view
 *        turned out (target or stop first) and the summary the user can ask for
 * @see wiki/11-Data-Tools-and-Cards.md · the PersonalAIBot app's automation/wake (WakeGovernor, WakeLearningStore,
 *      WakePrompt, AiViewTracker, WakeVerdictSummary)
 *
 * Pure C++ (host tested); the same file in src/util and firmware-p4/src/util.
 */

#pragma once

#include <time.h>

#include "AnticMoney.h"
#include "WakeFactors.h"

namespace wake {

/** At most `max` bytes, never cut inside a UTF-8 character. */
inline std::string clip(const std::string& s, size_t max) {
    if (s.size() <= max) return s;
    size_t n = max;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return s.substr(0, n);
}

// ---------------------------------------------------------------- market hours

/** US daylight time (second Sunday of March 07:00 UTC .. first Sunday of November 06:00 UTC). */
inline bool usDst(uint32_t epoch) {
    auto daysFromCivil = [](int y, int m, int d) -> int64_t {  // Howard Hinnant
        y -= m <= 2;
        const int era = (y >= 0 ? y : y - 399) / 400;
        const unsigned yoe = (unsigned)(y - era * 400), doy = (153u * (unsigned)(m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
        return (int64_t)era * 146097 + (int64_t)(yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
    };
    const time_t t = (time_t)epoch;
    struct tm g {};
#if defined(_WIN32)
    gmtime_s(&g, &t);
#else
    gmtime_r(&t, &g);
#endif
    const int y = g.tm_year + 1900;
    auto nthSunday = [&](int month, int nth) -> int64_t {
        const int64_t first = daysFromCivil(y, month, 1);
        const int wd = (int)((first + 4) % 7);  // 0 = Sunday (1970-01-01 was a Thursday)
        return first + (7 - wd) % 7 + 7 * (nth - 1);
    };
    const int64_t start = nthSunday(3, 2) * 86400 + 7 * 3600, end = nthSunday(11, 1) * 86400 + 6 * 3600;
    return (int64_t)epoch >= start && (int64_t)epoch < end;
}

struct MarketStatus {
    bool open = true;
    int minutesToWeeklyClose = -1;  // -1 = no weekly close (crypto) / not known
    const char* reasonTh = "";
};

/** Currencies / metals: closed from Friday 17:00 New York to Sunday 17:00. Crypto never closes; anything else is
 *  told from its candles (staleMarket). */
inline MarketStatus marketStatus(Market m, uint32_t epoch) {
    MarketStatus s;
    if (m != Market::Fx || !epoch) return s;
    const int64_t local = (int64_t)epoch - (usDst(epoch) ? 4 : 5) * 3600;
    const int wd = (int)((local / 86400 + 4) % 7);  // 0 = Sunday
    const int sod = (int)(local % 86400);
    const bool closed = wd == 6 || (wd == 5 && sod >= 17 * 3600) || (wd == 0 && sod < 17 * 3600);
    if (closed) {
        s.open = false;
        s.reasonTh = "ตลาดปิดสุดสัปดาห์ (เปิดอีกครั้งเช้าวันจันทร์ตามเวลาไทย)";
        return s;
    }
    const int daysToFri = (5 - wd + 7) % 7;
    s.minutesToWeeklyClose = (daysToFri * 86400 + 17 * 3600 - sod) / 60;
    return s;
}

/** No candle for a long while = the market is closed (stocks; also a feed that stopped). */
inline bool staleMarket(uint32_t newestBarT, uint32_t tfSec, uint32_t now) {
    return now && newestBarT && now > newestBarT + tfSec + 45 * 60;
}

constexpr int kPreCloseMinutes = 60;  // no wake in the last hour before the weekend (thin market)

// ---------------------------------------------------------------- settings

struct Config {
    int hourlyBudget = 12;    // wakes an hour, per symbol (the app: 40, with 7 API keys behind it)
    int dailyBudget = 200;    // wakes a day, all symbols (the app: 3000)
    int cooldownBars = 3;     // the same factor / timeframe / direction again only after this many of its bars
    int checkMinutes = 1;     // how often the charts are read (every minute, like the app)
    uint64_t disabled = 0;    // bit per Factor the user turned off
    // T192: the Gemini Live model judges (no requests-a-minute / a-day quota, tokens a minute only): the hourly and
    // daily budgets above then do not apply. false = the text model (generateContent), with the budgets.
    bool liveJudge = true;
    anticmoney::Account acct;  // T225: the results in USD too (balance, spread, lot, leverage)
};

inline Config clampConfig(Config c) {
    c.hourlyBudget = std::min(60, std::max(1, c.hourlyBudget));
    c.dailyBudget = std::min(1000, std::max(1, c.dailyBudget));
    c.cooldownBars = std::min(50, std::max(0, c.cooldownBars));
    c.checkMinutes = std::min(30, std::max(1, c.checkMinutes));
    c.disabled &= kAllFactors;
    c.acct = anticmoney::clampAccount(c.acct);
    return c;
}

/** "RSI_50_CROSS, bos" -> bits; false + `unknown` when a name is not a factor (nothing is guessed). */
inline bool parseFactorList(const char* list, uint64_t& bits, std::string& unknown) {
    bits = 0;
    unknown.clear();
    std::string cur;
    for (const char* p = list ? list : "";; p++) {
        if (*p && *p != ',' && *p != ' ' && *p != ';') {
            cur += *p;
            continue;
        }
        if (!cur.empty()) {
            const int f = findFactor(cur.c_str());
            if (f < 0) unknown += (unknown.empty() ? "" : ", ") + cur;
            else bits |= 1ull << f;
            cur.clear();
        }
        if (!*p) break;
    }
    return unknown.empty();
}

// ---------------------------------------------------------------- what the factors led to

constexpr int kForwardBars = 12;      // a factor is measured this many bars of its timeframe later, in ATR
constexpr int kMinSamples = 20;       // before the AI is told the number can be trusted
constexpr int kDemoteSamples = 40;    // before a factor x timeframe is demoted / promoted
constexpr double kPromoteAvgR = 0.2, kPromoteWin = 0.55;

struct Stat {
    uint16_t n = 0, wins = 0;
    float sumR = 0;
    double avg() const { return n ? sumR / n : 0; }
    double winRate() const { return n ? (double)wins / n : 0; }
};

struct Learn {
    Stat s[kFactorCount][kTfCount];
    void add(int f, int tf, double r) {
        Stat& x = s[f][tf];
        if (x.n == 0xFFFF) x.n /= 2, x.wins /= 2, x.sumR /= 2;  // (keeps learning: the old half fades)
        x.n++;
        x.sumR += (float)r;
        if (r > 0) x.wins++;
    }
};

enum class TfVerdict : uint8_t { Wake, Promoted, Demoted, Record };

inline bool isDemoted(const Learn& l, int f, int tf) {
    const Stat& x = l.s[f][tf];
    return x.n >= kDemoteSamples && x.avg() <= 0;
}
inline bool isPromoted(const Learn& l, int f, int tf) {
    const Stat& x = l.s[f][tf];
    return x.n >= kDemoteSamples && x.avg() >= kPromoteAvgR && x.winRate() >= kPromoteWin;
}
/** Demoted by its results first; else its own timeframes wake; a timeframe outside them only once it proved good. */
inline TfVerdict tfVerdict(const Learn& l, int f, int tf, int jobTf) {
    if (isDemoted(l, f, tf)) return TfVerdict::Demoted;
    if (isDefaultWakeTf(f, tf, jobTf)) return TfVerdict::Wake;
    if (isPromoted(l, f, tf)) return TfVerdict::Promoted;
    return TfVerdict::Record;
}
inline bool wakes(TfVerdict v) { return v == TfVerdict::Wake || v == TfVerdict::Promoted; }

/** "n=42 เฉลี่ย +0.31 ATR ไปตามทิศ 58%" / "ยังไม่มีสถิติ" - shown to the AI beside each event. */
inline std::string describeStat(const Learn& l, int f, int tf) {
    const Stat& x = l.s[f][tf];
    if (!x.n) return "ยังไม่มีสถิติ";
    char b[160];  // ~100 B with " (ตัวอย่างน้อย)" (Thai = 3 B a character): 96 cut it mid-character
    snprintf(b, sizeof(b), "n=%u เฉลี่ย %+.2f ATR ไปตามทิศ %.0f%%%s", (unsigned)x.n, x.avg(), x.winRate() * 100,
             x.n < kMinSamples ? " (ตัวอย่างน้อย)" : "");
    return b;
}

/** A directional event waiting for its 12 bars. */
struct Pending {
    uint8_t factor = 0, tf = 0;
    int8_t dir = 0;
    uint32_t t = 0;      // the bar it happened on
    double px = 0, atr = 0;
    uint32_t symHash = 0;
};

/**
 * T192: a pending event kept for its 12 bars. A full list drops the oldest of the timeframe that fills it most: with M1
 * read every minute its events would otherwise push out an H1 event that needs 12 hours to be measured (seen on the
 * board: after 4 hours the list held M1 / M5 / M15 only).
 */
inline void addPending(std::vector<Pending>& pend, const Pending& p, size_t max) {
    if (max && pend.size() >= max) {
        int count[kTfCount] = {};
        for (const Pending& x : pend) count[x.tf < kTfCount ? x.tf : 0]++;
        int most = 0;
        for (int tf = 1; tf < kTfCount; tf++) {
            if (count[tf] > count[most]) most = tf;
        }
        for (size_t i = 0; i < pend.size(); i++) {
            if (pend[i].tf == most) {
                pend.erase(pend.begin() + i);
                break;
            }
        }
    }
    pend.push_back(p);
}

inline uint32_t symHash(const char* s) {
    uint32_t h = 2166136261u;
    for (; s && *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

/**
 * The pending events of this symbol on timeframe `tf` whose 12 bars are in `closed`: added to the statistics and
 * removed. Ones too old for the bars at hand are dropped unmeasured. Returns how many were measured.
 */
inline int resolvePending(std::vector<Pending>& pend, Learn& learn, uint32_t hash, int tf, const mkt::Bars& closed) {
    int done = 0;
    if (closed.empty()) return 0;
    for (size_t i = 0; i < pend.size();) {
        const Pending& p = pend[i];
        if (p.symHash != hash || p.tf != tf) {
            i++;
            continue;
        }
        if (p.t < closed.front().t) {  // before the window: cannot be measured any more
            pend.erase(pend.begin() + i);
            continue;
        }
        size_t at = 0;
        while (at < closed.size() && closed[at].t <= p.t) at++;  // the first bar after the event's bar
        if (at + kForwardBars > closed.size()) {
            i++;
            continue;
        }
        learn.add(p.factor, p.tf, p.dir * (closed[at + kForwardBars - 1].c - p.px) / p.atr);
        pend.erase(pend.begin() + i);
        done++;
    }
    return done;
}

// ---------------------------------------------------------------- the governor

struct Fired {
    uint8_t factor = 0, tf = 0;
    int8_t dir = 0;
    uint32_t barT = 0;
};
struct Deferred {
    Hit hit;
    uint32_t at = 0;
};

/** One watched symbol's wake state. */
struct JobState {
    std::vector<Fired> fired;
    std::vector<Deferred> deferred;
    std::vector<uint32_t> wakes;        // of the last hour
    std::vector<uint32_t> activeStates; // factor << 16 | tf << 8 | (dir + 1): a state is learned from when it starts
    uint32_t lastWake = 0;
};
struct Usage {
    uint32_t day = 0;  // UTC day number
    int count = 0;
};

constexpr uint32_t kCarrySec = 600;   // an event that could not wake is shown at the next wake, up to this old
constexpr uint32_t kMinGapSec = 45;   // 45 s allows consecutive :03 minute ticks even if the previous scan took ~10 s
constexpr uint32_t kLiveGapSec = 20;  // T192, the Live judge: a symbol's wakes this far apart (3 a minute at most)
constexpr uint32_t kLiveTokensPerMin = 50000;  // of the model's 65,000 a minute: more than this and the wake waits
constexpr uint32_t kTickOffsetMs = 3000;   // 3 s after the minute boundary so the just-closed candle is settled
constexpr uint32_t kMinTickWaitMs = 1500;  // never double-fire within the same boundary

/** Milliseconds until the next wall-clock `checkMinutes` boundary + 3 s + `extraMs` (T190: a board's own 0-4 s, so the boards
 *  and the phone on one hotspot do not all connect to TradingView in the same second); the raw interval if `nowMs == 0`. */
inline uint32_t nextTickDelayMs(uint64_t nowMs, int checkMinutes, uint32_t extraMs = 0) {
    const uint64_t periodMs = (uint64_t)std::max(1, checkMinutes) * 60000ULL;
    if (nowMs < 1700000000000ULL) return (uint32_t)periodMs;
    const uint64_t offset = (uint64_t)kTickOffsetMs + extraMs;
    const uint64_t rem = (nowMs >= offset) ? ((nowMs - offset) % periodMs) : 0ULL;
    uint64_t waitMs = periodMs - rem;
    if (waitMs < kMinTickWaitMs) waitMs += periodMs;
    return (uint32_t)waitMs;
}

inline uint32_t stateKey(const Hit& h) { return (uint32_t)h.factor << 16 | (uint32_t)h.tf << 8 | (uint32_t)(h.dir + 1); }

/**
 * The events past their cooldown (per factor x timeframe x direction, counted in bars of the timeframe it happened
 * on). `barT`: each timeframe's last closed bar. `commit` false = only look (a scan asked for by hand must not use up
 * the background watch's wake).
 */
inline std::vector<Hit> freshEvents(JobState& js, const std::vector<Hit>& events, const uint32_t barT[kTfCount], int cooldownBars,
                                    bool commit) {
    std::vector<Hit> out;
    for (const Hit& e : events) {
        const uint32_t ts = barT[e.tf];
        Fired* prev = nullptr;
        for (Fired& f : js.fired) {
            if (f.factor == e.factor && f.tf == e.tf && f.dir == e.dir) prev = &f;
        }
        const bool ok = !prev || (ts > prev->barT && ts - prev->barT > (uint32_t)cooldownBars * tfSeconds(e.tf));
        if (!ok) continue;
        out.push_back(e);
        if (!commit) continue;
        if (prev) prev->barT = ts;
        else js.fired.push_back({e.factor, e.tf, e.dir, ts});
    }
    return out;
}

/** Entries past their cooldown are forgotten (the list is saved with the job). */
inline void pruneFired(JobState& js, uint32_t now, int cooldownBars) {
    js.fired.erase(std::remove_if(js.fired.begin(), js.fired.end(),
                                  [&](const Fired& f) { return now > f.barT + (uint32_t)(cooldownBars + 2) * tfSeconds(f.tf); }),
                   js.fired.end());
}

inline void defer(JobState& js, const std::vector<Hit>& events, uint32_t now) {
    js.deferred.erase(std::remove_if(js.deferred.begin(), js.deferred.end(), [&](const Deferred& d) { return now - d.at > kCarrySec; }),
                      js.deferred.end());
    for (const Hit& e : events) {
        bool have = false;
        for (const Deferred& d : js.deferred) have = have || (d.hit.factor == e.factor && d.hit.tf == e.tf && d.hit.dir == e.dir);
        if (!have && js.deferred.size() < 12) js.deferred.push_back({e, now});
    }
}
inline bool hasDeferred(const JobState& js, uint32_t now) {
    for (const Deferred& d : js.deferred) {
        if (now - d.at <= kCarrySec) return true;
    }
    return false;
}
inline std::vector<Deferred> takeDeferred(JobState& js, uint32_t now) {
    std::vector<Deferred> out;
    for (const Deferred& d : js.deferred) {
        if (now - d.at <= kCarrySec) out.push_back(d);
    }
    js.deferred.clear();
    return out;
}

struct Decision {
    bool allowed = true;
    std::string reason;
};

inline Decision decide(JobState& js, Usage& u, const Config& cfg, uint32_t now) {
    Decision d;
    char b[96];
    const uint32_t gap = cfg.liveJudge ? kLiveGapSec : kMinGapSec;
    if (js.lastWake && now - js.lastWake < gap) {
        snprintf(b, sizeof(b), "เพิ่งปลุกไปเมื่อ %u วิ (เว้น %u วิ)", (unsigned)(now - js.lastWake), (unsigned)gap);
        return {false, b};
    }
    js.wakes.erase(std::remove_if(js.wakes.begin(), js.wakes.end(), [&](uint32_t t) { return now - t > 3600; }), js.wakes.end());
    if (cfg.liveJudge) return d;  // no request budget (the caller watches the tokens of the last minute)
    if (u.day != now / 86400) u.day = now / 86400, u.count = 0;
    if (u.count >= cfg.dailyBudget) {
        snprintf(b, sizeof(b), "ครบงบรายวัน %d ครั้ง", cfg.dailyBudget);
        return {false, b};
    }
    js.wakes.erase(std::remove_if(js.wakes.begin(), js.wakes.end(), [&](uint32_t t) { return now - t > 3600; }), js.wakes.end());
    if ((int)js.wakes.size() >= cfg.hourlyBudget) {
        snprintf(b, sizeof(b), "ครบงบ %d ครั้ง/ชม. ของสินทรัพย์นี้", cfg.hourlyBudget);
        return {false, b};
    }
    return d;
}

inline void registerWake(JobState& js, Usage& u, uint32_t now) {
    if (u.day != now / 86400) u.day = now / 86400, u.count = 0;
    u.count++;
    js.lastWake = now;
    js.wakes.push_back(now);
}

// ---------------------------------------------------------------- the AI's answer

constexpr double kMinRr = 1.0;     // below this the user is not told
constexpr double kMinSlAtr = 1.0;  // the stop at least this many ATR (of the job's timeframe) from the price

struct Verdict {
    bool notify = false;
    int bias = 0;            // +1 BUY, -1 SELL, 0 NEUTRAL
    double sl = 0, tp = 0;   // 0 = none
    int confidence = -1;     // -1 = not given
    std::string reason, summary;
    /** Reward : risk from the price now; 0 = no direction / a level missing. */
    double rr(double price) const {
        if (!(price > 0) || !bias || !(sl > 0) || !(tp > 0)) return 0;
        const double risk = fabs(price - sl);
        return risk > 0 ? fabs(tp - price) / risk : 0;
    }
};

inline const char* kSystemPrompt =
    "คุณคือนักวิเคราะห์เทคนิค ตอบเป็นภาษาไทย วิเคราะห์จากข้อมูลที่ระบบคำนวณให้เท่านั้น "
    "ห้ามแต่งตัวเลข ราคา ข่าว หรืออินดิเคเตอร์ที่ไม่มีในข้อมูล ห้ามรับประกันผลกำไร "
    "ตอบตามรูปแบบที่กำหนดเป๊ะๆ เป็นข้อความธรรมดา ไม่ใช้ markdown ไม่ใส่คำอธิบายนอกรูปแบบ";

/** The seven lines "DECISION: ... SUMMARY_TH: ..." (also squeezed into one line, with ** around the names). */
inline bool parseVerdict(const char* raw, Verdict& v) {
    static const char* const kNames[] = {"DECISION", "BIAS", "LEVEL_SL", "LEVEL_TP", "CONFIDENCE", "REASON_TH", "SUMMARY_TH"};
    std::string text;
    for (const char* p = raw ? raw : ""; *p; p++) {
        if (p[0] == '*' && p[1] == '*') p++;
        else text += *p;
    }
    std::string up = text;
    for (char& ch : up) ch = (char)toupper((unsigned char)ch);
    // where each field name stands (name, then spaces, then ':')
    auto nameAt = [&](size_t from, int which, size_t& valueStart) -> size_t {
        const size_t len = strlen(kNames[which]);
        for (size_t at = up.find(kNames[which], from); at != std::string::npos; at = up.find(kNames[which], at + 1)) {
            size_t q = at + len;
            while (q < up.size() && (up[q] == ' ' || up[q] == '\t')) q++;
            if (q < up.size() && up[q] == ':') {
                valueStart = q + 1;
                return at;
            }
        }
        return std::string::npos;
    };
    auto field = [&](int which, std::string& out) -> bool {
        size_t vs = 0;
        if (nameAt(0, which, vs) == std::string::npos) return false;
        size_t end = text.size();
        for (int k = 0; k < 7; k++) {
            size_t dummy = 0;
            const size_t at = nameAt(vs, k, dummy);
            if (at != std::string::npos && at < end) end = at;
        }
        out = text.substr(vs, end - vs);
        const char* ws = " \t\r\n";
        const size_t a = out.find_first_not_of(ws);
        if (a == std::string::npos) return false;
        size_t z = out.find_last_not_of(" \t\r\n.");
        out = z == std::string::npos || z < a ? "" : out.substr(a, z - a + 1);
        return !out.empty();
    };
    auto upper = [](std::string s) {
        for (char& ch : s) ch = (char)toupper((unsigned char)ch);
        return s;
    };
    std::string f;
    if (!field(0, f)) return false;
    f = upper(f);
    if (f.rfind("NOTIFY", 0) == 0 || f.rfind("APPROVE", 0) == 0) v.notify = true;
    else if (f.rfind("SKIP", 0) == 0 || f.rfind("VETO", 0) == 0) v.notify = false;
    else return false;
    v.bias = 0;
    if (field(1, f)) {
        f = upper(f);
        v.bias = f.rfind("BUY", 0) == 0 ? 1 : (f.rfind("SELL", 0) == 0 ? -1 : 0);
    }
    auto number = [&](int which) -> double {
        std::string s;
        if (!field(which, s)) return 0;
        std::string d;
        for (char ch : s) {
            if (ch == ',') continue;
            if ((ch >= '0' && ch <= '9') || (ch == '.' && !d.empty())) d += ch;
            else if (!d.empty()) break;
        }
        const double x = d.empty() ? 0 : atof(d.c_str());
        return x > 0 ? x : 0;
    };
    v.sl = number(2);
    v.tp = number(3);
    v.confidence = -1;
    if (field(4, f)) {
        std::string d;
        for (char ch : f) {
            if (ch >= '0' && ch <= '9') d += ch;
            else if (!d.empty()) break;
        }
        if (!d.empty()) v.confidence = std::min(100, atoi(d.substr(0, 3).c_str()));
    }
    v.reason.clear();
    field(5, v.reason);
    if (!field(6, v.summary)) v.summary = v.reason;
    return true;
}

/** Levels on the wrong side of the price, or more than 20 % away (a slipped decimal), are dropped - not repaired. */
inline void sanitize(Verdict& v, double price) {
    if (!(price > 0)) return;
    auto sane = [&](double x) { return x > 0 && fabs(x - price) / price <= 0.20 ? x : 0; };
    v.sl = sane(v.sl);
    v.tp = sane(v.tp);
    if (v.bias > 0) {
        if (v.sl >= price) v.sl = 0;
        if (v.tp && v.tp <= price) v.tp = 0;
    } else if (v.bias < 0) {
        if (v.sl && v.sl <= price) v.sl = 0;
        if (v.tp >= price) v.tp = 0;
    }
}

/** The rule "the stop at least 1 ATR away": a tighter one is widened to 1 ATR and the reward : risk counted again
 *  with the same target - still >= 1:1 = told with the new stop, else SKIP. */
inline void enforceStopDistance(Verdict& v, double price, double atr) {
    if (!v.notify || !(price > 0) || !(atr > 0) || !v.bias || !(v.sl > 0)) return;
    const double minDist = kMinSlAtr * atr, dist = fabs(price - v.sl);
    if (dist >= minDist) return;
    const double widened = price - v.bias * minDist;
    char b[240];
    if (v.tp > 0 && fabs(v.tp - price) / minDist < kMinRr) {
        snprintf(b, sizeof(b), "ระบบไม่แจ้ง: SL %s ห่างราคาแค่ %.1f ATR — ขยายเป็น 1 ATR (%s) แล้ว RR เหลือ 1:%.2f ต่ำกว่า 1:1 — ", px(v.sl).c_str(),
                 dist / atr, px(widened).c_str(), fabs(v.tp - price) / minDist);
        v.notify = false;
        v.reason = b + v.reason;
        return;
    }
    snprintf(b, sizeof(b), " (ระบบปรับ SL จาก %s เป็น %s ให้ห่างราคาอย่างน้อย 1 ATR)", px(v.sl).c_str(), px(widened).c_str());
    v.sl = widened;
    v.reason += b;
    v.summary += b;
}

/** The rule "never against H4 / H1 / M15 lined up": such a NOTIFY becomes a SKIP (the side the AI named is kept,
 *  so its outcome can still be measured). `align`: htfAlignment(). */
inline void enforceTrend(Verdict& v, int align) {
    if (!v.notify || !align || !v.bias || v.bias == align) return;
    v.notify = false;
    v.reason = std::string("ระบบไม่แจ้ง: AI เสนอ ") + dirWord(v.bias) + " สวนเทรนด์ H4/H1/M15 ที่เรียงเป็น" + trendTh(align) + " — " + v.reason;
}

/** A NOTIFY with a side needs both levels and reward : risk >= 1:1 (the prompt's rule, checked again). */
inline void enforceRr(Verdict& v, double price) {
    if (!v.notify || !v.bias) return;
    if (!(v.sl > 0) || !(v.tp > 0)) {
        v.notify = false;
        v.reason = "ระบบไม่แจ้ง: ไม่มีระดับ SL/TP ที่ใช้ได้ — " + v.reason;
    } else if (v.rr(price) < kMinRr) {
        char b[96];
        snprintf(b, sizeof(b), "ระบบไม่แจ้ง: RR 1:%.2f ต่ำกว่า 1:1 — ", v.rr(price));
        v.notify = false;
        v.reason = b + v.reason;
    }
}

/** Everything the system checks on the AI's answer, in the app's order. */
inline void applyRules(Verdict& v, double price, double atr, int align) {
    sanitize(v, price);
    enforceStopDistance(v, price, atr);
    enforceRr(v, price);
    enforceTrend(v, align);
}

// ---------------------------------------------------------------- how each view turned out

constexpr int kMaxTrackBars = 48;  // a view with a stop and a target is followed this many bars of its timeframe

enum class ViewStatus : uint8_t { Open, Tp, Sl, Expired, Closed };

struct View {
    uint32_t t = 0;
    std::string sym, name;
    uint8_t tf = M15;
    bool notify = false;
    int8_t bias = 0;
    int confidence = -1;
    double px = 0, atr = 0, sl = 0, tp = 0;
    ViewStatus status = ViewStatus::Open;
    double r = 0;       // TP / SL / Expired: the result in risk units
    double move = 0;    // in ATR: toward the side (a side), either way (neutral)
    int bars = 0;
    std::string reason;
    bool tradable() const { return notify && bias && sl > 0 && tp > 0 && fabs(px - sl) > 0; }
    double risk() const { return fabs(px - sl); }
    double plannedRr() const { return tradable() ? fabs(tp - px) / risk() : 0; }
};

/**
 * T192: the same trade told again becomes a SKIP - a view the user was told about is still open, the same side, its SL
 * and TP within a quarter of an ATR of the new ones (seen on the board: the same SELL with the same SL / TP 3 and 16
 * minutes apart, each spoken and shown). Other levels on the same side are a new idea and are told.
 */
inline void enforceNoRepeat(Verdict& v, const std::vector<View>& views, const std::string& sym, double atr) {
    if (!v.notify || !v.bias || !(atr > 0)) return;
    for (const View& o : views) {
        if (o.status != ViewStatus::Open || !o.tradable() || o.sym != sym || o.bias != v.bias) continue;
        if (fabs(o.sl - v.sl) > 0.25 * atr || fabs(o.tp - v.tp) > 0.25 * atr) continue;
        v.notify = false;
        v.reason = std::string("ระบบไม่แจ้งซ้ำ: คาดการณ์ ") + dirWord(v.bias) + " ที่ SL/TP เดิมยังเปิดอยู่ — " + v.reason;
        return;
    }
}

/**
 * One view on the candles after it; false = not finished yet. The path: `fine` bars (M5) from the view to the next
 * bar of its timeframe, then the timeframe's closed bars opened after it. One bar through both levels = the stop.
 */
inline bool evaluateView(View& v, const mkt::Bars& closed, uint32_t tfSec, const mkt::Bars& fine) {
    if (!(v.atr > 0) || v.status != ViewStatus::Open) return false;
    struct Step {
        const mkt::Bar* b;
        int no;
    };
    std::vector<Step> path;
    size_t first = 0;
    while (first < closed.size() && closed[first].t < v.t) first++;
    const uint32_t nextOpen = first < closed.size() ? closed[first].t : 0xFFFFFFFFu;
    size_t partial = 0;
    if (!fine.empty() && fine.front().t <= v.t) {
        for (const mkt::Bar& x : fine) {
            if (x.t >= v.t && x.t < nextOpen) path.push_back({&x, 1}), partial++;
        }
    } else {
        for (const mkt::Bar& x : closed) {
            if (x.t < v.t && x.t + tfSec > v.t) path.push_back({&x, 1}), partial++;
        }
    }
    const int full = (int)(closed.size() - first);
    for (int i = 0; i < full; i++) path.push_back({&closed[first + i], i + 1});
    if (path.empty()) return false;

    if (v.tradable()) {
        for (const Step& s : path) {
            if (s.no > kMaxTrackBars) break;
            const bool hitSl = v.bias > 0 ? s.b->l <= v.sl : s.b->h >= v.sl;
            const bool hitTp = v.bias > 0 ? s.b->h >= v.tp : s.b->l <= v.tp;
            if (hitSl) {
                v.status = ViewStatus::Sl, v.r = -1, v.move = -v.risk() / v.atr, v.bars = s.no;
                return true;
            }
            if (hitTp) {
                v.status = ViewStatus::Tp, v.r = v.plannedRr(), v.move = fabs(v.tp - v.px) / v.atr, v.bars = s.no;
                return true;
            }
        }
        if (full < kMaxTrackBars) return false;
        const double move = v.bias * (closed[first + kMaxTrackBars - 1].c - v.px);
        v.status = ViewStatus::Expired, v.r = move / v.risk(), v.move = move / v.atr, v.bars = kMaxTrackBars;
        return true;
    }
    if (full < kForwardBars) return false;
    const double last = closed[first + kForwardBars - 1].c;
    v.status = ViewStatus::Closed;
    v.bars = kForwardBars;
    v.move = v.bias ? v.bias * (last - v.px) / v.atr : fabs(last - v.px) / v.atr;
    return true;
}

inline const char* tfLabelOf(const View& v) { return tfLabel(v.tf); }

/** "HH:MM" today, "dd/MM HH:MM" another day (local time = UTC + utcOffset). */
inline std::string clock(uint32_t t, uint32_t now, int32_t utcOffset) {
    const uint32_t lt = t + utcOffset, ln = now + utcOffset;
    char b[24];
    if (lt / 86400 == ln / 86400) {
        snprintf(b, sizeof(b), "%02u:%02u", (unsigned)(lt % 86400 / 3600), (unsigned)(lt % 3600 / 60));
    } else {
        const time_t tt = (time_t)lt;
        struct tm g {};
#if defined(_WIN32)
        gmtime_s(&g, &tt);
#else
        gmtime_r(&tt, &g);
#endif
        snprintf(b, sizeof(b), "%02d/%02d %02d:%02d", g.tm_mday, g.tm_mon + 1, g.tm_hour, g.tm_min);
    }
    return b;
}

/** One line a view: its result, or where it stands now (the prompt's "what you said before"). */
inline std::string describeView(const View& v, double price, uint32_t now) {
    char b[400];
    const uint32_t ago = now > v.t ? (now - v.t) / 60 : 0;
    std::string s = "• ";
    snprintf(b, sizeof(b), ago < 90 ? "%u นาทีที่แล้ว" : "%u ชม.ที่แล้ว", (unsigned)(ago < 90 ? ago : ago / 60));
    s += b;
    snprintf(b, sizeof(b), " [%s] %s %s", tfLabel(v.tf), v.notify ? "NOTIFY" : "SKIP", dirWord(v.bias));
    s += b;
    if (v.confidence >= 0) s += " " + std::to_string(v.confidence) + "%";
    s += " @" + px(v.px);
    if (v.tradable()) {
        snprintf(b, sizeof(b), " · SL %s · TP %s (RR 1:%.2f)", px(v.sl).c_str(), px(v.tp).c_str(), v.plannedRr());
        s += b;
    }
    s += " → ";
    switch (v.status) {
        case ViewStatus::Tp: snprintf(b, sizeof(b), "ชน TP แล้ว (+%.2fR ใน %d แท่ง)", v.r, v.bars); break;
        case ViewStatus::Sl: snprintf(b, sizeof(b), "ชน SL แล้ว (-1R ใน %d แท่ง)", v.bars); break;
        case ViewStatus::Expired: snprintf(b, sizeof(b), "หมดเวลาติดตาม ผล %+.2fR", v.r); break;
        case ViewStatus::Closed:
            snprintf(b, sizeof(b), v.bias ? "ครบ %d แท่ง ราคาไปตามทิศ %+.1f ATR" : "ครบ %d แท่ง ราคาเคลื่อน %.1f ATR", v.bars, v.move);
            break;
        default:
            if (!(price > 0)) snprintf(b, sizeof(b), "ยังติดตามอยู่");
            else if (v.tradable()) {
                const double r = v.bias * (price - v.px) / v.risk();
                snprintf(b, sizeof(b), "ยังเปิดอยู่ ตอนนี้ %s = %+.2fR %s", px(price).c_str(), r, r >= 0 ? "ไปตามทิศ" : "สวนทิศ");
            } else if (v.bias) snprintf(b, sizeof(b), "ตอนนี้ %s = %+.1f ATR ตามทิศ", px(price).c_str(), v.bias * (price - v.px) / v.atr);
            else snprintf(b, sizeof(b), "ตั้งแต่นั้นราคาเคลื่อน %+.1f ATR", (price - v.px) / v.atr);
    }
    s += b;
    if (!v.notify && !v.reason.empty()) s += " — เหตุผลตอนนั้น: " + clip(v.reason, 180);
    return s;
}

// ---------------------------------------------------------------- T217: the AI's own record (the app's trackRecord)

/** Told views with a stop and a target that finished (TP / SL / out of time), one side. */
struct TrackCount {
    int n = 0, tp = 0, sl = 0;
    double r = 0;
};
struct Track {
    TrackCount buy, sell;
    int n() const { return buy.n + sell.n; }
};

inline bool finishedTrade(const View& v) {
    return v.tradable() && (v.status == ViewStatus::Tp || v.status == ViewStatus::Sl || v.status == ViewStatus::Expired);
}

inline void trackAdd(Track& t, const View& v) {
    if (!finishedTrade(v)) return;
    TrackCount& c = v.bias > 0 ? t.buy : t.sell;
    c.n++;
    if (v.status == ViewStatus::Tp) c.tp++;
    if (v.status == ViewStatus::Sl) c.sl++;
    c.r += v.r;
}

/** "ทั้งหมด 12 ครั้ง: ชน TP 4 · ชน SL 7 · หมดเวลา 1 · รวม -2.10R | SELL 12 ครั้ง: ..." - by side, as the app: the
 *  mistakes tend to lean one way (SELLs against a rise hitting their stops one after another). */
inline std::string trackText(const Track& t) {
    auto line = [](const char* label, const TrackCount& c) {
        char b[160];
        snprintf(b, sizeof(b), "%s %d ครั้ง: ชน TP %d · ชน SL %d · หมดเวลา %d · รวม %+.2fR", label, c.n, c.tp, c.sl, c.n - c.tp - c.sl, c.r);
        return std::string(b);
    };
    TrackCount all;
    all.n = t.buy.n + t.sell.n, all.tp = t.buy.tp + t.sell.tp, all.sl = t.buy.sl + t.sell.sl, all.r = t.buy.r + t.sell.r;
    std::string s = line("ทั้งหมด", all);
    if (t.buy.n) s += " | " + line("BUY", t.buy);
    if (t.sell.n) s += " | " + line("SELL", t.sell);
    return s;
}

// ---------------------------------------------------------------- T225: the record by day in USD (antic_track.json)

/** One row of antic_track.json: a UTC day on one symbol. `moved` of the trades also carry their price move (the sum
 *  of R x the distance to the SL, in price units) and entry - what turns into USD with any account; rows counted
 *  before T225 whose views were already gone have fewer. */
struct TrackDay {
    uint32_t day = 0;  // UTC day (epoch / 86400)
    std::string sym;
    TrackCount buy, sell;
    double move = 0;   // price units, both sides
    int moved = 0;
    double pxSum = 0;  // entries of the `moved` trades
};

/** The price move of a finished trade (R x |entry - SL|): the same for any lot. */
inline double tradeMove(const View& v) { return v.r * v.risk(); }

inline void trackDayAdd(TrackDay& d, const View& v) {
    if (!finishedTrade(v)) return;
    TrackCount& c = v.bias > 0 ? d.buy : d.sell;
    c.n++;
    if (v.status == ViewStatus::Tp) c.tp++;
    if (v.status == ViewStatus::Sl) c.sl++;
    c.r += v.r;
    d.move += tradeMove(v), d.moved++, d.pxSum += v.px;
}

/** The USD of a row's `moved` trades with the account now (each pays the spread once); false = not counted. */
inline bool trackDayUsd(const TrackDay& d, const anticmoney::Account& a, double& usd) {
    const anticmoney::Spec sp = anticmoney::specOf(d.sym.c_str());
    usd = 0;
    if (!sp.ok || !d.moved) return false;
    const double px = d.pxSum / d.moved;
    usd = d.move * anticmoney::usdPerUnit(sp, a, px) - d.moved * anticmoney::spreadUsd(sp, a, px);
    return true;
}

/**
 * The prompt's record lines: the last 24 hours from the kept views - with the stops just hit one after another, the
 * board's S3 sold again within an hour of a stop and won 29% of those (2026-11-17) - then 30 days (`month`, kept by
 * day in antic_track.json since the views file holds about a day). "" = nothing finished yet.
 */
inline std::string recordLines(const std::vector<View>& views, const std::string& sym, uint32_t now, const Track& month) {
    Track day;
    std::vector<const View*> done;
    for (const View& v : views) {
        if (v.sym != sym || !finishedTrade(v) || v.t + 86400u < now) continue;
        trackAdd(day, v);
        done.push_back(&v);
    }
    std::string s;
    char b[320];  // (Thai: 3 bytes a character)
    if (day.n()) {
        s = "สถิติมุมมองที่ติดตามจบแล้ว (มี SL/TP) 24 ชม.ล่าสุด — " + trackText(day);
        std::stable_sort(done.begin(), done.end(), [](const View* a, const View* z) { return a->t > z->t; });
        int run = 0, buys = 0;
        for (const View* v : done) {
            if (v->status != ViewStatus::Sl) break;
            run++;
            buys += v->bias > 0;
        }
        if (run) {
            const View& last = *done.front();
            const uint32_t ago = now > last.t ? (now - last.t) / 60 : 0;
            const char* sides = buys == run ? "BUY" : (buys == 0 ? "SELL" : "ทั้งสองทิศ");
            char when[48];
            snprintf(when, sizeof(when), ago < 90 ? "%u นาที" : "%u ชม.", (unsigned)(ago < 90 ? ago : ago / 60));
            if (run >= 2) {
                snprintf(b, sizeof(b), " · %d ครั้งล่าสุดชน SL ติดกัน (%s, ครั้งล่าสุด %s @%s ที่ให้เมื่อ %sที่แล้ว)", run, sides, dirWord(last.bias),
                         px(last.px).c_str(), when);
            } else {
                snprintf(b, sizeof(b), " · ครั้งล่าสุดชน SL (%s @%s ที่ให้เมื่อ %sที่แล้ว)", dirWord(last.bias), px(last.px).c_str(), when);
            }
            s += b;
        }
        s += "\n";
    }
    if (month.n()) s += "สถิติมุมมองที่ติดตามจบแล้ว (มี SL/TP) 30 วัน — " + trackText(month) + "\n";
    return s;
}

// ---------------------------------------------------------------- the prompt

struct PromptInput {
    std::string name, symbol;   // "Gold Spot / U.S. Dollar", "OANDA:XAUUSD"
    int jobTf = M15;
    double price = 0, atr = 0;
    std::string timeLine;       // "Wed 2026-11-11 08:15 UTC · session LONDON"
    std::string events;         // one "• [M15] ... " line each
    int eventCount = 0;
    std::string states, prevViews, digest, trends;
    std::string record;         // T217: recordLines() - its own results, 24 hours and 30 days
    std::string daily;          // T217: dayLine() - today's range, PDH / PDL / PWH / PWL
    std::string live;           // T192: the bars still forming, from the live price ("" = no stream)
    bool viaFunction = false;   // T192: answered by calling submit_view (the Live model), not in seven lines
    int align = 0;
};

inline const char* sessionOf(int hourUtc) {
    return hourUtc <= 6 ? "ASIA" : (hourUtc <= 11 ? "LONDON" : (hourUtc <= 20 ? "NY" : "OFF"));
}

inline std::string timeLine(uint32_t now) {
    static const char* const kDay[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    const time_t t = (time_t)now;
    struct tm g {};
#if defined(_WIN32)
    gmtime_s(&g, &t);
#else
    gmtime_r(&t, &g);
#endif
    char b[80];
    snprintf(b, sizeof(b), "%s %04d-%02d-%02d %02d:%02d UTC · session %s", kDay[g.tm_wday % 7], g.tm_year + 1900, g.tm_mon + 1, g.tm_mday,
             g.tm_hour, g.tm_min, sessionOf(g.tm_hour));
    return b;
}

/** What the AI sees when it is woken: what happened, the four timeframes, its own past views - no ready-made entry,
 *  stop or target (the app's WakePrompt.build). */
inline std::string buildPrompt(const PromptInput& in) {
    std::string s;
    char b[420];
    s += "บทบาท: คุณคือนักวิเคราะห์เทคนิค — ระบบเฝ้าระวังเพิ่งปลุกคุณเพราะตรวจพบเหตุการณ์บนกราฟ\n"
         "คุณมองไม่เห็นกราฟ ข้อมูลด้านล่างคือสิ่งที่ระบบคำนวณจากแท่งเทียนจริงให้แล้ว\n"
         "หน้าที่ของคุณ: ดูภาพรวมทุกไทม์เฟรม แล้วตัดสินเองว่ามีอะไรน่าสนใจพอจะแจ้งผู้ใช้หรือไม่\n\n== สินทรัพย์ ==\n";
    snprintf(b, sizeof(b), "%s (%s) · TF หลัก %s · ราคาปัจจุบัน %s\n", in.name.c_str(), in.symbol.c_str(), tfLabel(in.jobTf), px(in.price).c_str());
    s += b;
    if (!in.timeLine.empty()) s += "เวลา: " + in.timeLine + "\n";
    snprintf(b, sizeof(b), "\n== เหตุการณ์ที่ปลุกคุณ (%d รายการ) ==\n", in.eventCount);
    s += b;
    s += in.events.empty() ? "-\n" : in.events;
    if (!in.states.empty()) s += "\n== สภาวะที่เป็นอยู่ตอนนี้ (บริบท) ==\n" + in.states;
    if (!in.prevViews.empty() || !in.record.empty()) {
        s += "\n== มุมมองที่คุณเคยให้บนสินทรัพย์นี้ (ล่าสุดใน 24 ชม.) และผลจริง ==\n" + in.prevViews + in.record;
    }
    if (!in.live.empty()) {
        s += "\n== ตอนนี้ (ราคาสด — แท่งที่ยังไม่ปิด ค่าเปลี่ยนได้จนกว่าจะปิด ใช้ดูจังหวะ ไม่ใช่การยืนยัน) ==\n" + in.live;
    }
    s += "\n== โครงสร้างตลาดแต่ละไทม์เฟรม ใหญ่ไปเล็ก (จากแท่งที่ปิดแล้ว; บรรทัดย่อย = แนวรับ/แนวต้าน/Order Block) ==\n";
    s += in.digest.empty() ? "-\n" : in.digest;
    s += in.daily;
    if (!in.trends.empty()) s += "\nสรุปทิศโครงสร้าง (ระบบคำนวณจาก swing/BOS/CHoCH — ใช้ตามนี้): " + in.trends + "\n";
    if (in.align > 0) s += "\nคำเตือน: เทรนด์ H4/H1/M15 เรียงเป็นขาขึ้นทั้งหมด — ห้ามตอบ NOTIFY + SELL\n";
    if (in.align < 0) s += "\nคำเตือน: เทรนด์ H4/H1/M15 เรียงเป็นขาลงทั้งหมด — ห้ามตอบ NOTIFY + BUY\n";
    s += "\nแนวทางการวิเคราะห์:\n"
         "- ห้ามแจ้งสวนเทรนด์ที่ H4/H1/M15 เรียงทิศเดียวกัน (ราคาสุดขอบ Premium/Discount, overbought/oversold, ไส้เทียนหรือแท่งกลับตัว ไม่พอ) "
         "ต้องรอให้ M15 เกิด CHoCH สวนทางก่อน ระหว่างนั้นให้มองหาจังหวะตามเทรนด์ หรือตอบ SKIP\n"
         "- ทิศที่แต่ละเหตุการณ์ชี้เป็นแค่ข้อสังเกตจากอินดิเคเตอร์ ไม่ใช่ข้อสรุป ชั่งน้ำหนักเองจากโครงสร้าง H4/H1 และการยืนยันของ M5\n"
         "- เหตุการณ์มาจากหลาย TF (ป้าย [M1]..[H4]): M1 = จังหวะ (แตะ/กวาดระดับ) น้ำหนักน้อยสุด ใช้ได้เมื่อไปทางเดียวกับภาพใหญ่, "
         "M5 = การยืนยันระยะสั้น น้ำหนักน้อยถ้าสวน H1/H4, M15 = setup, H1/H4 = บริบทใหญ่ "
         "ป้าย [สด] = เกิดระหว่างแท่ง (ราคาแตะ/ทะลุแนว หรือวิ่งแรง) ยังไม่มีแท่งปิดยืนยัน\n- "
         "\"สถิติ\" ของแต่ละบรรทัด = ผลจริงที่ระบบเคยวัดเมื่อปัจจัยนั้นเกิดบน TF นั้น ให้น้ำหนักตัวที่สถิติดีและ n มาก; "
         "\"(เกิดเมื่อ N นาทีก่อน)\" = เหตุการณ์ที่รอการปลุกจากรอบก่อน\n"
         "- เหตุการณ์ที่ปลุกอาจไม่ใช่สิ่งสำคัญที่สุด ถ้าเห็นอย่างอื่นที่สำคัญกว่าจากข้อมูล ให้ยึดสิ่งนั้น\n"
         "- ถ้าหลักฐานขัดแย้งกันหรือไม่ชัดเจน ให้ตอบ SKIP (ไม่ต้องรบกวนผู้ใช้)\n"
         "- ทิศของแต่ละ TF ให้ยึดบรรทัด \"สรุปทิศโครงสร้าง\" ห้ามเขียนต่างจากนั้น และห้ามเหมารวมว่า \"ทุกไทม์เฟรม\" ถ้าทิศต่างกัน\n"
         "- SELL ในขาลงหรือ BUY ในขาขึ้น = ตามเทรนด์ ไม่ใช่ขัดแย้ง\n"
         "- ถ้ามีมุมมองที่ยังเปิดอยู่ (ยังไม่ชน SL/TP) ทิศเดียวกัน และเหตุการณ์ใหม่แค่ยืนยันของเดิม ให้ตอบ SKIP และเขียนว่าซ้ำกับมุมมองเดิม\n"
         "- ถ้าจะแจ้งทิศตรงข้ามกับมุมมองที่ยังเปิดอยู่ ต้องบอกว่าอะไรเปลี่ยนไป\n"
         // T217: the app's line, and which of its own results to look at
         "- ใช้สถิติผลมุมมองของคุณเองประกอบการตั้งความมั่นใจ — ถ้าช่วงนี้ชน SL บ่อย (ดูสถิติ 24 ชม.ล่าสุด) ให้ระวังมากขึ้น "
         "โดยเฉพาะทิศเดียวกับที่เพิ่งชน SL\n";
    if (!in.daily.empty()) {
        s += "- PDH/PDL (สูง/ต่ำของเมื่อวาน), PWH/PWL (ของสัปดาห์ก่อน) และสูง/ต่ำของวันนี้ เป็นแนวที่ราคามักตอบสนอง: ระวังการแจ้ง SELL "
             "ในส่วนล่างของกรอบวันนี้หรือใกล้ PDL/PWL และการแจ้ง BUY ในส่วนบนหรือใกล้ PDH/PWH — ถ้าจะแจ้งควรรอให้ราคาปิดทะลุระดับนั้นก่อน\n";
    }
    s += "- ถ้าน่าสนใจ กำหนดระดับราคาเองจากแนวรับ/แนวต้าน/Order Block/PDH/PDL/PWH/PWL ที่ให้มาเท่านั้น\n"
         "- ถ้า BIAS เป็น BUY/SELL ต้องมี LEVEL_SL และ LEVEL_TP ที่ให้ Risk:Reward อย่างน้อย 1:1 จากราคาปัจจุบัน ถ้าหาไม่ได้ให้ตอบ SKIP\n";
    snprintf(b, sizeof(b),
             "- LEVEL_SL ต้องห่างราคาปัจจุบันอย่างน้อย 1 ATR ของ %s (ATR14 = %s) ถ้าแนวที่ใช้วาง SL อยู่ใกล้กว่านั้น ให้วางเลยออกไปจนห่างครบแล้วคิด RR ใหม่ "
             "(ระบบจะขยายให้เป็น 1 ATR เอง และไม่แจ้งถ้า RR ไม่ถึง 1:1)\n",
             tfLabel(in.jobTf), px(in.atr).c_str());
    s += b;
    s += "- ใช้เฉพาะข้อมูลข้างบน ห้ามสมมติข่าว ราคา หรืออินดิเคเตอร์อื่น ห้ามรับประกันผลกำไร\n\n";
    if (in.viaFunction) {  // T192: the Live model answers with a function call (it has no text output)
        s += "ส่งคำตอบด้วยการเรียกฟังก์ชัน submit_view หนึ่งครั้งเท่านั้น ห้ามพูดหรืออธิบายเพิ่ม:\n"
             "decision: NOTIFY หรือ SKIP\n"
             "bias: BUY หรือ SELL หรือ NEUTRAL\n"
             "level_sl / level_tp: ราคา (0 ถ้าไม่มี)\n"
             "confidence: 0-100 = ความมั่นใจว่าราคาจะไปทาง bias ก่อนถึง level_sl (bias เป็น NEUTRAL ให้ใส่ 0)\n"
             "reason_th: เหตุผลสั้นๆ 1 ประโยค\n"
             "summary_th: สรุปให้ผู้ใช้ 2-3 ประโยคสั้นๆ (เกิดอะไร โครงสร้างเป็นอย่างไร ควรจับตาอะไร)\n";
        return s;
    }
    s += "ตอบตามรูปแบบนี้เท่านั้น 7 บรรทัด:\n"
         "DECISION: NOTIFY หรือ SKIP\n"
         "BIAS: BUY หรือ SELL หรือ NEUTRAL\n"
         "LEVEL_SL: ราคา หรือ -\n"
         "LEVEL_TP: ราคา หรือ -\n"
         "CONFIDENCE: 0-100 = ความมั่นใจว่าราคาจะไปทาง BIAS ก่อนถึง LEVEL_SL (BIAS เป็น NEUTRAL ให้ใส่ 0)\n"
         "REASON_TH: เหตุผลสั้นๆ 1 ประโยค\n"
         "SUMMARY_TH: สรุปให้ผู้ใช้ 2-3 ประโยคสั้นๆ (เกิดอะไร โครงสร้างเป็นอย่างไร ควรจับตาอะไร)\n";
    return s;
}

// ---------------------------------------------------------------- the summary the user asks for

struct Period {
    uint32_t start = 0;
    std::string labelTh;
};

/** today, 24h (default), 7d, 30d, all, or Nh / Nd. */
inline Period period(const char* arg, uint32_t now, int32_t utcOffset) {
    std::string a;
    for (const char* p = arg ? arg : ""; *p; p++) {
        if (*p != ' ') a += (char)tolower((unsigned char)*p);
    }
    size_t i = 0;
    while (i < a.size() && isdigit((unsigned char)a[i])) i++;
    if (i > 0 && i <= 3 && i < a.size()) {
        const int n = atoi(a.substr(0, i).c_str());
        const std::string unit = a.substr(i);
        if (unit == "h" && n >= 1) return {now - (uint32_t)std::min(n, 720) * 3600u, std::to_string(std::min(n, 720)) + " ชม.ล่าสุด"};
        if (unit == "d" && n >= 1) return {now - (uint32_t)std::min(n, 365) * 86400u, std::to_string(std::min(n, 365)) + " วันล่าสุด"};
    }
    if (a == "today") return {(now + utcOffset) / 86400 * 86400 - utcOffset, "วันนี้"};
    if (a == "week") return {now - 7 * 86400u, "7 วันล่าสุด"};
    if (a == "month") return {now - 30 * 86400u, "30 วันล่าสุด"};
    if (a == "all") return {0, "ทั้งหมดที่เก็บไว้"};
    return {now - 86400u, "24 ชม.ล่าสุด"};
}

/** "ทอง" / "gold" / "BTC" against a stored symbol ("OANDA:XAUUSD"). */
inline bool matchesSymbol(const std::string& stored, const std::string& name, const char* asked) {
    std::string a = asked ? asked : "";
    if (a.empty()) return true;
    auto upper = [](std::string s) {
        for (char& ch : s) ch = (char)toupper((unsigned char)ch);
        return s;
    };
    struct Alias {
        const char* say;
        const char* prefix;
    };
    for (const Alias& x : {Alias{"ทอง", "XAU"}, Alias{"ทองคำ", "XAU"}, Alias{"GOLD", "XAU"}, Alias{"เงิน", "XAG"}, Alias{"SILVER", "XAG"},
                           Alias{"บิทคอยน์", "BTC"}, Alias{"BITCOIN", "BTC"}, Alias{"อีเธอเรียม", "ETH"}, Alias{"ETHEREUM", "ETH"}}) {
        if (a == x.say || upper(a) == x.say) a = x.prefix;
    }
    a = upper(a);
    const size_t colon = a.find(':');
    if (colon != std::string::npos) a = a.substr(colon + 1);
    const std::string s = upper(bareSymbol(stored.c_str()));
    return s.rfind(a, 0) == 0 || upper(name).find(a) != std::string::npos;
}

using SkipCats = std::vector<std::pair<std::string, int>>;

/** One SKIP's reason into the tally (one answer may give several reasons); sortSkipCats once all are in. */
inline void addSkipReason(const std::string& r, SkipCats& out) {
    struct Cat {
        const char* label;
        std::vector<const char*> words;
    };
    static const std::vector<Cat> kCats = {
        {"โครงสร้างแต่ละไทม์เฟรมขัดแย้งกัน", {"ขัดแย้ง", "สวนทาง", "สวนกับ", "ไม่สอดคล้อง"}},
        {"ตลาดเงียบ ไร้ทิศทาง หรือยังไม่ยืนยัน", {"เงียบ", "ไร้ทิศทาง", "ไม่มีทิศทาง", "ไม่ชัดเจน", "ไซด์เวย์", "กรอบแคบ", "พักตัว", "ยืนยัน"}},
        {"สภาพคล่องหรือปริมาณซื้อขายเบาบาง", {"ปริมาณ", "สภาพคล่อง", "วอลุ่ม", "เบาบาง"}},
        {"ผันผวนผิดปกติ", {"ผันผวน"}},
        {"Risk:Reward ไม่ถึง 1:1 หรือหาระดับไม่ได้", {"RR", "Risk", "risk", "Reward", "ความเสี่ยง"}},
        {"มุมมองเดิมยังเปิดอยู่ (ไม่แจ้งซ้ำ)", {"มุมมองเดิม", "ยังเปิด", "แจ้งไปแล้ว", "ไม่แจ้งซ้ำ", "ซ้ำกับ"}},
    };
    auto add = [&](const std::string& label) {
        for (auto& p : out) {
            if (p.first == label) {
                p.second++;
                return;
            }
        }
        out.push_back({label, 1});
    };
    if (r.empty()) return;
    if (r.rfind("ระบบไม่แจ้ง", 0) == 0) {
        const std::string head = r.substr(0, r.find(" — "));
        add(head.find("สวนเทรนด์") != std::string::npos ? "ระบบตัดเพราะ AI เสนอสวนเทรนด์ใหญ่ (H4/H1/M15 เรียงทิศเดียวกัน)"
            : (head.find("SL/TP") != std::string::npos || head.find("RR 1:") == 0 || head.find(": RR") != std::string::npos
                   ? "ระบบตัดเพราะ RR ไม่ถึง 1:1 หรือไม่มีระดับ SL/TP"
                   : "ระบบตัดเพราะ SL แคบกว่า 1 ATR และขยายแล้ว RR ไม่ถึง 1:1"));
        return;
    }
    bool any = false;
    for (const Cat& c : kCats) {
        bool hit = false;
        for (const char* w : c.words) hit = hit || r.find(w) != std::string::npos;
        if (hit) add(c.label), any = true;
    }
    if (!any) add("อื่นๆ");
}

inline void sortSkipCats(SkipCats& out) {
    std::stable_sort(out.begin(), out.end(), [](const std::pair<std::string, int>& a, const std::pair<std::string, int>& b) { return a.second > b.second; });
}

/** Why the AI did not alert, from the words it used (one answer may give several reasons). */
inline void skipCategories(const std::vector<const View*>& skip, SkipCats& out) {
    out.clear();
    for (const View* v : skip) addSkipReason(v->reason, out);
    sortSkipCats(out);
}

/** buildSummary's order: newest first, equal times as given. Count SKIP reasons in this order (addSkipReason) so a tie
 *  in the tally lists the same way buildSummary would. */
inline std::vector<size_t> newestFirst(const std::vector<View>& views) {
    std::vector<size_t> order(views.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return views[a].t > views[b].t; });
    return order;
}

/** `views` already the period's and the asset's, `order` = newestFirst(views): the ones whose reason buildSummary
 *  prints - the newest 5 alerts and the newest SKIP. */
inline std::vector<size_t> summaryReasonIndexes(const std::vector<View>& views, const std::vector<size_t>& order) {
    std::vector<size_t> out;
    int notify = 0;
    bool skip = false;
    for (size_t i : order) {
        if (views[i].notify && notify < 5) {
            notify++;
            out.push_back(i);
        } else if (!views[i].notify && !skip) {
            skip = true;
            out.push_back(i);
        }
        if (notify >= 5 && skip) break;
    }
    return out;
}

constexpr double kMissedMoveAtr = 3.0;

/**
 * How many wakes, how many alerts (BUY / SELL, what became of them), how many not told and why - short lines, the
 * voice reads them (the app's WakeVerdictSummary.build). `views`: the ones in the period, any order.
 * T219: `cats` given = the SKIP reasons already tallied (addSkipReason, newestFirst, sortSkipCats) - the views then
 * need a reason only where summaryReasonIndexes points; 240 reasons held at once were ~70 KB of the S3's internal RAM,
 * the RAM TLS needs.
 */
inline std::string buildSummary(const std::vector<View>& all, const char* asked, const Period& p, uint32_t now, int32_t utcOffset,
                                const SkipCats* cats = nullptr, const anticmoney::Account* acct = nullptr) {
    // T225: a finished trade in USD (the account's lot and spread); "" = not counted for this symbol
    auto money = [&](const View& v, double* sum, int* counted) -> std::string {
        if (!acct || !v.tradable() || v.status == ViewStatus::Open || v.status == ViewStatus::Closed) return "";
        const anticmoney::Spec sp = anticmoney::specOf(v.sym.c_str());
        if (!sp.ok) return "";
        const double u = anticmoney::pnlUsd(sp, *acct, v.px, v.risk(), v.r);
        if (sum) *sum += u, ++*counted;
        return " " + anticmoney::usd(u);
    };
    std::vector<const View*> views;
    for (const View& v : all) {
        if (v.t >= p.start && matchesSymbol(v.sym, v.name, asked)) views.push_back(&v);
    }
    std::stable_sort(views.begin(), views.end(), [](const View* a, const View* b) { return a->t > b->t; });
    std::vector<std::string> names;
    for (const View* v : views) {
        if (std::find(names.begin(), names.end(), v->name) == names.end()) names.push_back(v->name);
    }
    std::string scope = asked && *asked ? asked : "ทุกสินทรัพย์";
    if (names.size() == 1) scope = names[0];
    else if (names.size() > 1 && !(asked && *asked)) {
        scope += " (";
        for (size_t i = 0; i < names.size(); i++) scope += (i ? ", " : "") + names[i];
        scope += ")";
    }
    if (views.empty()) {
        return "ยังไม่มีผลการคาดการณ์ล่วงหน้า — " + scope + " · " + p.labelTh + " (ยังไม่มีการปลุก AI ในช่วงนี้ หรือยังไม่ได้ตั้งเฝ้าสินทรัพย์นี้)";
    }
    std::vector<const View*> notify, skip;
    for (const View* v : views) (v->notify ? notify : skip).push_back(v);
    char b[480];
    std::string s = "ผลการคาดการณ์ล่วงหน้า (ระบบปลุก AI) — " + scope + " · " + p.labelTh + " (" + clock(views.back()->t, now, utcOffset) + " ถึง " +
                    clock(views.front()->t, now, utcOffset) + ")\n";
    snprintf(b, sizeof(b), "• ปลุก AI %u ครั้ง → แจ้งเตือน (NOTIFY) %u ครั้ง · ไม่แจ้ง (SKIP) %u ครั้ง\n", (unsigned)views.size(), (unsigned)notify.size(),
             (unsigned)skip.size());
    s += b;
    if (notify.empty()) {
        s += "• ไม่มีการแจ้งเตือนในช่วงนี้\n";
    } else {
        int buy = 0, sell = 0, tp = 0, sl = 0, expired = 0, open = 0, tracked = 0;
        double sumR = 0, sumUsd = 0;
        int counted = 0;
        for (const View* v : notify) {
            buy += v->bias > 0, sell += v->bias < 0;
            if (!v->tradable()) continue;
            tracked++;
            tp += v->status == ViewStatus::Tp, sl += v->status == ViewStatus::Sl, expired += v->status == ViewStatus::Expired;
            open += v->status == ViewStatus::Open;
            if (v->status != ViewStatus::Open) sumR += v->r;
            money(*v, &sumUsd, &counted);
        }
        snprintf(b, sizeof(b), "• แจ้งเตือน %u ครั้ง: คาดการณ์ BUY %d · SELL %d\n", (unsigned)notify.size(), buy, sell);
        s += b;
        if (tracked) snprintf(b, sizeof(b), "  ผลจริง: ชน TP %d · ชน SL %d · หมดเวลา %d · ยังติดตาม %d · รวม %+.2fR\n", tp, sl, expired, open, sumR);
        else snprintf(b, sizeof(b), "  ผลจริง: ไม่มีระดับ SL/TP ให้ติดตาม\n");
        s += b;
        if (acct && counted) {
            snprintf(b, sizeof(b), "  เป็นเงิน (%s): รวม %s จาก %d ไม้ที่จบแล้ว (หัก spread แล้ว) → ยอดเงิน $%.2f (%+.2f%%)\n",
                     anticmoney::accountLine(*acct).c_str(), anticmoney::usd(sumUsd).c_str(), counted, acct->balance + sumUsd,
                     sumUsd / acct->balance * 100);
            s += b;
        }
        for (size_t i = 0; i < notify.size() && i < 5; i++) {
            const View& v = *notify[i];
            s += "  - " + clock(v.t, now, utcOffset) + " " + v.name + " " + dirWord(v.bias);
            if (v.confidence >= 0) s += " " + std::to_string(v.confidence) + "%";
            s += " @" + px(v.px);
            if (v.tradable()) s += " · SL " + px(v.sl) + " · TP " + px(v.tp);
            switch (v.status) {
                case ViewStatus::Tp: snprintf(b, sizeof(b), " → ชน TP (+%.2fR)", v.r); break;
                case ViewStatus::Sl: snprintf(b, sizeof(b), " → ชน SL (-1R)"); break;
                case ViewStatus::Expired: snprintf(b, sizeof(b), " → หมดเวลาติดตาม (%+.2fR)", v.r); break;
                case ViewStatus::Closed: snprintf(b, sizeof(b), " → ครบกรอบวัดผล ราคาไปตามทิศ %+.1f ATR", v.move); break;
                default: snprintf(b, sizeof(b), " → ยังติดตามอยู่");
            }
            s += b;
            s += money(v, nullptr, nullptr);
            if (!v.reason.empty()) s += " — เหตุผล: " + clip(v.reason, 240);
            s += "\n";
        }
        if (notify.size() > 5) s += "  (และอีก " + std::to_string(notify.size() - 5) + " ครั้งก่อนหน้า)\n";
    }
    if (!skip.empty()) {
        int leanBuy = 0, leanSell = 0, confN = 0, confSum = 0, measured = 0, missed = 0;
        for (const View* v : skip) {
            leanBuy += v->bias > 0, leanSell += v->bias < 0;
            if (v->confidence >= 0) confN++, confSum += v->confidence;
            if (v->status == ViewStatus::Closed) measured++, missed += v->move >= kMissedMoveAtr;
        }
        snprintf(b, sizeof(b), "• ไม่แจ้ง %u ครั้ง — AI มองทิศ: เป็นกลาง %d · เอียง BUY %d · เอียง SELL %d", (unsigned)skip.size(),
                 (int)skip.size() - leanBuy - leanSell, leanBuy, leanSell);
        s += b;
        if (confN) s += " · ความมั่นใจเฉลี่ย " + std::to_string(confSum / confN) + "%";
        s += "\n";
        SkipCats counted;
        if (!cats) skipCategories(skip, counted);
        const SkipCats& tally = cats ? *cats : counted;
        if (!tally.empty()) {
            s += "  เหตุผลที่ไม่แจ้ง (นับจากคำที่ AI ใช้ — ครั้งหนึ่งอาจมีหลายเหตุผล):\n";
            for (const auto& c : tally) s += "  - " + c.first + " " + std::to_string(c.second) + " ครั้ง\n";
        }
        if (!skip.front()->reason.empty()) s += "  เหตุผลครั้งล่าสุด (" + clock(skip.front()->t, now, utcOffset) + "): " + clip(skip.front()->reason, 240) + "\n";
        if (measured) {
            snprintf(b, sizeof(b), "  หลังไม่แจ้ง ครบ %d แท่งแล้วราคาไปไกลเกิน %.0f ATR: %d จาก %d ครั้งที่วัดผลแล้ว%s\n", kForwardBars, kMissedMoveAtr, missed,
                     measured, missed ? " (อาจพลาดโอกาส)" : " (ไม่พลาดการวิ่งจริง)");
            s += b;
        }
    }
    while (!s.empty() && s.back() == '\n') s.pop_back();
    return s;
}

/**
 * "ประวัติ 7 วัน ..." - each day's trades, R and USD, then the total and the balance it leaves. `days` back from today
 * (UTC days, today included); `asked` as matchesSymbol. "" = nothing finished in those days.
 */
inline std::string historyUsd(const std::vector<TrackDay>& rows, const char* asked, const anticmoney::Account& a, uint32_t now, int days) {
    const uint32_t today = now / 86400u, from = today + 1 > (uint32_t)days ? today + 1 - (uint32_t)days : 0;
    std::vector<const TrackDay*> in;
    for (const TrackDay& d : rows) {
        if (d.day >= from && d.day <= today && matchesSymbol(d.sym, "", asked)) in.push_back(&d);
    }
    if (in.empty()) return "";
    std::stable_sort(in.begin(), in.end(), [](const TrackDay* x, const TrackDay* y) { return x->day > y->day; });
    bool manySyms = false;
    for (const TrackDay* d : in) manySyms |= d->sym != in[0]->sym;
    char b[260];
    snprintf(b, sizeof(b), "ประวัติ %d วัน (ไม้ที่แจ้งพร้อม SL/TP และจบแล้ว ตามวัน UTC) — %s\n", days, anticmoney::accountLine(a).c_str());
    std::string s = b;
    int n = 0, tp = 0, sl = 0, moved = 0;
    double r = 0, usd = 0;
    for (const TrackDay* d : in) {
        const int dn = d->buy.n + d->sell.n, dtp = d->buy.tp + d->sell.tp, dsl = d->buy.sl + d->sell.sl;
        const double dr = d->buy.r + d->sell.r;
        const time_t tt = (time_t)d->day * 86400;
        struct tm g {};
#if defined(_WIN32)
        gmtime_s(&g, &tt);
#else
        gmtime_r(&tt, &g);
#endif
        std::string sym = d->sym.substr(d->sym.find(':') == std::string::npos ? 0 : d->sym.find(':') + 1);
        snprintf(b, sizeof(b), "- %02d/%02d%s%s: %d ไม้ (BUY %d · SELL %d) · ชน TP %d · ชน SL %d · หมดเวลา %d · %+.2fR", g.tm_mday, g.tm_mon + 1,
                 manySyms ? " " : "", manySyms ? sym.c_str() : "", dn, d->buy.n, d->sell.n, dtp, dsl, dn - dtp - dsl, dr);
        s += b;
        double du = 0;
        if (trackDayUsd(*d, a, du)) {
            s += " · " + anticmoney::usd(du);
            if (d->moved < dn) s += " (" + std::to_string(d->moved) + "/" + std::to_string(dn) + " ไม้)";
            usd += du, moved += d->moved;
        } else {
            s += " · (ไม่มีข้อมูลเงิน)";
        }
        s += "\n";
        n += dn, tp += dtp, sl += dsl, r += dr;
    }
    snprintf(b, sizeof(b), "รวม %d วัน: %d ไม้ · ชน TP %d · ชน SL %d · หมดเวลา %d · %+.2fR", days, n, tp, sl, n - tp - sl, r);
    s += b;
    if (moved) {
        snprintf(b, sizeof(b), " · เป็นเงิน %s (หัก spread แล้ว) → ยอดเงิน $%.2f (%+.2f%%)", anticmoney::usd(usd).c_str(), a.balance + usd,
                 usd / a.balance * 100);
        s += b;
        if (moved < n) s += " — คิดเป็นเงินได้ " + std::to_string(moved) + " จาก " + std::to_string(n) + " ไม้";
    }
    return s;
}

}  // namespace wake
