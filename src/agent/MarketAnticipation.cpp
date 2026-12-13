/**
 * @file MarketAnticipation.cpp
 * @brief market_anticipation (T187): charts watched ahead of a signal. Every few minutes the web task reads M5 / M15 /
 *        H1 / H4 of each watched symbol and runs the wake factors on them (util/WakeFactors.h); a new event wakes
 *        the text model with the four-timeframe picture, it answers NOTIFY / SKIP + side + stop + target in seven
 *        lines, the system checks the answer again (util/WakeLogic.h) and only a NOTIFY is spoken. Every answer is
 *        kept and followed (target or stop first) for "how did the alerts do".
 * @see wiki/11-Data-Tools-and-Cards.md · the PersonalAIBot app's trading_signal_anticipation (automation/wake)
 *
 * Only on the webTools task (like price alerts). Files in the agent dir: antic.json (watches, settings, wake state),
 * antic_views.json (the AI's answers), antic_learn.json (what each factor led to), antic_track.json (T217: the finished
 * alerts counted by day, 30 days), antic_audit/ (T216, SD card: each wake as the AI saw it).
 */

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/time.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

#include "../ai/GeminiLiveClient.h"  // GEMINI_HOST / GEMINI_WS_PATH (the Live judge)
#include "../app/Settings.h"
#include "../util/JsonFile.h"
#include "../util/CandleCache.h"
#include "../util/WakeLogic.h"
#include "MarketHistory.h"
#include "TvStream.h"
#include "WebTools.h"
#include "WebToolsCommon.h"

namespace webtools {

namespace {

constexpr int kMaxJobs = 3;          // symbols watched (4 timeframes + the other market each, one request for all)
// T192: with M1 + the Live judge the AI is woken ~25 times an hour (it was 12 at most): 80 answers were 3 hours, and a
// told view still open could be pushed out before its TP / SL came (see evictIndex)
constexpr size_t kMaxViews = 240;    // answers kept (the app: a year of alerts in its database)
constexpr size_t kMaxPending = 200;  // events waiting for their 12 bars (wake::addPending keeps the timeframes fair)
constexpr size_t kMaxEventLines = 12, kMaxStateLines = 10;
// T192: 2 = timeframe indexes with M1 in front (M5 = 1 ...). Files written before it (no "v") are moved up on load.
constexpr int kStoreVersion = 2;
constexpr uint16_t kUp = 0x2FE8, kDown = 0xF9E7, kDim = 0x9CD3;

struct Job {
    String sym, name;  // EXCHANGE:SYMBOL as TradingView answered, its name
    int tf = wake::M15;
    bool direct = false;  // tell the events as they are, without asking the AI
    wake::JobState st;
};

struct State {
    bool loaded = false;
    String dir;
    wake::Config cfg;
    wake::Usage usage;
    std::vector<Job> jobs;
    wake::Learn learn;
    std::vector<wake::Pending> pend;
    bool dirty = false, learnDirty = false, viewsMayBeOpen = true;
} gS;

// antic.json / antic_views.json are read by the UI / agent task as well as the web task; never held across network I/O.
struct AnticLock {
    AnticLock() { xSemaphoreTakeRecursive(mutex(), portMAX_DELAY); }
    ~AnticLock() { xSemaphoreGiveRecursive(mutex()); }
    static SemaphoreHandle_t mutex() {
        static SemaphoreHandle_t m = xSemaphoreCreateRecursiveMutex();
        return m;
    }
};

String pathOf(const char* name) { return gS.dir + "/" + name; }

// T218: bumped on every save of antic_views.json - the history screen reads the file again only when this changed
// (it read the file every frame: ~240 views' reasons in internal RAM each time, and TLS could not get memory)
std::atomic<uint32_t> gViewsRev{1};

bool saveViews(const JsonDocument& d) {
    const bool ok = jsonfile::save(pathOf("antic_views.json").c_str(), d);
    gViewsRev++;
    return ok;
}

wake::View viewFromJson(JsonObjectConst o);
void trackCount(const std::vector<wake::View>& done, uint32_t now);
void trackAddMoves(JsonDocument& t, JsonArrayConst views);

// (the app's wake.* settings + memory per series, as one small file)
void saveState() {
    JsonDocument d(JsonPsramAllocator::instance());
    JsonObject c = d["cfg"].to<JsonObject>();
    c["hourly"] = gS.cfg.hourlyBudget;
    c["daily"] = gS.cfg.dailyBudget;
    c["cooldown"] = gS.cfg.cooldownBars;
    c["check1"] = gS.cfg.checkMinutes;
    c["judge"] = gS.cfg.liveJudge ? "live" : "text";
    c["bal"] = gS.cfg.acct.balance;  // T225: the account the results are told in USD with
    c["spread"] = gS.cfg.acct.spreadPoints;
    c["lot"] = gS.cfg.acct.lot;
    c["lev"] = gS.cfg.acct.leverage;
    JsonArray off = c["off"].to<JsonArray>();
    for (int f = 0; f < wake::kFactorCount; f++) {
        if ((gS.cfg.disabled >> f) & 1u) off.add(wake::info(f).id);
    }
    d["v"] = kStoreVersion;
    d["usage"]["day"] = gS.usage.day;
    d["usage"]["n"] = gS.usage.count;
    JsonArray jobs = d["jobs"].to<JsonArray>();
    for (const Job& j : gS.jobs) {
        JsonObject o = jobs.add<JsonObject>();
        o["sym"] = j.sym;
        o["name"] = j.name;
        o["tf"] = wake::tfKey(j.tf);
        if (j.direct) o["direct"] = true;
        o["last"] = j.st.lastWake;
        JsonArray w = o["wakes"].to<JsonArray>();
        for (uint32_t t : j.st.wakes) w.add(t);
        JsonArray fired = o["fired"].to<JsonArray>();
        for (const wake::Fired& f : j.st.fired) {
            JsonArray x = fired.add<JsonArray>();
            x.add(wake::info(f.factor).id), x.add(f.tf), x.add(f.dir), x.add(f.barT);
        }
        JsonArray st = o["states"].to<JsonArray>();
        for (uint32_t k : j.st.activeStates) st.add(k);
    }
    jsonfile::save(pathOf("antic.json").c_str(), d);
    gS.dirty = false;
}

void saveLearn() {
    JsonDocument d(JsonPsramAllocator::instance());
    JsonObject st = d["stats"].to<JsonObject>();
    char key[48];
    for (int f = 0; f < wake::kFactorCount; f++) {
        for (int tf = 0; tf < wake::kTfCount; tf++) {
            const wake::Stat& x = gS.learn.s[f][tf];
            if (!x.n) continue;
            snprintf(key, sizeof(key), "%s@%s", wake::info(f).id, wake::tfKey(tf));
            JsonArray a = st[key].to<JsonArray>();
            a.add(x.n), a.add(x.wins), a.add(round(x.sumR * 1000) / 1000);
        }
    }
    d["v"] = kStoreVersion;
    JsonArray pend = d["pend"].to<JsonArray>();
    for (const wake::Pending& p : gS.pend) {
        JsonArray a = pend.add<JsonArray>();
        a.add(wake::info(p.factor).id), a.add(p.tf), a.add(p.dir), a.add(p.t), a.add(sig6(p.px)), a.add(sig6(p.atr)), a.add(p.symHash);
    }
    jsonfile::save(pathOf("antic_learn.json").c_str(), d);
    gS.learnDirty = false;
}

void loadState(const char* dir) {
    if (gS.loaded) return;
    gS.loaded = true;
    gS.dir = dir ? dir : "";
    if (gS.dir.isEmpty()) return;
    JsonDocument d(JsonPsramAllocator::instance());
    if (jsonfile::load(pathOf("antic_views.json").c_str(), d) && (d["v"] | 1) < kStoreVersion) {
        for (JsonObject o : d["views"].as<JsonArray>()) o["tf"] = (o["tf"] | 1) + 1;  // (M15 was 1)
        d["v"] = kStoreVersion;
        saveViews(d);
        Serial.println("[Antic] antic_views.json: timeframe indexes moved up for M1");
    }
    {  // T217: the 30-day record starts from the views already finished (once: when there is no antic_track.json yet)
        JsonDocument t(JsonPsramAllocator::instance());
        if (jsonfile::loadStatus(pathOf("antic_track.json").c_str(), t) == jsonfile::Status::Missing) {
            std::vector<wake::View> done;
            for (JsonObjectConst o : d["views"].as<JsonArrayConst>()) {
                wake::View v = viewFromJson(o);
                if (!wake::finishedTrade(v)) continue;
                std::string().swap(v.reason);  // T218: not counted - kept, 240 reasons are ~70 KB of internal RAM
                done.push_back(std::move(v));
            }
            trackCount(done, epochNow());
            Serial.printf("[Antic] antic_track.json started from %u finished alert(s)\n", (unsigned)done.size());
        } else if (t["days"].is<JsonArray>() && (t["v"] | 1) < 2) {
            trackAddMoves(t, d["views"].as<JsonArrayConst>());  // T225
        }
    }
    d.clear();
    if (jsonfile::load(pathOf("antic.json").c_str(), d)) {
        const int tfShift = (d["v"] | 1) < kStoreVersion ? 1 : 0;
        JsonObjectConst c = d["cfg"];
        gS.cfg.hourlyBudget = c["hourly"] | gS.cfg.hourlyBudget;
        gS.cfg.dailyBudget = c["daily"] | gS.cfg.dailyBudget;
        gS.cfg.cooldownBars = c["cooldown"] | gS.cfg.cooldownBars;
        gS.cfg.checkMinutes = c["check1"] | gS.cfg.checkMinutes;
        gS.cfg.liveJudge = strcmp(c["judge"] | "live", "text") != 0;
        gS.cfg.acct.balance = c["bal"] | gS.cfg.acct.balance;
        gS.cfg.acct.spreadPoints = c["spread"] | gS.cfg.acct.spreadPoints;
        gS.cfg.acct.lot = c["lot"] | gS.cfg.acct.lot;
        gS.cfg.acct.leverage = c["lev"] | gS.cfg.acct.leverage;
        for (JsonVariantConst id : c["off"].as<JsonArrayConst>()) {
            const int f = wake::findFactor(id | "");
            if (f >= 0) gS.cfg.disabled |= 1ull << f;
        }
        gS.cfg = wake::clampConfig(gS.cfg);
        gS.usage.day = d["usage"]["day"] | 0u;
        gS.usage.count = d["usage"]["n"] | 0;
        for (JsonObjectConst o : d["jobs"].as<JsonArrayConst>()) {
            Job j;
            j.sym = o["sym"] | "";
            j.name = o["name"] | "";
            j.tf = wake::tfIndex(o["tf"] | "15m");
            if (j.sym.isEmpty() || j.tf < 0 || (int)gS.jobs.size() >= kMaxJobs) continue;
            j.direct = o["direct"] | false;
            j.st.lastWake = o["last"] | 0u;
            for (JsonVariantConst t : o["wakes"].as<JsonArrayConst>()) j.st.wakes.push_back(t | 0u);
            for (JsonArrayConst x : o["fired"].as<JsonArrayConst>()) {
                const int f = wake::findFactor(x[0] | "");
                const int tf = (x[1] | -1) < 0 ? -1 : (x[1] | 0) + tfShift;
                if (f >= 0 && tf >= 0 && tf < wake::kTfCount) j.st.fired.push_back({(uint8_t)f, (uint8_t)tf, (int8_t)(x[2] | 0), x[3] | 0u});
            }
            // (the states' keys hold a timeframe index too: left empty after the move, they are learned from again)
            if (!tfShift) {
                for (JsonVariantConst k : o["states"].as<JsonArrayConst>()) j.st.activeStates.push_back(k | 0u);
            }
            gS.jobs.push_back(j);
        }
        if (tfShift) gS.dirty = true;  // written again with "v": 2 at the next check
    }
    d.clear();
    if (jsonfile::load(pathOf("antic_learn.json").c_str(), d)) {
        const int pendShift = (d["v"] | 1) < kStoreVersion ? 1 : 0;
        for (JsonPairConst kv : d["stats"].as<JsonObjectConst>()) {
            const String key = kv.key().c_str();
            const int at = key.indexOf('@');
            const int f = at > 0 ? wake::findFactor(key.substring(0, at).c_str()) : -1;
            const int tf = at > 0 ? wake::tfIndex(key.substring(at + 1).c_str()) : -1;
            if (f < 0 || tf < 0) continue;
            wake::Stat& x = gS.learn.s[f][tf];
            x.n = kv.value()[0] | 0, x.wins = kv.value()[1] | 0, x.sumR = kv.value()[2] | 0.0f;
        }
        for (JsonArrayConst a : d["pend"].as<JsonArrayConst>()) {
            wake::Pending p;
            const int f = wake::findFactor(a[0] | "");
            const int tf = (a[1] | -1) < 0 ? -1 : (a[1] | 0) + pendShift;
            if (f < 0 || tf < 0 || tf >= wake::kTfCount || gS.pend.size() >= kMaxPending) continue;
            p.factor = (uint8_t)f, p.tf = (uint8_t)tf, p.dir = (int8_t)(a[2] | 0), p.t = a[3] | 0u;
            p.px = a[4] | 0.0, p.atr = a[5] | 0.0, p.symHash = a[6] | 0u;
            if (p.dir && p.atr > 0) gS.pend.push_back(p);
        }
        if (pendShift) gS.learnDirty = true;
    }
}

// ---------------------------------------------------------------- the AI's answers (antic_views.json)

void viewToJson(const wake::View& v, JsonObject o) {
    o["t"] = v.t;
    o["sym"] = v.sym;
    o["name"] = v.name;
    o["tf"] = v.tf;
    o["n"] = v.notify;
    o["b"] = v.bias;
    if (v.confidence >= 0) o["c"] = v.confidence;
    o["px"] = sig6(v.px);
    o["atr"] = sig6(v.atr);
    if (v.sl > 0) o["sl"] = sig6(v.sl);
    if (v.tp > 0) o["tp"] = sig6(v.tp);
    o["st"] = (int)v.status;
    if (v.status != wake::ViewStatus::Open) {
        o["r"] = round(v.r * 100) / 100;
        o["mv"] = round(v.move * 100) / 100;
        o["bars"] = v.bars;
    }
    o["why"] = wake::clip(v.reason, 300);
}

wake::View viewFromJson(JsonObjectConst o) {
    wake::View v;
    v.t = o["t"] | 0u;
    v.sym = o["sym"] | "";
    v.name = o["name"] | "";
    v.tf = (uint8_t)std::min(wake::kTfCount - 1, std::max(0, o["tf"] | (int)wake::M15));
    v.notify = o["n"] | false;
    v.bias = (int8_t)(o["b"] | 0);
    v.confidence = o["c"] | -1;
    v.px = o["px"] | 0.0, v.atr = o["atr"] | 0.0, v.sl = o["sl"] | 0.0, v.tp = o["tp"] | 0.0;
    v.status = (wake::ViewStatus)std::min(4, std::max(0, o["st"] | 0));
    v.r = o["r"] | 0.0, v.move = o["mv"] | 0.0, v.bars = o["bars"] | 0;
    v.reason = o["why"] | "";
    return v;
}

/** Which kept answer goes when the file is full: the oldest finished SKIP, else the oldest finished answer, else the
 *  oldest SKIP - never a view the user was told about that is still open (its TP / SL is still watched). */
size_t evictIndex(JsonArrayConst a) {
    int doneSkip = -1, done = -1, skip = -1, other = -1;
    for (size_t i = 0; i < a.size(); i++) {
        const bool told = a[i]["n"] | false, open = (a[i]["st"] | 0) == 0;
        if (!told && !open && doneSkip < 0) doneSkip = (int)i;
        if (!open && done < 0) done = (int)i;
        if (!told && skip < 0) skip = (int)i;
        if (!(told && open) && other < 0) other = (int)i;
    }
    return (size_t)(doneSkip >= 0 ? doneSkip : (done >= 0 ? done : (skip >= 0 ? skip : (other >= 0 ? other : 0))));
}

void recordView(const wake::View& v) {
    JsonDocument d(JsonPsramAllocator::instance());
    jsonfile::load(pathOf("antic_views.json").c_str(), d);
    d["v"] = kStoreVersion;
    if (!d["views"].is<JsonArray>()) d["views"].to<JsonArray>();
    JsonArray a = d["views"];
    while (a.size() >= kMaxViews) a.remove(evictIndex(a));
    viewToJson(v, a.add<JsonObject>());
    saveViews(d);
    gS.viewsMayBeOpen = true;
}

// ---------------------------------------------------------------- T217: 30 days of results (antic_track.json)
// antic_views.json holds about a day (240 answers, ~25 wakes an hour); the app's 30-day record needs more. Each told
// view with a stop and a target is counted when it finishes, by the UTC day it was given (a small file whatever the
// number of wakes): {"v":1,"days":[[day, "OANDA:XAUUSD", buyN, buyTp, buySl, buyR, sellN, sellTp, sellSl, sellR], ...]}

constexpr uint32_t kTrackDays = 30;

// T225 (v 2): + [10] move (price units: R x |entry - SL|, both sides), [11] trades with a move, [12] their entries -
// the USD of each day with any account (lot / spread) set later. Rows of v 1 get them from antic_views.json once.

wake::TrackDay rowToDay(JsonArrayConst r) {
    wake::TrackDay t;
    t.day = r[0] | 0u, t.sym = r[1] | "";
    t.buy.n = r[2] | 0, t.buy.tp = r[3] | 0, t.buy.sl = r[4] | 0, t.buy.r = r[5] | 0.0;
    t.sell.n = r[6] | 0, t.sell.tp = r[7] | 0, t.sell.sl = r[8] | 0, t.sell.r = r[9] | 0.0;
    t.move = r[10] | 0.0, t.moved = r[11] | 0, t.pxSum = r[12] | 0.0;
    return t;
}

void dayToRow(const wake::TrackDay& t, JsonArray r) {
    r.clear();
    r.add(t.day), r.add(t.sym);
    r.add(t.buy.n), r.add(t.buy.tp), r.add(t.buy.sl), r.add(round(t.buy.r * 100) / 100);
    r.add(t.sell.n), r.add(t.sell.tp), r.add(t.sell.sl), r.add(round(t.sell.r * 100) / 100);
    r.add(sig6(t.move)), r.add(t.moved), r.add(round(t.pxSum * 100) / 100);
}

/** `done`: views that have just finished (others are skipped). Under AnticLock. */
void trackCount(const std::vector<wake::View>& done, uint32_t now) {
    if (gS.dir.isEmpty()) return;
    JsonDocument d(JsonPsramAllocator::instance());
    if (jsonfile::loadStatus(pathOf("antic_track.json").c_str(), d) == jsonfile::Status::Unreadable) return;  // (not saved over)
    std::vector<wake::TrackDay> rows;
    for (JsonArrayConst r : d["days"].as<JsonArrayConst>()) rows.push_back(rowToDay(r));
    for (const wake::View& v : done) {
        if (!wake::finishedTrade(v)) continue;
        const uint32_t day = v.t / 86400u;
        wake::TrackDay* row = nullptr;
        for (wake::TrackDay& r : rows) {
            if (r.day == day && r.sym == v.sym) row = &r;
        }
        if (!row) {
            rows.emplace_back();
            row = &rows.back();
            row->day = day, row->sym = v.sym;
        }
        wake::trackDayAdd(*row, v);
    }
    const uint32_t today = now / 86400u;
    d.clear();
    d["v"] = 2;
    JsonArray days = d["days"].to<JsonArray>();
    for (const wake::TrackDay& r : rows) {
        if (r.day + kTrackDays >= today) dayToRow(r, days.add<JsonArray>());
    }
    jsonfile::save(pathOf("antic_track.json").c_str(), d);
}

/** T225: v 1 rows get the price move of their trades from the views still kept (antic_views.json keeps the told
 *  ones longest - on the S3 on 2026-11-19 every counted trade since 11-11 was still there). Under AnticLock. */
void trackAddMoves(JsonDocument& t, JsonArrayConst views) {
    std::vector<wake::TrackDay> rows;
    for (JsonArrayConst r : t["days"].as<JsonArrayConst>()) rows.push_back(rowToDay(r));
    for (wake::TrackDay& r : rows) r.move = 0, r.moved = 0, r.pxSum = 0;
    int filled = 0, total = 0;
    for (JsonObjectConst o : views) {
        wake::View v = viewFromJson(o);
        if (!wake::finishedTrade(v)) continue;
        for (wake::TrackDay& r : rows) {
            if (r.day != v.t / 86400u || r.sym != v.sym || r.moved >= r.buy.n + r.sell.n) continue;
            r.move += wake::tradeMove(v), r.moved++, r.pxSum += v.px, filled++;
            break;
        }
    }
    t.clear();
    t["v"] = 2;
    JsonArray days = t["days"].to<JsonArray>();
    for (const wake::TrackDay& r : rows) {
        dayToRow(r, days.add<JsonArray>());
        total += r.buy.n + r.sell.n;
    }
    jsonfile::save(pathOf("antic_track.json").c_str(), t);
    Serial.printf("[Antic] antic_track.json v2: the price move of %d of %d trade(s) from the views\n", filled, total);
}

/** T225: the kept days (any symbol). */
std::vector<wake::TrackDay> trackDays() {
    std::vector<wake::TrackDay> rows;
    JsonDocument d(JsonPsramAllocator::instance());
    if (!jsonfile::load(pathOf("antic_track.json").c_str(), d)) return rows;
    for (JsonArrayConst r : d["days"].as<JsonArrayConst>()) rows.push_back(rowToDay(r));
    return rows;
}

/** The last 30 days (today included) on `sym`. */
wake::Track trackOf(const String& sym, uint32_t now) {
    wake::Track t;
    JsonDocument d(JsonPsramAllocator::instance());
    if (!jsonfile::load(pathOf("antic_track.json").c_str(), d)) return t;
    const uint32_t from = now / 86400u - (kTrackDays - 1);
    for (JsonArrayConst r : d["days"].as<JsonArrayConst>()) {
        if ((r[0] | 0u) < from || sym != (r[1] | "")) continue;
        t.buy.n += r[2] | 0, t.buy.tp += r[3] | 0, t.buy.sl += r[4] | 0, t.buy.r += r[5] | 0.0;
        t.sell.n += r[6] | 0, t.sell.tp += r[7] | 0, t.sell.sl += r[8] | 0, t.sell.r += r[9] | 0.0;
    }
    return t;
}

// ---------------------------------------------------------------- candles -> the scan

void setTf(Wanted& w, const mkt::Timeframe* tf, uint16_t bars = 0) {
    w.tf = tf;
    w.bars = bars ? bars : tf->bars;
}
const char* resOf(const Wanted& w) { return w.tf ? w.tf->tv : ""; }
void copyRes(Wanted& to, const Wanted& from) { to.tf = from.tf; }

// T217: a symbol's slots - its timeframes [0..kTfCount), then its daily bars; the other market's H1 after them
constexpr size_t kD1Slot = wake::kTfCount, kSymSlots = wake::kTfCount + 1;

/** One symbol's candles in a request: [0..4] = M1 M5 M15 H1 H4, [5] = D1 (T217); wantInter's after them. */
void wantSymbol(std::vector<Wanted>& want, const String& token) {
    for (int tf = 0; tf < wake::kTfCount; tf++) {
        Wanted w;
        w.token = token;
        setTf(w, mkt::timeframe(wake::tfKey(tf)));
        want.push_back(w);
    }
    Wanted d;  // (read once a day: the cache asks again only when a daily bar has closed)
    d.token = token;
    setTf(d, mkt::timeframe("1d"));
    want.push_back(d);
}
void wantInter(std::vector<Wanted>& want, const char* tvSymbol) {
    Wanted w;
    w.token = wake::intermarketSymbol(tvSymbol);
    setTf(w, mkt::timeframe("1h"), 60);
    want.push_back(w);
}

// ---------------------------------------------------------------- T191: candles kept between the background checks

/** One series as last read (webTools task only: checkAnticipation). The bars are in PSRAM (mkt::Bars). */
struct Cached {
    String key;  // token|resolution
    mkt::Bars bars;
    uint32_t fetchedAt = 0, nextTry = 0, usedAt = 0;
    bool needFull = false;
    String used, name, err;
    BarsInfo info;
};
std::vector<Cached> gCache;
constexpr uint32_t kCacheIdleSec = 6 * 3600;  // a series no watch asked for this long is dropped

/**
 * `want` (wantSymbol / wantInter) filled from the kept candles after ONE request for the series that have a bar closed
 * since they came (none due = no connection). `fresh[i]`: want[i] was read now. A failed read keeps the old bars (they
 * are retried the next minute, and the delta then covers every bar missed meanwhile).
 */
/** T192: the reads over the stream's open connection (no new TLS connect). False = no stream: read the old way. */
bool streamRead(std::vector<Wanted>& ask) {
    if (!tvstream::connected()) return false;
    std::vector<tvstream::Fetch> reqs(ask.size());
    for (size_t i = 0; i < ask.size(); i++) {
        reqs[i].symbol = ask[i].token;
        reqs[i].resolution = resOf(ask[i]);
        reqs[i].bars = ask[i].bars;
    }
    const uint32_t t0 = millis();
    if (!tvstream::fetch(reqs, 13000)) return false;
    String log;
    for (size_t i = 0; i < ask.size(); i++) {
        Wanted& a = ask[i];
        a.got[0].swap(reqs[i].out);
        a.ok = reqs[i].ok && !a.got[0].empty();
        a.chosen = &a.got[0];
        a.used = a.token;
        a.name = reqs[i].name.length() ? reqs[i].name : a.token;
        a.info.name = reqs[i].name;
        a.err = reqs[i].err;
        log += String(i ? " " : "") + resOf(a) + "/" + a.token + "=" + String((unsigned)a.got[0].size());
    }
    Serial.printf("[Stream] read %s in %lu ms\n", log.c_str(), (unsigned long)(millis() - t0));
    return true;
}

void loadCached(std::vector<Wanted>& want, uint32_t now, std::vector<bool>& fresh) {
    fresh.assign(want.size(), false);
    std::vector<size_t> slot(want.size());
    std::vector<Wanted> ask;
    std::vector<size_t> askSlot;
    for (size_t i = 0; i < want.size(); i++) {
        const Wanted& w = want[i];
        if (!strcmp(resOf(w), "1")) {  // T192: M1 comes from the live stream only - never a connection a minute
            slot[i] = SIZE_MAX;
            continue;
        }
        const String key = w.token + "|" + resOf(w);
        size_t s = 0;
        while (s < gCache.size() && gCache[s].key != key) s++;
        if (s == gCache.size()) {
            gCache.emplace_back();
            gCache.back().key = key;
        }
        slot[i] = s;
        Cached& c = gCache[s];
        c.usedAt = now;
        if (std::find(askSlot.begin(), askSlot.end(), s) != askSlot.end()) continue;  // (the other market, shared)
        const uint32_t tfSec = candlecache::resolutionSec(resOf(w));
        const uint16_t n = c.needFull ? w.bars : candlecache::barsToAsk(c.bars, tfSec, now, c.nextTry, w.bars);
        if (!n) continue;
        Wanted a;
        a.token = w.token;
        copyRes(a, w);
        a.bars = n;
        ask.push_back(a);
        askSlot.push_back(s);
    }
    if (!ask.empty()) {
        setStage("market_anticipation: watch");
        if (!streamRead(ask)) loadAll(ask, true);
    }
    for (size_t k = 0; k < ask.size(); k++) {
        Cached& c = gCache[askSlot[k]];
        const Wanted& a = ask[k];
        size_t keep = a.bars;
        for (size_t i = 0; i < want.size(); i++) {
            if (slot[i] == askSlot[k]) keep = std::max<size_t>(keep, want[i].bars), fresh[i] = a.ok;
        }
        if (!a.ok || !a.chosen || a.chosen->empty()) {
            c.err = a.err;
            c.nextTry = 0;  // the next minute again
            continue;
        }
        const uint32_t before = c.bars.empty() ? 0 : c.bars.back().t;
        const bool overlap = candlecache::merge(c.bars, *a.chosen, keep);
        c.needFull = !overlap && a.chosen->size() < keep;  // a bar may be missing in between: the whole window next time
        c.fetchedAt = now;
        c.err = "";
        c.used = a.used;
        c.name = a.name;
        c.info = a.info;
        // nothing newer came (a quiet market, a holiday): not every minute - once a bar of it (5 min at most)
        const uint32_t tfSec = candlecache::resolutionSec(resOf(a));
        c.nextTry = before && c.bars.back().t <= before ? now + std::min<uint32_t>(tfSec, 300) : 0;
    }
    for (size_t i = 0; i < want.size(); i++) {
        Wanted& w = want[i];
        if (slot[i] == SIZE_MAX) {
            double px = 0;
            uint32_t ageMs = 0;
            String name;
            w.ok = tvstream::snapshot(w.token, w.got[0], px, ageMs, &name);
            w.chosen = &w.got[0];
            w.used = w.token;
            w.name = name;
            w.err = w.ok ? String() : String("ไม่มีสตรีมราคาสด");
            fresh[i] = w.ok;
            continue;
        }
        const Cached& c = gCache[slot[i]];
        candlecache::usable(c.bars, candlecache::resolutionSec(resOf(w)), c.fetchedAt, now, w.got[0]);
        w.ok = !w.got[0].empty();
        w.chosen = &w.got[0];
        w.used = c.used.length() ? c.used : w.token;
        w.name = c.name;
        w.info = c.info;
        w.err = w.ok ? String() : (c.err.length() ? c.err : String("ไม่มีข้อมูล"));
    }
    gCache.erase(std::remove_if(gCache.begin(), gCache.end(), [&](const Cached& c) { return c.usedAt + kCacheIdleSec < now; }),
                 gCache.end());
}

struct Scan {
    bool ok = false;
    String err, used, name;
    mkt::Bars closed[wake::kTfCount];
    wake::TfView v[wake::kTfCount];
    uint32_t barT[wake::kTfCount] = {};
    std::vector<wake::Hit> events, states;
    double price = 0, atr = 0;
    int align = 0;
    bool stale = false;
    bool live = false;          // T192: `price` is the stream's, of this second
    bool hasForming = false;    // the M1 bar still forming (the live picture between closes)
    mkt::Bar forming;
    // T217: the daily bars (the AI's picture only - no factor runs on them) and the day's / week's levels
    mkt::Bars d1Closed;
    wake::TfView d1;
    wake::DayLevels day;
};

/** `w`: the symbol's four timeframes (wantSymbol); `inter`: the other market (may be null / not loaded). */
void analyse(Scan& sc, Wanted* w, Wanted* inter, int jobTf, uint32_t now) {
    const Wanted* any = nullptr;
    for (int tf = 0; tf < wake::kTfCount; tf++) {
        if (w[tf].ok && !any) any = &w[tf];
    }
    if (!any || !w[jobTf].ok) {
        sc.err = "ดึงแท่งเทียนไม่ได้: " + (w[jobTf].err.length() ? w[jobTf].err : String("ไม่มีข้อมูล"));
        return;
    }
    sc.used = any->used;
    sc.name = any->name;
    const int fastTf = w[wake::M1].ok ? (int)wake::M1 : (w[wake::M5].ok ? (int)wake::M5 : jobTf);
    const Wanted& fast = w[fastTf];
    if (w[wake::M1].ok && now && w[wake::M1].chosen->back().t + 60 > now) {
        sc.forming = w[wake::M1].chosen->back();
        sc.hasForming = true;
    }
    sc.price = fast.chosen->back().c;  // the price now: the bar still forming
    sc.stale = wake::staleMarket(fast.chosen->back().t, wake::tfSeconds(fastTf), now);
    const uint64_t enabled = wake::kAllFactors & ~gS.cfg.disabled;
    std::vector<wake::Hit> hits;
    for (int tf = 0; tf < wake::kTfCount; tf++) {
        if (!w[tf].ok) continue;
        wake::closedBars(*w[tf].chosen, wake::tfSeconds(tf), now, sc.closed[tf]);
        wake::scanTf(sc.closed[tf], tf, enabled, sc.v[tf], hits);
        sc.barT[tf] = sc.v[tf].barT;
        w[tf].got[0].clear(), w[tf].got[1].clear(), w[tf].got[2].clear();  // (only the closed copy is used from here)
        vTaskDelay(1);
    }
    if (!sc.v[jobTf].ok) {
        sc.err = "แท่งเทียนไม่พอสำหรับไทม์เฟรมนี้ (ต้อง 60 แท่งขึ้นไป)";
        return;
    }
    Wanted& dw = w[kD1Slot];  // T217: the daily picture and the day's / week's levels
    if (dw.ok && dw.chosen && !dw.chosen->empty()) {
        const uint32_t last = dw.chosen->back().t;  // today's bar while it forms (TradingView: the session's open)
        const uint32_t dayStart = now && last <= now && now < last + 86400u ? last : 0;
        wake::closedBars(*dw.chosen, 86400u, now, sc.d1Closed);
        std::vector<wake::Hit> none;
        wake::scanTf(sc.d1Closed, wake::H4, 0, sc.d1, none);  // (no factor enabled: the picture only)
        sc.day = wake::dayLevels(sc.d1Closed, dayStart, now);
        wake::addToday(sc.day, sc.closed[wake::M5]);
        wake::addToday(sc.day, sc.closed[wake::M1]);
        if (sc.hasForming) wake::addToday(sc.day, sc.forming.h), wake::addToday(sc.day, sc.forming.l);
        dw.got[0].clear(), dw.got[1].clear(), dw.got[2].clear();
    }
    mkt::Bars interClosed;
    if (inter && inter->ok) wake::closedBars(*inter->chosen, 3600, now, interClosed);
    wake::scanFixed(sc.v, jobTf, sc.used.c_str(), now, interClosed, enabled, (uint32_t)gS.cfg.checkMinutes * 60, hits);
    for (const wake::Hit& h : hits) {
        if (!sc.v[h.tf].ok) continue;
        (wake::info(h.factor).kind == wake::Kind::Event ? sc.events : sc.states).push_back(h);
    }
    // the biggest timeframe first: the AI reads the context before the timing
    auto bigFirst = [](const wake::Hit& a, const wake::Hit& b) { return a.tf > b.tf; };
    std::stable_sort(sc.events.begin(), sc.events.end(), bigFirst);
    std::stable_sort(sc.states.begin(), sc.states.end(), bigFirst);
    sc.atr = sc.v[jobTf].atr;
    sc.align = wake::htfAlignment(sc.v);
    sc.ok = true;
}

/** T192: the bars still forming, built from the stream's M1 bars - what a person watching the chart sees between
 *  the closes. For the AI's eyes only: nothing is triggered from a candle that has not closed. */
std::string liveLines(const Scan& sc, uint32_t now) {
    if (!sc.live || !sc.v[wake::M1].n || !now) return "";
    const mkt::Bars& closed = sc.closed[wake::M1];
    mkt::Bars m1(closed.end() - std::min<size_t>(closed.size(), 260), closed.end());
    if (sc.hasForming) m1.push_back(sc.forming);
    std::string s = "ราคาสด " + wake::px(sc.price) + "\n";
    char b[240];
    for (int tf = wake::H4; tf >= wake::M5; tf--) {
        if (!sc.v[tf].ok || sc.closed[tf].empty()) continue;
        const uint32_t len = wake::tfSeconds(tf), open = sc.closed[tf].back().t + len;
        mkt::Bar f;
        uint32_t el = 0;
        if (now >= open + len || !livewatch::formingBar(m1, open, now, f, el)) continue;
        const double a = sc.v[tf].atr;
        snprintf(b, sizeof(b), "• %s แท่งปัจจุบัน (ผ่านไป %u จาก %u นาที): เปิด %s สูง %s ต่ำ %s ตอนนี้ %s (%+.1f ATR จากราคาเปิดแท่ง)\n",
                 wake::tfLabel(tf), (unsigned)(el / 60), (unsigned)(len / 60), wake::px(f.o).c_str(), wake::px(f.h).c_str(),
                 wake::px(f.l).c_str(), wake::px(f.c).c_str(), a > 0 ? (f.c - f.o) / a : 0.0);
        s += b;
    }
    return s;
}

std::string eventLine(const wake::Hit& e, int jobTf, uint32_t agoSec = 0) {
    std::string s = "• [";
    s += wake::info(e.factor).group == wake::Group::Live ? "สด" : wake::tfLabel(e.tf);
    s += "] ";
    s += e.what;
    if (e.dir) s += std::string(" → ชี้ ") + wake::dirWord(e.dir);
    if (agoSec) s += " (เกิดเมื่อ " + std::to_string(std::max<uint32_t>(1, agoSec / 60)) + " นาทีก่อน)";
    s += std::string("  (") + wake::info(e.factor).id + " · สถิติ " + wake::tfLabel(e.tf) + ": " + wake::describeStat(gS.learn, e.factor, e.tf);
    const wake::TfVerdict tv = wake::tfVerdict(gS.learn, e.factor, e.tf, jobTf);
    if (tv == wake::TfVerdict::Demoted) s += " · สถิติบน TF นี้ไม่ดี";
    if (tv == wake::TfVerdict::Promoted) s += " · สถิติบน TF นี้ดี";
    return s + ")\n";
}

std::string stateLines(const Scan& sc, int jobTf) {
    std::string s;
    size_t n = 0;
    for (const wake::Hit& h : sc.states) {
        if (!wake::isDefaultWakeTf(h.factor, h.tf, jobTf) || n++ >= kMaxStateLines) continue;
        s += std::string("• [") + wake::tfLabel(h.tf) + "] " + h.what + (h.dir ? std::string(" (") + wake::dirWord(h.dir) + ")" : "") + "\n";
    }
    return s;
}

// ---------------------------------------------------------------- asking the AI

// ---------------------------------------------------------------- T192: the judge on the Gemini Live model

struct TokenUse {
    uint32_t at, tokens;
};
std::vector<TokenUse> gTokenUse;  // the Live judge's tokens of the last minute (web task)
uint32_t gLiveDownUntil = 0;      // (epoch) it failed three times running: the text model, with its budgets, until then
int gLiveFails = 0;

uint32_t liveTokensLastMinute(uint32_t now) {
    gTokenUse.erase(std::remove_if(gTokenUse.begin(), gTokenUse.end(), [&](const TokenUse& t) { return now > t.at + 60; }), gTokenUse.end());
    uint32_t sum = 0;
    for (const TokenUse& t : gTokenUse) sum += t.tokens;
    return sum;
}
bool liveJudgeNow(uint32_t now) { return gS.cfg.liveJudge && now >= gLiveDownUntil; }

/**
 * One question to the Live model over its websocket (BidiGenerateContent). The Live models speak - a TEXT response is
 * refused ("The requested combination of response modalities (TEXT) is not supported", tried on gemini-3.8-live) - so
 * the verdict comes as a function call: `submit_view` with the seven fields, turned into the seven lines the text
 * model writes (one parser for both). The connection is closed as soon as the call has come: nothing is kept between
 * wakes, a wake costs one prompt's tokens (this model's limit is tokens a minute, not requests).
 * 200 = the verdict's seven lines in `text`; < 0 = no answer.
 */
int askLive(const std::string& prompt, PsString& text, uint32_t& tokens) {
    const SettingsData cfg = gSettings.get();
    if (!cfg.apiKey[0]) return -20;
    const uint8_t quickModel = (cfg.model == (uint8_t)LiveModel::Live4 || cfg.model == (uint8_t)LiveModel::Live4Thinking)
                                   ? (uint8_t)LiveModel::Live4
                                   : (uint8_t)LiveModel::Live38;
    const char* model = liveModelId(quickModel);  // quick non-thinking read (4 Live or 3.8 Live)
    const uint32_t t0 = millis();
    text.clear();
    tokens = 0;
    WiFiClientSecure tls;
    String err;
    const String headers = String("x-goog-api-key: ") + cfg.apiKey + "\r\n";
    if (!tvws::openTo(tls, GEMINI_HOST, GEMINI_WS_PATH, GOOGLE_ROOT_CA_PEM, headers.c_str(), err, 10000)) {
        Serial.printf("[Antic] %s (live): %s\n", model, err.c_str());
        return -2;
    }
    auto sendJson = [&](JsonDocument& doc) {
        PsString body;
        body.resize(measureJson(doc) + 1);
        body.resize(serializeJson(doc, &body[0], body.size()));
        return tvws::sendText(tls, body.data(), body.size());
    };
    {
        JsonDocument doc(JsonPsramAllocator::instance());
        JsonObject setup = doc["setup"].to<JsonObject>();
        setup["model"] = String("models/") + model;
        JsonObject gen = setup["generationConfig"].to<JsonObject>();
        gen["responseModalities"].to<JsonArray>().add("AUDIO");
        gen["temperature"] = 0.0;
        setup["systemInstruction"]["parts"][0]["text"] =
            "คุณคือนักวิเคราะห์เทคนิค วิเคราะห์จากข้อมูลที่ระบบคำนวณให้เท่านั้น ห้ามแต่งตัวเลข ราคา ข่าว หรืออินดิเคเตอร์ที่ไม่มีในข้อมูล "
            "ห้ามรับประกันผลกำไร ส่งคำตอบด้วยการเรียกฟังก์ชัน submit_view หนึ่งครั้งเท่านั้น ห้ามพูดออกเสียง ข้อความในฟังก์ชันเป็นภาษาไทย";
        setup["outputAudioTranscription"].to<JsonObject>();  // (what it said instead, for the log, when it does not call)
        JsonObject fn = setup["tools"].to<JsonArray>().add<JsonObject>()["functionDeclarations"].to<JsonArray>().add<JsonObject>();
        fn["name"] = "submit_view";
        fn["description"] = "ส่งผลการวิเคราะห์ของคุณ (เรียกครั้งเดียว)";
        JsonObject params = fn["parameters"].to<JsonObject>();
        params["type"] = "OBJECT";
        JsonObject props = params["properties"].to<JsonObject>();
        auto prop = [&](const char* name, const char* type, const char* a = nullptr, const char* b = nullptr, const char* c = nullptr) {
            JsonObject p = props[name].to<JsonObject>();
            p["type"] = type;
            if (!a) return;
            JsonArray e = p["enum"].to<JsonArray>();
            e.add(a), e.add(b);
            if (c) e.add(c);
        };
        prop("decision", "STRING", "NOTIFY", "SKIP");
        prop("bias", "STRING", "BUY", "SELL", "NEUTRAL");
        prop("level_sl", "NUMBER");
        prop("level_tp", "NUMBER");
        prop("confidence", "INTEGER");
        prop("reason_th", "STRING");
        prop("summary_th", "STRING");
        JsonArray req = params["required"].to<JsonArray>();
        for (const char* r : {"decision", "bias", "confidence", "reason_th", "summary_th"}) req.add(r);
        sendJson(doc);
    }
    PsString msg, said;
    String closed;
    bool sent = false, done = false, called = false;
    const uint32_t deadline = millis() + 40000;
    while (!done && tvws::read(tls, msg, deadline, &closed)) {
        JsonDocument d(JsonPsramAllocator::instance());
        if (deserializeJson(d, msg.data(), msg.size())) continue;
        if (!sent && !d["setupComplete"].isNull()) {
            JsonDocument doc(JsonPsramAllocator::instance());
            JsonObject cc = doc["clientContent"].to<JsonObject>();
            JsonObject turn = cc["turns"].to<JsonArray>().add<JsonObject>();
            turn["role"] = "user";
            turn["parts"].to<JsonArray>().add<JsonObject>()["text"] = prompt.c_str();
            cc["turnComplete"] = true;
            sent = sendJson(doc);
            if (!sent) break;
            continue;
        }
        for (JsonObjectConst call : d["toolCall"]["functionCalls"].as<JsonArrayConst>()) {
            if (strcmp(call["name"] | "", "submit_view") != 0) continue;
            JsonObjectConst a = call["args"];
            char b[96];
            text = "DECISION: ";
            text += a["decision"] | "SKIP";
            text += "\nBIAS: ";
            text += a["bias"] | "NEUTRAL";
            snprintf(b, sizeof(b), "\nLEVEL_SL: %.6f\nLEVEL_TP: %.6f\nCONFIDENCE: %d\nREASON_TH: ", a["level_sl"] | 0.0, a["level_tp"] | 0.0,
                     a["confidence"] | 0);
            text += b;
            text += a["reason_th"] | "";
            text += "\nSUMMARY_TH: ";
            text += a["summary_th"] | (a["reason_th"] | "");
            text += "\n";
            called = done = true;
        }
        JsonObjectConst sc = d["serverContent"];
        if (const char* t = sc["outputTranscription"]["text"]) said += t;
        const uint32_t used = d["usageMetadata"]["totalTokenCount"] | 0u;
        if (used) tokens = used;
        if (sc["turnComplete"] | false) done = true;
    }
    tvws::close(tls);
    Serial.printf("[Antic] %s (live) -> %s in %lu ms (%u B asked, %u tokens)%s%s\n", model,
                  called ? "verdict" : (done ? "no function call" : (sent ? "no answer" : "setup refused")), (unsigned long)(millis() - t0),
                  (unsigned)prompt.size(), (unsigned)tokens, closed.length() ? " - " : "", closed.c_str());
    if (!called && !said.empty()) Serial.printf("[Antic] it said instead: %.200s\n", said.c_str());
    if (!called) return done ? -21 : (sent ? -22 : -23);
    return 200;
}

/** generateContent on the text model of the settings, the other one when it does not answer. <0 / HTTP code. */
int askModel(const std::string& prompt, PsString& text) {
    const SettingsData cfg = gSettings.get();
    if (!cfg.apiKey[0]) return -20;
    PsString body;
    {
        JsonDocument doc(JsonPsramAllocator::instance());
        doc["systemInstruction"]["parts"][0]["text"] = wake::kSystemPrompt;
        JsonObject content = doc["contents"].to<JsonArray>().add<JsonObject>();
        content["role"] = "user";
        content["parts"][0]["text"] = prompt.c_str();
        JsonObject gen = doc["generationConfig"].to<JsonObject>();
        gen["temperature"] = 0.0;
        gen["maxOutputTokens"] = 4096;
        body.resize(measureJson(doc) + 1);
        body.resize(serializeJson(doc, &body[0], body.size()));
    }
    int code = -1;
    for (int k = 0; k < 2; k++) {
        const char* model = textModelId((uint8_t)((cfg.textModel + k) % 2));
        const uint32_t t0 = millis();
        WiFiClientSecure tls;
        tls.setCACert(GOOGLE_ROOT_CA_PEM);
        tls.setHandshakeTimeout(kTlsHandshakeSec);
        tls.setTimeout(15);
        HTTPClient http;
        if (!http.begin(tls, String("https://generativelanguage.googleapis.com/v1beta/models/") + model + ":generateContent")) return -2;
        http.setTimeout(15000);
        http.addHeader("Content-Type", "application/json");
        http.addHeader("x-goog-api-key", cfg.apiKey);
        code = http.POST((uint8_t*)body.data(), body.size());
        text.clear();
        if (code == 200) {
            const String resp = http.getString();
            JsonDocument doc(JsonPsramAllocator::instance());
            if (!deserializeJson(doc, resp)) {
                for (JsonObjectConst part : doc["candidates"][0]["content"]["parts"].as<JsonArrayConst>()) {
                    if (part["thought"] | false) continue;
                    if (const char* t = part["text"]) text += t;
                }
            }
        }
        http.end();
        Serial.printf("[Antic] %s -> HTTP %d in %lu ms (%u B asked, %u B answered)\n", model, code, (unsigned long)(millis() - t0),
                      (unsigned)body.size(), (unsigned)text.size());
        if (code == 200 && !text.empty()) return 200;
    }
    return code == 200 ? -21 : code;
}

/** The AI's last views on this symbol (24 h, 4 at most), each with its result or where it stands now.
 *  T217: `record` = its finished alerts' results, 24 hours and 30 days (wake::recordLines). */
std::string previousViews(const String& sym, double price, uint32_t now, std::string* record = nullptr) {
    AnticLock lock;
    JsonDocument d(JsonPsramAllocator::instance());
    const bool have = jsonfile::load(pathOf("antic_views.json").c_str(), d);
    JsonArrayConst a = d["views"];
    std::string s;
    int n = 0;
    std::vector<wake::View> done;  // (finished, the last 24 hours)
    for (int i = (int)a.size() - 1; have && i >= 0; i--) {
        JsonObjectConst o = a[i];
        if (sym != (o["sym"] | "") || (o["t"] | 0u) + 86400u < now) continue;
        wake::View v = viewFromJson(o);
        if (n < 4) s += wake::describeView(v, price, now) + "\n", n++;
        if (!wake::finishedTrade(v)) continue;
        std::string().swap(v.reason);  // T218: the record does not use it (~300 bytes of internal RAM each, ~100 a day)
        done.push_back(std::move(v));
    }
    if (record) *record = wake::recordLines(done, sym.c_str(), now, trackOf(sym, now));
    return s;
}

/** The prompt for these events -> the AI's answer with the system's rules applied. False = no usable answer.
 *  `record` (may be null): the record lines it was shown (T217, for the audit). */
bool judge(const Scan& sc, int jobTf, const std::string& events, int eventCount, uint32_t now, wake::Verdict& v, String& err,
           std::string* record = nullptr) {
    wake::PromptInput in;
    in.name = sc.name.c_str();
    in.symbol = sc.used.c_str();
    in.jobTf = jobTf;
    in.price = sc.price;
    in.atr = sc.atr;
    in.timeLine = wake::timeLine(now);
    in.events = events;
    in.eventCount = eventCount;
    in.states = stateLines(sc, jobTf);
    in.prevViews = previousViews(sc.used, sc.price, now, &in.record);
    in.digest = wake::digest(sc.v, &sc.d1);
    in.daily = wake::dayLine(sc.day, sc.price, sc.atr, wake::tfLabel(jobTf));
    in.live = liveLines(sc, now);
    in.trends = wake::trendLine(sc.v, &sc.d1);
    in.align = sc.align;
    if (record) *record = in.record;
    setStage("market_anticipation: AI");
    PsString text;
    int code = -1;
    if (liveJudgeNow(now)) {  // T192: the Live model first (no request quota); the text model when it does not answer
        in.viaFunction = true;
        const std::string prompt = wake::buildPrompt(in);
        uint32_t tokens = 0;
        code = askLive(prompt, text, tokens);
        if (code == 200) {
            gLiveFails = 0;
            // (closed before the usage report comes: Thai is ~3 bytes a character, about a token each or less)
            gTokenUse.push_back({now, tokens ? tokens : (uint32_t)(prompt.size() / 2)});
        } else if (code != -20 && ++gLiveFails >= 3) {
            gLiveFails = 0;
            gLiveDownUntil = now + 600;
            Serial.println("[Antic] the Live judge failed 3 times: the text model (with its budgets) for 10 minutes");
        }
    }
    if (code != 200) {
        in.viaFunction = false;
        code = askModel(wake::buildPrompt(in), text);
    }
    if (code != 200) {
        err = code == -20 ? String("ยังไม่ได้ตั้ง API key") : "โมเดลไม่ตอบ (HTTP " + String(code) + ")";
        return false;
    }
    if (!wake::parseVerdict(text.c_str(), v)) {
        Serial.printf("[Antic] answer not in the seven-line form: %.160s\n", text.c_str());
        err = "คำตอบของโมเดลไม่ตรงรูปแบบ";
        return false;
    }
    wake::applyRules(v, sc.price, sc.atr, sc.align);
    return true;
}

/** T225: a planned trade in USD with the account's lot, spread and leverage (nothing when the symbol is not counted). */
void moneyJson(const char* sym, double price, double sl, double tp, JsonObject parent) {
    const anticmoney::Account& acct = gS.cfg.acct;
    const anticmoney::Spec sp = anticmoney::specOf(sym);
    const anticmoney::Plan m = anticmoney::plan(sp, acct, price, sl, tp);
    if (!m.ok) {
        parent["money_note"] = "คำนวณเป็นเงินไม่ได้: ไม่รู้ขนาดสัญญา/ไม่ได้อ้างอิง USD สำหรับสินทรัพย์นี้ (บอกเป็น R)";
        return;
    }
    JsonObject o = parent["money"].to<JsonObject>();
    o["account"] = anticmoney::accountLine(acct).c_str();
    if (sl > 0) o["loss_at_sl_usd"] = round(m.risk * 100) / 100;
    if (tp > 0) o["profit_at_tp_usd"] = round(m.reward * 100) / 100;
    o["spread_cost_usd"] = round(m.spread * 100) / 100;
    o["margin_usd"] = round(m.margin * 100) / 100;
    if (sl > 0) o["risk_pct_of_balance"] = round(m.riskPct * 100) / 100;
    o["usd_per_1R"] = sl > 0 ? round((m.risk - m.spread) * 100) / 100 : 0;
}

void verdictJson(const wake::Verdict& v, double price, JsonObject o, const char* sym = "") {
    o["decision"] = v.notify ? "NOTIFY" : "SKIP";
    o["bias"] = wake::dirWord(v.bias);
    if (v.sl > 0) o["stop"] = sig6(v.sl);
    if (v.tp > 0) o["target"] = sig6(v.tp);
    if (v.rr(price) > 0) o["reward_to_risk"] = round(v.rr(price) * 100) / 100;
    if (v.bias && (v.sl > 0 || v.tp > 0)) moneyJson(sym, price, v.sl, v.tp, o);
    if (v.confidence >= 0) o["confidence_pct"] = v.confidence;
    o["reason"] = v.reason;
    o["summary"] = v.summary;
}

// ---------------------------------------------------------------- T216: the audit of each wake (antic_audit/)
// The user (2026-11-17), after the S3's gold SELLs were checked against the candles: antic_views.json keeps only the
// AI's one-line reason, so "the resistance it sold at" could not be checked. Each wake now adds one JSON line to
// <agent dir>/antic_audit/YYYY-MM-DD.jsonl: the events that woke the AI (as it read them), every timeframe's trend /
// zone / levels it was shown, which shown level the stop and target sit on, the full reason + summary, and what the
// system changed. Joined with antic_views.json by "t" (tools on the PC: esp32-test-shots/antic_audit.py).

constexpr int kAuditDays = 30;  // one file a day (a busy day: ~300 wakes, 1-2 MB)

/** "" = no SD card: the audit needs room the internal flash does not have. */
String auditDir() { return gS.dir.startsWith("/sdcard") ? gS.dir + "/antic_audit" : String(); }

void auditDay(uint32_t t, char* out, size_t n) {
    const time_t lt = (time_t)t + TIME_UTC_OFFSET_SEC;
    struct tm g {};
    gmtime_r(&lt, &g);
    snprintf(out, n, "%04d-%02d-%02d", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday);
}

void auditPrune(const String& dir, uint32_t now) {
    char cut[16];
    auditDay(now - kAuditDays * 86400u, cut, sizeof(cut));
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    std::vector<String> old;
    while (dirent* e = readdir(d)) {
        const String n = e->d_name;
        if (n.endsWith(".jsonl") && n.substring(0, 10) < String(cut)) old.push_back(dir + "/" + n);
    }
    closedir(d);
    for (const String& p : old) remove(p.c_str());
}

void auditWake(const Scan& sc, const Job& j, const std::string& lines, int count, const wake::Verdict& v, uint32_t now,
               const std::string& record) {
    const String dir = auditDir();
    if (!dir.length()) return;
    static char lastDay[16] = "";
    char day[16];
    auditDay(now, day, sizeof(day));
    if (strcmp(day, lastDay) != 0) {  // (the first wake of a day: the folder, and the files past kAuditDays go)
        mkdir(dir.c_str(), 0775);
        auditPrune(dir, now);
        strlcpy(lastDay, day, sizeof(lastDay));
    }
    JsonDocument d(JsonPsramAllocator::instance());
    d["t"] = now;
    d["sym"] = j.sym;
    d["tf"] = wake::tfLabel(j.tf);
    d["px"] = sig6(sc.price);
    d["live"] = sc.live;  // the stream's price of that second (else the last M1 close)
    d["atr"] = sig6(sc.atr);
    d["al"] = sc.align;   // H4 / H1 / M15 lined up: 1 up, -1 down, 0 not
    d["tr"] = wake::trendLine(sc.v, &sc.d1);
    d["dec"] = v.notify ? "NOTIFY" : "SKIP";
    d["b"] = v.bias;
    d["c"] = v.confidence;
    if (v.sl > 0) d["sl"] = sig6(v.sl);
    if (v.tp > 0) d["tp"] = sig6(v.tp);
    if (v.rr(sc.price) > 0) d["rr"] = round(v.rr(sc.price) * 100) / 100;
    auto at = [&](const char* key, double level) {  // the shown level nearest to it
        const wake::NearLevel n = wake::nearestLevel(sc.v, level, sc.atr, &sc.d1, &sc.day);
        if (n.tf < 0) return;
        JsonObject o = d[key].to<JsonObject>();
        o["tf"] = n.tfName();
        o["k"] = n.kind;
        o["p"] = sig6(n.price);
        o["atr"] = round(n.distAtr * 100) / 100;
    };
    at("pxAt", sc.price);
    if (v.sl > 0) at("slAt", v.sl);
    if (v.tp > 0) at("tpAt", v.tp);
    d["n"] = count;
    JsonArray ev = d["ev"].to<JsonArray>();
    for (size_t s = 0; s < lines.size();) {
        size_t e = lines.find('\n', s);
        if (e == std::string::npos) e = lines.size();
        if (e > s) ev.add(wake::clip(lines.substr(s, e - s), 320));
        s = e + 1;
    }
    if (sc.day.prevDay || sc.day.today) {  // T217: the day's / week's levels the AI was shown
        JsonObject o = d["day"].to<JsonObject>();
        if (sc.day.today) o["dH"] = sig6(sc.day.dh), o["dL"] = sig6(sc.day.dl);
        if (sc.day.today && sc.day.dh > sc.day.dl) o["pos"] = (int)lround((sc.price - sc.day.dl) / (sc.day.dh - sc.day.dl) * 100);
        if (sc.day.prevDay) o["PDH"] = sig6(sc.day.pdh), o["PDL"] = sig6(sc.day.pdl);
        if (sc.day.prevWeek) o["PWH"] = sig6(sc.day.pwh), o["PWL"] = sig6(sc.day.pwl);
    }
    JsonArray tfs = d["tfs"].to<JsonArray>();
    for (int tf = wake::kNearD1; tf >= wake::M1; tf--) {  // (kNearD1 = the daily bars, T217)
        const wake::TfView& x = tf == wake::kNearD1 ? sc.d1 : sc.v[tf];
        if (!x.ok) continue;
        JsonObject o = tfs.add<JsonObject>();
        o["tf"] = tf == wake::kNearD1 ? "D1" : wake::tfLabel(tf);
        o["tr"] = x.trend;
        o["z"] = (int)lround(x.zonePct);  // 0 = the cheapest of the range, 100 = the dearest
        o["c"] = sig6(x.close);
        if (!isnan(x.rsi)) o["rsi"] = (int)lround(x.rsi);
        if (!isnan(x.adx)) o["adx"] = (int)lround(x.adx);
        o["atr"] = sig6(x.atr);
        o["ema"] = isnan(x.e200) ? "-"
                   : (x.close > x.e20 && x.e20 > x.e50 && x.e50 > x.e200 ? "up"
                      : (x.close < x.e20 && x.e20 < x.e50 && x.e50 < x.e200 ? "down" : (x.close > x.e200 ? "above200" : "below200")));
        if (x.lastEvent != smc::Event::None) {
            char b[64];
            snprintf(b, sizeof(b), "%s %s %d", smc::eventName(x.lastEvent), x.lastSide > 0 ? "up" : "down", x.lastAgo);
            o["last"] = b;
        }
        auto pair = [&](const char* key, const mkt::Level* l) {
            if (!l[0].touches) return;
            JsonArray a = o[key].to<JsonArray>();
            a.add(sig6(l[0].price));
            if (l[1].touches) a.add(sig6(l[1].price));
        };
        pair("S", x.lv.support);
        pair("R", x.lv.resistance);
        auto block = [&](const char* key, const double* b) {  // bottom, top
            if (!b[1]) return;
            JsonArray a = o[key].to<JsonArray>();
            a.add(sig6(b[0]));
            a.add(sig6(b[1]));
        };
        block("OBb", x.obBull);
        block("OBs", x.obBear);
        if (x.squeeze) o["sq"] = true;
    }
    if (!record.empty()) d["rec"] = wake::clip(record, 900);  // T217: its own results as it read them (24 h / 30 days)
    d["why"] = wake::clip(v.reason, 900);  // (with what the system changed: "ระบบไม่แจ้ง..." / "ระบบปรับ SL...")
    d["sum"] = wake::clip(v.summary, 900);
    PsString line;
    line.resize(measureJson(d) + 2);
    line.resize(serializeJson(d, &line[0], line.size()));
    line += '\n';
    const String path = dir + "/" + day + ".jsonl";
    if (FILE* f = fopen(path.c_str(), "a")) {
        fwrite(line.data(), 1, line.size(), f);
        fclose(f);
    } else {
        Serial.printf("[Antic] audit: cannot write %s\n", path.c_str());
    }
}

/** What the board says for a NOTIFY. */
String notifyText(const Job& j, const wake::Verdict& v, double price) {
    String m = "คาดการณ์ล่วงหน้า " + j.name + " " + wake::tfLabel(j.tf) + ": ";
    if (v.bias) {
        char b[200];
        snprintf(b, sizeof(b), "มุมมอง %s ที่ %s · SL %s · TP %s · RR 1:%.2f", wake::dirWord(v.bias), wake::px(price).c_str(),
                 wake::px(v.sl).c_str(), wake::px(v.tp).c_str(), v.rr(price));
        m += b;
        const anticmoney::Plan pl = anticmoney::plan(anticmoney::specOf(j.sym.c_str()), gS.cfg.acct, price, v.sl, v.tp);
        if (pl.ok && v.sl > 0 && v.tp > 0) {  // T225
            snprintf(b, sizeof(b), " · lot %.2f: ชน SL เสีย $%.2f / ชน TP ได้ $%.2f", gS.cfg.acct.lot, pl.risk, pl.reward);
            m += b;
        }
        if (v.confidence >= 0) m += " · มั่นใจ " + String(v.confidence) + "%";
        m += " — ";
    }
    m += v.summary.c_str();
    return m;
}

/** T190: the pop-up card for a NOTIFY - the order, the confidence, entry / TP / SL and the AI's short summary only. */
void fillSignalCard(SignalCardData& s, const Job& j, const wake::Verdict& v, double price, uint32_t now) {
    s = SignalCardData();
    copyStr(s.name, sizeof(s.name), (j.name.length() ? j.name : j.sym).c_str());
    copyStr(s.symbol, sizeof(s.symbol), j.sym.c_str());
    copyStr(s.timeframe, sizeof(s.timeframe), wake::tfLabel(j.tf));
    s.bias = (int8_t)v.bias;
    s.confidence = (int8_t)(v.confidence < 0 ? -1 : std::min(100, v.confidence));
    copyStr(s.entry, sizeof(s.entry), wake::px(price).c_str());
    copyStr(s.tp, sizeof(s.tp), wake::px(v.tp).c_str());
    copyStr(s.sl, sizeof(s.sl), wake::px(v.sl).c_str());
    if (price > 0) {
        s.tpPct = (float)((v.tp - price) / price * 100.0);
        s.slPct = (float)((v.sl - price) / price * 100.0);
    }
    s.rr = (float)v.rr(price);
    std::string sum = v.summary.empty() ? v.reason : v.summary;
    const size_t note = sum.find(" (ระบบ");  // enforceStopDistance's note: the card shows the SL it set already
    if (note != std::string::npos) sum.resize(note);
    copyStr(s.summary, sizeof(s.summary), wake::clip(sum, 280).c_str());
    s.epoch = now;
}

// ---------------------------------------------------------------- after a scan: learning + the views' results

void learnFrom(Job& j, Scan& sc, const std::vector<wake::Hit>& fresh) {
    const uint32_t hash = wake::symHash(j.sym.c_str());
    auto pendAdd = [&](const wake::Hit& h) {
        const wake::TfView& x = sc.v[h.tf];
        if (!h.dir || !(x.atr > 0)) return;
        wake::addPending(gS.pend, {h.factor, h.tf, h.dir, x.barT, x.close, x.atr, hash}, kMaxPending);
        gS.learnDirty = true;
    };
    for (const wake::Hit& h : fresh) pendAdd(h);
    // a state counts once, when it starts
    std::vector<uint32_t> now;
    for (const wake::Hit& h : sc.states) {
        if (h.tf == wake::M1) continue;  // T192: a state on M1 starts and stops by the minute (EQ_POOL_FORMED: 118 in 4 h)
        const uint32_t k = wake::stateKey(h);
        now.push_back(k);
        if (std::find(j.st.activeStates.begin(), j.st.activeStates.end(), k) == j.st.activeStates.end()) pendAdd(h);
    }
    if (j.st.activeStates != now) j.st.activeStates = now, gS.dirty = true;
    for (int tf = 0; tf < wake::kTfCount; tf++) {
        if (sc.v[tf].ok && wake::resolvePending(gS.pend, gS.learn, hash, tf, sc.closed[tf]) > 0) gS.learnDirty = true;
    }
}

void resolveViews(const Scan& sc) {
    AnticLock lock;
    if (!gS.viewsMayBeOpen) return;
    JsonDocument d(JsonPsramAllocator::instance());
    if (!jsonfile::load(pathOf("antic_views.json").c_str(), d)) {
        gS.viewsMayBeOpen = false;
        return;
    }
    bool changed = false;
    int open = 0;
    std::vector<wake::View> finished;  // T217: counted in the 30-day record
    for (JsonObject o : d["views"].as<JsonArray>()) {
        if ((o["st"] | 0) != 0) continue;
        open++;
        if (sc.used != (o["sym"] | "")) continue;
        wake::View v = viewFromJson(o);
        if (!sc.v[v.tf].ok) continue;
        if (wake::evaluateView(v, sc.closed[v.tf], wake::tfSeconds(v.tf), sc.v[wake::M1].n ? sc.closed[wake::M1] : (v.tf == wake::M5 ? mkt::Bars() : sc.closed[wake::M5]))) {
            if (v.notify) {
                Serial.printf("[Antic] %s %s @%s -> %s %+.2fR (%d bars)\n", v.name.c_str(), wake::dirWord(v.bias), wake::px(v.px).c_str(),
                              v.status == wake::ViewStatus::Tp ? "TP" : (v.status == wake::ViewStatus::Sl ? "SL" : "closed"), v.r, v.bars);
            }
            viewToJson(v, o);
            if (wake::finishedTrade(v)) finished.push_back(v);
            changed = true;
            open--;
        }
    }
    if (changed) saveViews(d);
    if (!finished.empty()) trackCount(finished, epochNow());
    if (!open) gS.viewsMayBeOpen = false;
}

// ---------------------------------------------------------------- T192: the live stream between the closes

// what a level the stream watches is (tvstream::Level::kind; a key level's id = its timeframe)
enum : uint8_t { kLvTp = 1, kLvSl, kLvResistance, kLvSupport, kLvSupply, kLvDemand, kLvRangeHigh, kLvRangeLow, kLvPdh, kLvPdl, kLvPwh, kLvPwl };

struct LiveHit {
    String sym;
    wake::Hit hit;
    uint32_t at = 0;
};
std::vector<LiveHit> gLiveHits;  // (web task) told by the stream, waiting for the check that wakes the AI

/** The watched symbols whose market is open are streamed; none = the stream closes its connection. */
void syncStream(uint32_t now) {
    std::vector<String> syms;
    for (const Job& j : gS.jobs) {
        if (now && wake::marketStatus(wake::marketOf(j.sym.c_str()), now).open) syms.push_back(j.sym);
    }
    tvstream::setSymbols(syms);
}

/** After a scan of the symbol: its open views' TP / SL and the chart's key levels for the stream to watch, and the
 *  size of a fast move (one ATR of M5 inside a minute). */
void publishLevels(const Scan& sc, int jobTf) {
    if (!tvstream::connected()) return;
    std::vector<tvstream::Level> lv;
    {
        AnticLock lock;
        JsonDocument d(JsonPsramAllocator::instance());
        if (jsonfile::load(pathOf("antic_views.json").c_str(), d)) {
            for (JsonObjectConst o : d["views"].as<JsonArrayConst>()) {
                if ((o["st"] | 0) != 0 || sc.used != (o["sym"] | "")) continue;
                const wake::View v = viewFromJson(o);
                if (!v.tradable()) continue;
                lv.push_back({v.t, kLvTp, (int8_t)(v.bias > 0 ? 1 : -1), v.tp});
                lv.push_back({v.t, kLvSl, (int8_t)(v.bias > 0 ? -1 : 1), v.sl});
            }
        }
    }
    // key levels: at least a quarter of an ATR away (a level the price sits on is not news), the bigger timeframe's
    // first, the nearest ten
    struct Key {
        double px;
        uint8_t kind, tf;
    };
    std::vector<Key> keys;
    const double gap = sc.atr * 0.25;
    auto addKey = [&](double px, uint8_t kind, int tf) {
        if (!(px > 0) || !(gap > 0) || fabs(px - sc.price) < gap) return;
        for (const Key& k : keys) {
            if (fabs(k.px - px) < gap * 0.5) return;  // the same level seen from a smaller timeframe
        }
        keys.push_back({px, kind, (uint8_t)tf});
    };
    // T217: the previous day's / week's high and low first (the app's PDH_PDL_TOUCH / PWH_PWL_TOUCH)
    if (sc.day.prevDay) addKey(sc.day.pdh, kLvPdh, 0), addKey(sc.day.pdl, kLvPdl, 0);
    if (sc.day.prevWeek) addKey(sc.day.pwh, kLvPwh, 0), addKey(sc.day.pwl, kLvPwl, 0);
    for (int tf = wake::H4; tf >= wake::M15; tf--) {
        const wake::TfView& v = sc.v[tf];
        if (!v.ok) continue;
        for (const mkt::Level& l : v.lv.resistance) {
            if (l.touches) addKey(l.price, kLvResistance, tf);
        }
        for (const mkt::Level& l : v.lv.support) {
            if (l.touches) addKey(l.price, kLvSupport, tf);
        }
        addKey(v.obBear[0], kLvSupply, tf);  // the supply zone's bottom
        addKey(v.obBull[1], kLvDemand, tf);  // the demand zone's top
    }
    const mkt::Bars& b = sc.closed[jobTf];
    if (b.size() >= 20) {
        double hi = b.back().h, lo = b.back().l;
        for (size_t i = b.size() - 20; i < b.size(); i++) hi = std::max(hi, b[i].h), lo = std::min(lo, b[i].l);
        addKey(hi, kLvRangeHigh, jobTf);
        addKey(lo, kLvRangeLow, jobTf);
    }
    std::sort(keys.begin(), keys.end(), [&](const Key& x, const Key& y) { return fabs(x.px - sc.price) < fabs(y.px - sc.price); });
    if (keys.size() > 10) keys.resize(10);
    for (const Key& k : keys) lv.push_back({k.tf, k.kind, (int8_t)(k.px > sc.price ? 1 : -1), k.px});
    tvstream::setLevels(sc.used, lv);
    tvstream::setFastMove(sc.used, sc.v[wake::M5].ok ? sc.v[wake::M5].atr : sc.atr * 0.6, 60, 180);
}

/** The stream saw a told view's TP / SL reached: its result is kept now (not when the bars are next read) and said. */
bool resolveHit(const tvstream::LevelHit& h, uint32_t now, String& message) {
    AnticLock lock;
    JsonDocument d(JsonPsramAllocator::instance());
    if (!jsonfile::load(pathOf("antic_views.json").c_str(), d)) return false;
    for (JsonObject o : d["views"].as<JsonArray>()) {
        if ((o["st"] | 0) != 0 || (o["t"] | 0u) != h.level.id || h.symbol != (o["sym"] | "")) continue;
        wake::View v = viewFromJson(o);
        if (!v.tradable() || !(v.atr > 0)) return false;
        const bool tp = h.level.kind == kLvTp;
        v.status = tp ? wake::ViewStatus::Tp : wake::ViewStatus::Sl;
        v.r = tp ? v.plannedRr() : -1;
        v.move = tp ? fabs(v.tp - v.px) / v.atr : -v.risk() / v.atr;
        const uint32_t tfSec = wake::tfSeconds(v.tf);
        v.bars = std::max(1, std::min(wake::kMaxTrackBars, (int)((now > v.t ? now - v.t : 0) / tfSec) + 1));
        viewToJson(v, o);
        saveViews(d);
        trackCount({v}, now);  // T217
        Serial.printf("[Antic] %s %s @%s -> %s %+.2fR (live, bar %d)\n", v.name.c_str(), wake::dirWord(v.bias), wake::px(v.px).c_str(),
                      tp ? "TP" : "SL", v.r, v.bars);
        if (!v.notify) return false;
        char b[240];
        if (tp) {
            snprintf(b, sizeof(b), "ผลคาดการณ์ %s %s: %s ที่ %s — ราคาถึง TP %s แล้ว (%+.2fR)", v.name.c_str(), wake::tfLabel(v.tf),
                     wake::dirWord(v.bias), wake::px(v.px).c_str(), wake::px(v.tp).c_str(), v.r);
        } else {
            snprintf(b, sizeof(b), "ผลคาดการณ์ %s %s: %s ที่ %s — ราคาชน SL %s แล้ว (-1R)", v.name.c_str(), wake::tfLabel(v.tf),
                     wake::dirWord(v.bias), wake::px(v.px).c_str(), wake::px(v.sl).c_str());
        }
        message += (message.length() ? " · " : "") + String(b);
        return true;
    }
    return false;
}

/** A key level the live price reached -> the event the AI is woken with. */
wake::Hit levelHit(const tvstream::LevelHit& h) {
    static const char* const kName[] = {"", "", "", "แนวต้าน", "แนวรับ", "โซน Supply (Order Block)", "โซน Demand (Order Block)",
                                        "ขอบบนของกรอบ 20 แท่ง", "ขอบล่างของกรอบ 20 แท่ง",
                                        "สูงสุดของเมื่อวาน (PDH)", "ต่ำสุดของเมื่อวาน (PDL)", "สูงสุดของสัปดาห์ก่อน (PWH)", "ต่ำสุดของสัปดาห์ก่อน (PWL)"};
    wake::Hit x;
    x.factor = wake::LIVE_LEVEL;
    x.tf = wake::M1;  // counted (and measured 12 minutes on) with the M1 bars
    x.dir = h.level.side;
    const int tf = std::min(wake::kTfCount - 1, (int)h.level.id);
    const char* name = kName[h.level.kind <= kLvPwl ? h.level.kind : 0];
    if (h.level.kind >= kLvPdh && h.level.kind <= kLvPwl) {  // T217 (no timeframe of its own)
        snprintf(x.what, sizeof(x.what), "ราคาสด%sถึง%s ที่ %s (ราคาตอนนั้น %s)", h.level.side > 0 ? "ขึ้น" : "ลง", name,
                 wake::px(h.level.price).c_str(), wake::px(h.price).c_str());
        return x;
    }
    snprintf(x.what, sizeof(x.what), "ราคาสด%sถึง%sของ %s ที่ %s (ราคาตอนนั้น %s)", h.level.side > 0 ? "ขึ้น" : "ลง", name,
             wake::tfLabel(tf), wake::px(h.level.price).c_str(), wake::px(h.price).c_str());
    return x;
}

Job* findJob(const String& used, const String& token) {
    for (Job& j : gS.jobs) {
        if (j.sym == used || (token.length() && (j.sym == token || wake::matchesSymbol(j.sym.c_str(), j.name.c_str(), token.c_str())))) return &j;
    }
    return nullptr;
}

/** A symbol the model named -> its candles and the scan (a second request for the other market when needed). */
bool scanToken(const String& asked, int jobTf, Scan& sc, JsonDocument& out) {
    if (asked.isEmpty()) {
        setError(out, "ต้องระบุ symbol");
        return false;
    }
    String token = asked;
    {  // the app's names: "BTCUSDT" / "ethusdt" are Binance pairs (the ticker lookup only knows stock exchanges)
        String up = token;
        up.toUpperCase();
        if (up.indexOf(':') < 0 && up.length() > 5 && up.endsWith("USDT")) token = "BINANCE:" + up;
    }
    String knownSym;
    bool hasKnown = false;
    {
        AnticLock lock;
        if (const Job* known = findJob(token, token)) {
            hasKnown = true;
            knownSym = known->sym;
        }
    }
    std::vector<Wanted> want;
    wantSymbol(want, hasKnown ? knownSym : token);
    if (hasKnown) wantInter(want, knownSym.c_str());
    const bool exact = hasKnown;
    if (hasKnown && want.back().token.isEmpty()) want.pop_back();
    setStage("market_anticipation: candles");
    loadAll(want, exact);
    std::vector<Wanted> other;
    if (!hasKnown && want[jobTf].ok && *wake::intermarketSymbol(want[jobTf].used.c_str())) {
        wantInter(other, want[jobTf].used.c_str());
        loadAll(other, true);
    }
    Wanted* inter = hasKnown ? (want.size() > kSymSlots ? &want[kSymSlots] : nullptr) : (other.empty() ? nullptr : &other[0]);
    setStage("market_anticipation: factors");
    analyse(sc, want.data(), inter, jobTf, epochNow());
    if (!sc.ok) {
        setError(out, sc.err.c_str());
        return false;
    }
    return true;
}

void cardRow(CardData& card, const char* name, const char* extra, uint16_t color) {
    if (card.rows >= CardData::kMaxRows) return;
    CardData::Row& x = card.row[card.rows++];
    copyStr(x.name, sizeof(x.name), name);
    copyStr(x.extra, sizeof(x.extra), extra);
    x.color = color;
}

void configJson(JsonObject o) {
    o["hourly_budget"] = gS.cfg.hourlyBudget;
    o["daily_budget"] = gS.cfg.dailyBudget;
    o["cooldown_bars"] = gS.cfg.cooldownBars;
    o["check_minutes"] = gS.cfg.checkMinutes;
    o["judge"] = gS.cfg.liveJudge ? "live (โมเดล Live ตัดสิน: ไม่มีงบจำนวนครั้ง เว้น 20 วิ/การปลุก)" : "text (โมเดลข้อความ: ใช้งบ hourly/daily)";
    int on = 0;
    String off;
    for (int f = 0; f < wake::kFactorCount; f++) {
        if ((gS.cfg.disabled >> f) & 1u) off += String(off.length() ? ", " : "") + wake::info(f).id;
        else on++;
    }
    o["factors_enabled"] = String(on) + "/" + String((int)wake::kFactorCount);
    if (off.length()) o["factors_off"] = off;
    const anticmoney::Account& acct = gS.cfg.acct;  // T225
    o["balance_usd"] = acct.balance;
    o["spread_points"] = acct.spreadPoints;
    o["lot_size"] = acct.lot;
    o["leverage"] = String("1:") + String(acct.leverage, 0);
}

}  // namespace

// ============================================================ the background watch

bool hasAnticipation(const ToolEnv& env) {
    AnticLock lock;
    loadState(env.storageDir);
    return !gS.jobs.empty();
}

uint32_t anticipationCheckMs() {
    AnticLock lock;
    uint64_t nowMs = 0;
    if (epochNow()) {
        struct timeval tv {};
        gettimeofday(&tv, nullptr);
        nowMs = (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
    }
    // T190: this board's own 1.0-4.0 s after the :03 (from its MAC): the phone app keeps :03, two boards on one hotspot
    // rarely share a 100 ms slot - all of them at once left ~4 TradingView connects in 10 hanging
    static const uint32_t extraMs = 1000u + (uint32_t)(ESP.getEfuseMac() % 31u) * 100u;
    static bool told = false;
    if (!told) {
        told = true;
        Serial.printf("[Antic] this board checks at :%02u.%u of the minute\n", (unsigned)((wake::kTickOffsetMs + extraMs) / 1000),
                      (unsigned)((wake::kTickOffsetMs + extraMs) % 1000 / 100));
    }
    return wake::nextTickDelayMs(nowMs, gS.cfg.checkMinutes, extraMs);
}

bool anticipationStreamLive() {
    AnticLock lock;
    const uint32_t now = epochNow();
    bool any = false;
    for (const Job& j : gS.jobs) {
        if (!now || !wake::marketStatus(wake::marketOf(j.sym.c_str()), now).open) continue;
        if (!tvstream::live(j.sym)) return false;
        any = true;
    }
    return any;
}

bool anticipationLive(const ToolEnv& env, String& message, bool& checkNow) {
    const uint32_t now = epochNow();
    uint64_t disabled;
    {
        AnticLock lock;
        loadState(env.storageDir);
        syncStream(now);
        if (gS.jobs.empty()) {
            gLiveHits.clear();
            return false;
        }
        disabled = gS.cfg.disabled;
    }
    bool said = false;
    tvstream::LevelHit h;
    while (tvstream::takeHit(h)) {
        if (h.level.kind == kLvTp || h.level.kind == kLvSl) {
            said = resolveHit(h, now, message) || said;
        } else if (!((disabled >> wake::LIVE_LEVEL) & 1u) && gLiveHits.size() < 12) {
            gLiveHits.push_back({h.symbol, levelHit(h), now});
            Serial.printf("[Stream] %s: %s\n", h.symbol.c_str(), gLiveHits.back().hit.what);
            checkNow = true;
        }
    }
    tvstream::FastMove m;
    while (tvstream::takeFastMove(m)) {
        if (((disabled >> wake::LIVE_FAST_MOVE) & 1u) || gLiveHits.size() >= 12) continue;
        wake::Hit x;
        x.factor = wake::LIVE_FAST_MOVE;
        x.tf = wake::M1;
        x.dir = m.to > m.from ? 1 : -1;
        snprintf(x.what, sizeof(x.what), "ราคาวิ่ง%s %s ใน %u วินาที (%s → %s)", x.dir > 0 ? "ขึ้น" : "ลง",
                 wake::px(fabs(m.to - m.from)).c_str(), (unsigned)m.seconds, wake::px(m.from).c_str(), wake::px(m.to).c_str());
        gLiveHits.push_back({m.symbol, x, now});
        Serial.printf("[Stream] %s: %s\n", m.symbol.c_str(), x.what);
        checkNow = true;
    }
    // (a check that did not come - the market closed, the scan failed - does not keep them for later)
    gLiveHits.erase(std::remove_if(gLiveHits.begin(), gLiveHits.end(), [&](const LiveHit& l) { return now > l.at + 120; }), gLiveHits.end());
    return said;
}

bool checkAnticipation(const ToolEnv& env, String& message, SignalCardData* card) {
    const uint32_t now = epochNow();
    if (card) card->epoch = 0;
    int cardConfidence = -2;  // the card shows the most confident NOTIFY with a side of this round
    std::vector<String> openSyms;
    std::vector<int> openTfs;
    std::vector<wake::MarketStatus> status;
    std::vector<Wanted> want;
    std::vector<size_t> base, interAt;
    {
        AnticLock lock;
        loadState(env.storageDir);
        if (gS.jobs.empty() || !now) return false;
        // closed markets are not even fetched
        for (Job& j : gS.jobs) {
            const wake::MarketStatus ms = wake::marketStatus(wake::marketOf(j.sym.c_str()), now);
            if (!ms.open) continue;
            openSyms.push_back(j.sym);
            openTfs.push_back(j.tf);
            status.push_back(ms);
            base.push_back(want.size());
            wantSymbol(want, j.sym);
            interAt.push_back(*wake::intermarketSymbol(j.sym.c_str()) ? want.size() : 0);
            if (interAt.back()) wantInter(want, j.sym.c_str());
        }
    }
    if (openSyms.empty()) return false;
    std::vector<bool> readNow;  // T191: only what closed since the last read is asked for
    loadCached(want, now, readNow);
    bool said = false;
    for (size_t i = 0; i < openSyms.size(); i++) {
        Scan* scp = new Scan();
        Scan& sc = *scp;
        analyse(sc, &want[base[i]], interAt[i] ? &want[interAt[i]] : nullptr, openTfs[i], now);
        if (!sc.ok || sc.stale) {
            if (!sc.ok) Serial.printf("[Antic] %s: %s\n", openSyms[i].c_str(), sc.err.c_str());
            delete scp;
            continue;
        }
        {  // T192: the stream's price of this second, and what it watches until the next scan
            double livePx = 0;
            uint32_t ageMs = 0;
            if (tvstream::price(openSyms[i], livePx, ageMs)) sc.price = livePx, sc.live = true;
            wake::addToday(sc.day, sc.price);  // T217: today's range reaches the price of this second
            publishLevels(sc, openTfs[i]);
        }
        std::string lines;
        int count = 0;
        Job jCopy;
        bool needAiJudge = false;
        {
            AnticLock lock;
            Job* jp = findJob(openSyms[i], "");
            if (!jp) {
                delete scp;
                continue;
            }
            Job& j = *jp;
            std::vector<wake::Hit> fresh = wake::freshEvents(j.st, sc.events, sc.barT, gS.cfg.cooldownBars, true);
            if (!fresh.empty()) gS.dirty = true;
            // T192: what the stream told since the last check, first (each is told once there: no cooldown here)
            for (size_t k = 0, at = 0; k < gLiveHits.size();) {
                if (gLiveHits[k].sym != j.sym) {
                    k++;
                    continue;
                }
                fresh.insert(fresh.begin() + at++, gLiveHits[k].hit);
                gLiveHits.erase(gLiveHits.begin() + k);
            }
            learnFrom(j, sc, fresh);
            resolveViews(sc);
            std::vector<wake::Hit> waking;
            for (const wake::Hit& h : fresh) {
                if (wake::wakes(wake::tfVerdict(gS.learn, h.factor, h.tf, j.tf))) waking.push_back(h);
            }
            // T191: the AI is woken only right after an M5 read, so the price it judges is the one of now. A minute
            // without one (nothing closed, or the read failed - the newest bar then stays the same for longer and an
            // event on it can come out of its cooldown by the clock, seen on the board) keeps its events for the next
            // read (<= 5 min; they are kept 10)
            // T192: with the live stream the price is always the one of this second
            if (!sc.live && !readNow[base[i] + wake::M5]) {
                if (!waking.empty()) wake::defer(j.st, waking, now);
                delete scp;
                continue;
            }
            if (waking.empty() && !wake::hasDeferred(j.st, now)) {
                delete scp;
                continue;
            }
            wake::Config eff = gS.cfg;  // T192: the Live judge down = the text model's budgets
            eff.liveJudge = liveJudgeNow(now);
            wake::Decision d = wake::decide(j.st, gS.usage, eff, now);
            if (d.allowed && eff.liveJudge && liveTokensLastMinute(now) > wake::kLiveTokensPerMin) {
                d = {false, "โทเคนของโมเดล Live ในนาทีนี้ใกล้เต็ม"};
            }
            const bool preClose = status[i].minutesToWeeklyClose >= 0 && status[i].minutesToWeeklyClose <= wake::kPreCloseMinutes;
            if (!d.allowed) {
                wake::defer(j.st, waking, now);  // shown at the next wake, up to ten minutes old
                Serial.printf("[Antic] %s: %u event(s), no wake - %s\n", j.sym.c_str(), (unsigned)waking.size(), d.reason.c_str());
                delete scp;
                continue;
            }
            if (preClose) {
                Serial.printf("[Antic] %s: %u event(s), no wake - the weekend close is %d min away\n", j.sym.c_str(), (unsigned)waking.size(),
                              status[i].minutesToWeeklyClose);
                delete scp;
                continue;
            }
            wake::registerWake(j.st, gS.usage, now);
            gS.dirty = true;
            for (const wake::Hit& h : waking) {
                if ((size_t)count < kMaxEventLines) lines += eventLine(h, j.tf), count++;
            }
            for (const wake::Deferred& c : wake::takeDeferred(j.st, now)) {
                bool again = false;
                for (const wake::Hit& h : waking) again = again || (h.factor == c.hit.factor && h.tf == c.hit.tf && h.dir == c.hit.dir);
                if (!again && (size_t)count < kMaxEventLines) lines += eventLine(c.hit, j.tf, now - c.at), count++;
            }
            Serial.printf("[Antic] %s %s: wake on %d event(s)\n%s", j.sym.c_str(), wake::tfLabel(j.tf), count, lines.c_str());
            if (j.direct) {  // (the app's delivery = direct: no AI, no tokens)
                String m = "คาดการณ์ล่วงหน้า " + j.name + " " + wake::tfLabel(j.tf) + " ที่ " + wake::px(sc.price).c_str() + ": ";
                int n = 0;
                for (const wake::Hit& h : waking) {
                    if (n++ < 3) m += String(n > 1 ? " · " : "") + "[" + wake::tfLabel(h.tf) + "] " + h.what;
                }
                message += (said ? " · " : "") + m;
                said = true;
                delete scp;
                continue;
            }
            jCopy.sym = j.sym;
            jCopy.name = j.name;
            jCopy.tf = j.tf;
            jCopy.direct = j.direct;
            needAiJudge = true;
        }
        if (!needAiJudge) {
            delete scp;
            continue;
        }
        wake::Verdict v;
        String err;
        std::string record;
        if (!judge(sc, jCopy.tf, lines, count, now, v, err, &record)) {
            Serial.printf("[Antic] %s: no verdict - %s\n", jCopy.sym.c_str(), err.c_str());
            delete scp;
            continue;
        }
        {
            AnticLock lock;
            if (v.notify && v.bias) {  // T192: the same trade (side, SL, TP) still open is not told again
                std::vector<wake::View> open;
                JsonDocument d(JsonPsramAllocator::instance());
                if (jsonfile::load(pathOf("antic_views.json").c_str(), d)) {
                    for (JsonObjectConst o : d["views"].as<JsonArrayConst>()) {
                        if ((o["st"] | 0) == 0 && (o["n"] | false)) open.push_back(viewFromJson(o));
                    }
                }
                wake::enforceNoRepeat(v, open, jCopy.sym.c_str(), sc.atr);
            }
            wake::View view;
            view.t = now;
            view.sym = jCopy.sym.c_str();
            view.name = jCopy.name.c_str();
            view.tf = (uint8_t)jCopy.tf;
            view.notify = v.notify;
            view.bias = (int8_t)v.bias;
            view.confidence = v.confidence;
            view.px = sc.price, view.atr = sc.atr, view.sl = v.sl, view.tp = v.tp;
            view.reason = v.reason;
            recordView(view);
            if (view.tradable()) publishLevels(sc, jCopy.tf);  // its TP / SL are watched from this second
            Serial.printf("[Antic] %s: %s %s conf %d - %s\n", jCopy.sym.c_str(), v.notify ? "NOTIFY" : "SKIP", wake::dirWord(v.bias),
                          v.confidence, v.reason.c_str());
            if (v.notify) {
                message += (said ? " · " : "") + notifyText(jCopy, v, sc.price);
                if (card && v.bias && v.sl > 0 && v.tp > 0 && v.confidence > cardConfidence) {
                    fillSignalCard(*card, jCopy, v, sc.price, now);
                    cardConfidence = v.confidence;
                }
                said = true;
            }
        }
        auditWake(sc, jCopy, lines, count, v, now, record);  // T216 (outside the lock: SD card I/O)
        delete scp;
    }
    {
        AnticLock lock;
        for (Job& j : gS.jobs) wake::pruneFired(j.st, now, gS.cfg.cooldownBars);
        if (gS.dirty) saveState();
        if (gS.learnDirty) saveLearn();
    }
    setStage("idle");
    return said;
}

size_t listAnticipationWatches(const char* dir, std::vector<AnticipationWatchInfo>& out) {
    out.clear();
    AnticLock lock;
    loadState(dir);
    const uint32_t now = epochNow();
    for (const Job& j : gS.jobs) {
        AnticipationWatchInfo info;
        copyStr(info.symbol, sizeof(info.symbol), j.sym.c_str());
        copyStr(info.name, sizeof(info.name), j.name.length() ? j.name.c_str() : j.sym.c_str());
        copyStr(info.timeframe, sizeof(info.timeframe), wake::tfLabel(j.tf));
        info.direct = j.direct;
        info.checkMinutes = (uint8_t)gS.cfg.checkMinutes;
        info.hourlyBudget = gS.cfg.liveJudge ? 0 : (uint8_t)gS.cfg.hourlyBudget;  // 0 = no budget (the Live judge)
        uint8_t hour = 0;
        for (uint32_t t : j.st.wakes) {
            if (now && now >= t && now - t <= 3600) hour++;
        }
        info.wakesThisHour = hour;
        info.lastWakeEpoch = j.st.lastWake;
        const wake::MarketStatus ms = wake::marketStatus(wake::marketOf(j.sym.c_str()), now);
        info.marketOpen = ms.open;
        out.push_back(info);
    }
    return out.size();
}

bool removeAnticipationWatch(const char* dir, const char* symbol) {
    if (!symbol || !*symbol) return false;
    AnticLock lock;
    loadState(dir);
    const String sym(symbol);
    if (sym == "all" || sym == "*") {
        if (gS.jobs.empty()) return false;
        gS.jobs.clear();
        saveState();
        return true;
    }
    Job* j = findJob(sym, sym);
    if (!j) return false;
    gS.jobs.erase(gS.jobs.begin() + (j - gS.jobs.data()));
    saveState();
    return true;
}

size_t listAnticipationViews(const char* dir, std::vector<AnticipationViewInfo>& out) {
    out.clear();
    AnticLock lock;
    loadState(dir);
    if (gS.dir.isEmpty()) return 0;
    JsonDocument d(JsonPsramAllocator::instance());
    if (!jsonfile::load(pathOf("antic_views.json").c_str(), d)) return 0;
    // T218: one view at a time (its strings are freed before the next): all of them as wake::View were ~240 reasons
    // of ~300 bytes in internal RAM (under 4 KB malloc stays internal). `out` (~120 KB) goes to PSRAM.
    JsonArrayConst arr = d["views"];
    out.reserve(arr.size());
    for (JsonObjectConst o : arr) {
        const wake::View v = viewFromJson(o);
        out.emplace_back();  // (in place: ~500 bytes off the UI task's stack)
        AnticipationViewInfo& info = out.back();
        info.epoch = v.t;
        copyStr(info.symbol, sizeof(info.symbol), v.sym.c_str());
        copyStr(info.name, sizeof(info.name), v.name.empty() ? v.sym.c_str() : v.name.c_str());
        copyStr(info.timeframe, sizeof(info.timeframe), wake::tfLabel(v.tf));
        info.notify = v.notify;
        info.bias = v.bias;
        info.confidence = (uint8_t)(v.confidence < 0 ? 0 : (v.confidence > 100 ? 100 : v.confidence));
        info.price = v.px;
        info.sl = v.sl;
        info.tp = v.tp;
        info.status = (uint8_t)v.status;
        info.resultR = v.r;
        info.move = v.move;
        info.atr = v.atr;
        info.bars = v.bars;
        copyStr(info.reason, sizeof(info.reason), v.reason.c_str());
    }
    std::reverse(out.begin(), out.end());  // newest first: the UI shows the latest records at the top
    return out.size();
}

uint32_t anticipationViewsRevision() { return gViewsRev.load(); }

bool clearAnticipationViews(const char* dir) {
    AnticLock lock;
    loadState(dir);
    if (gS.dir.isEmpty()) return false;
    JsonDocument d(JsonPsramAllocator::instance());
    d["v"] = kStoreVersion;
    d["views"].to<JsonArray>();
    gS.viewsMayBeOpen = false;
    return saveViews(d);
}

// ============================================================ the tool

void runMarketAnticipation(const ToolEnv& env, JsonObjectConst a, JsonDocument& out, CardData& card) {
    {
        AnticLock lock;
        loadState(env.storageDir);
        if (gS.dir.isEmpty()) {
            setError(out, "ไม่มีที่เก็บข้อมูล (SD/แฟลช)");
            return;
        }
    }
    String action = a["action"] | "create";
    action.toLowerCase();
    const String symbol = a["symbol"] | "";
    const uint32_t now = epochNow();
    JsonObject r = out["result"].to<JsonObject>();

    if (action == "create" || action == "watch") {
        const int tf = wake::tfIndex(a["timeframe"] | "15m");
        if (tf < wake::M5) {  // (M1 is read for the timing, it is not a watch's own timeframe)
            setError(out, "timeframe ต้องเป็น 5m 15m 1h หรือ 4h");
            return;
        }
        if (!now) {
            setError(out, "นาฬิกายังไม่ตรง (รอ Wi-Fi ซิงค์เวลา)");
            return;
        }
        Scan* scp = new Scan();
        if (!scanToken(symbol, tf, *scp, out)) {
            delete scp;
            return;
        }
        Scan& sc = *scp;
        AnticLock lock;
        Job* j = findJob(sc.used, "");
        if (!j) {
            if ((int)gS.jobs.size() >= kMaxJobs) {
                setError(out, "เฝ้าได้สูงสุด 3 สินทรัพย์ - ลบอันเก่าก่อน (action remove)");
                delete scp;
                return;
            }
            gS.jobs.push_back(Job());
            j = &gS.jobs.back();
            j->sym = sc.used;
        }
        j->name = sc.name;
        j->tf = tf;
        j->direct = String(a["delivery"] | "ai") == "direct";
        // what is on the chart now is not news: the watch starts from the next bar
        wake::freshEvents(j->st, sc.events, sc.barT, gS.cfg.cooldownBars, true);
        j->st.activeStates.clear();
        for (const wake::Hit& h : sc.states) j->st.activeStates.push_back(wake::stateKey(h));
        saveState();
        r["status"] = "watching";
        r["symbol"] = j->sym;
        r["name"] = j->name;
        r["timeframe"] = wake::tfLabel(tf);
        r["read_with"] = "M5 / M15 / H1 / H4 ทุกครั้ง";
        r["delivery"] = j->direct ? "direct (แจ้งเหตุการณ์ตรงๆ ไม่ถาม AI)" : "ai (AI ดูภาพรวมแล้วตัดสินเองว่าควรแจ้งไหม)";
        configJson(r["settings"].to<JsonObject>());
        r["price"] = sig6(sc.price);
        r["trends"] = wake::trendLine(sc.v, &sc.d1);
        const wake::MarketStatus ms = wake::marketStatus(wake::marketOf(j->sym.c_str()), now);
        if (!ms.open || sc.stale) r["market"] = String(ms.open ? "ตลาดปิดอยู่ (ไม่มีแท่งเทียนใหม่)" : ms.reasonTh) + " - เครื่องจะเริ่มเฝ้าเองเมื่อตลาดเปิด";
        r["note"] = "บอกผู้ใช้สั้นๆ ว่าเครื่องเฝ้ากราฟนี้ให้แล้ว: ปัจจัยเป็นแค่ตัวปลุก เมื่อเกิดเหตุการณ์ AI จะดูภาพทุกไทม์เฟรม (D1 ถึง M5) แล้วตัดสินเองว่าควรพูดเตือนไหม "
                    "(พร้อม SL และ TP) และถามผลย้อนหลังได้";
        card.kind = CardData::Table;
        copyStr(card.title, sizeof(card.title), ("เฝ้าล่วงหน้า: " + j->name).c_str());
        snprintf(card.subtitle, sizeof(card.subtitle), "TF หลัก %s • ตรวจทุก %d นาที • %s", wake::tfLabel(tf), gS.cfg.checkMinutes,
                 j->direct ? "แจ้งตรง" : "AI ตัดสิน");
        for (int t = wake::H4; t >= wake::M5; t--) {
            if (!sc.v[t].ok) continue;
            char ex[32];
            snprintf(ex, sizeof(ex), "RSI %.0f", sc.v[t].rsi);
            cardRow(card, (String(wake::tfLabel(t)) + " • โครงสร้าง" + wake::trendTh(sc.v[t].trend)).c_str(), ex,
                    sc.v[t].trend > 0 ? kUp : (sc.v[t].trend < 0 ? kDown : kDim));
        }
        delete scp;
        return;
    }
    if (action == "scan" || action == "analyze") {
        int knownTf = (int)wake::M15;
        {
            AnticLock lock;
            if (const Job* known = findJob(symbol, symbol)) knownTf = known->tf;
        }
        const int tf = a["timeframe"].is<const char*>() ? wake::tfIndex(a["timeframe"] | "") : knownTf;
        if (tf < wake::M5) {
            setError(out, "timeframe ต้องเป็น 5m 15m 1h หรือ 4h");
            return;
        }
        Scan* scp = new Scan();
        if (!scanToken(symbol, tf, *scp, out)) {
            delete scp;
            return;
        }
        Scan& sc = *scp;
        r["symbol"] = sc.used;
        r["name"] = sc.name;
        r["timeframe"] = wake::tfLabel(tf);
        r["price"] = sig6(sc.price);
        const wake::MarketStatus ms = wake::marketStatus(wake::marketOf(sc.used.c_str()), now);
        if (!ms.open || sc.stale) r["market"] = ms.open ? "ตลาดปิดอยู่ (ไม่มีแท่งเทียนใหม่) - ข้อมูลคือแท่งปิดล่าสุด" : ms.reasonTh;
        // a look: every event of the last closed bars that could wake - no cooldown, no budget, nothing kept
        std::string lines;
        int count = 0;
        JsonArray ev = r["events"].to<JsonArray>();
        card.kind = CardData::Table;
        {
            AnticLock lock;
            for (const wake::Hit& h : sc.events) {
                if (!wake::wakes(wake::tfVerdict(gS.learn, h.factor, h.tf, tf)) || (size_t)count >= kMaxEventLines) continue;
                lines += eventLine(h, tf);
                count++;
                ev.add(String("[") + wake::tfLabel(h.tf) + "] " + h.what + (h.dir ? String(" → ชี้ ") + wake::dirWord(h.dir) : String()));
                cardRow(card, (String(wake::tfLabel(h.tf)) + " • " + h.what).c_str(), wake::dirWord(h.dir), h.dir > 0 ? kUp : (h.dir < 0 ? kDown : kDim));
            }
        }
        if (!count) r["events_note"] = "ไม่มีเหตุการณ์ใหม่บนแท่งปิดล่าสุด";
        JsonArray st = r["states"].to<JsonArray>();
        size_t ns = 0;
        for (const wake::Hit& h : sc.states) {
            if (!wake::isDefaultWakeTf(h.factor, h.tf, tf) || ns++ >= kMaxStateLines) continue;
            st.add(String("[") + wake::tfLabel(h.tf) + "] " + h.what);
            cardRow(card, (String(wake::tfLabel(h.tf)) + " • " + h.what).c_str(), "สภาวะ", kDim);
        }
        r["trends"] = wake::trendLine(sc.v, &sc.d1);
        if (sc.align) r["htf_aligned"] = sc.align > 0 ? "H4/H1/M15 ขาขึ้นทั้งหมด" : "H4/H1/M15 ขาลงทั้งหมด";
        r["market_picture"] = wake::digest(sc.v, &sc.d1) + wake::dayLine(sc.day, sc.price, sc.atr, wake::tfLabel(tf));
        copyStr(card.title, sizeof(card.title), ("สแกนล่วงหน้า: " + sc.name).c_str());
        snprintf(card.subtitle, sizeof(card.subtitle), "%s • %s • เหตุการณ์ %d", wake::tfLabel(tf), wake::px(sc.price).c_str(), count);
        if (!card.rows) cardRow(card, wake::trendLine(sc.v).c_str(), "ทิศ", kDim);
        if (action == "analyze") {  // the AI's view now (not kept, no budget used)
            wake::Verdict v;
            String err;
            if (judge(sc, tf, lines, count, now, v, err)) {
                verdictJson(v, sc.price, r["ai_view"].to<JsonObject>(), sc.used.c_str());
                snprintf(card.subtitle, sizeof(card.subtitle), "%s • %s • AI: %s %s", wake::tfLabel(tf), wake::px(sc.price).c_str(),
                         v.notify ? "น่าสนใจ" : "ยังไม่น่าแจ้ง", wake::dirWord(v.bias));
                r["note"] = "เล่ามุมมองของ AI (ทิศ SL TP RR ความมั่นใจ เหตุผล) จาก ai_view พร้อมเงินที่เสียถ้าชน SL / ได้ถ้าชน TP จาก ai_view.money (USD ตามบัญชีที่ตั้ง); SKIP = ยังไม่มีอะไรน่าเข้า บอกตรงๆ";
            } else {
                r["ai_view_error"] = err;
            }
        } else {
            r["note"] = "สแกนดูอย่างเดียว (ไม่ปลุก AI ไม่ใช้งบ): เล่าเหตุการณ์และทิศของแต่ละไทม์เฟรมสั้นๆ ปัจจัยเป็นแค่ข้อสังเกต ไม่ใช่สัญญาณซื้อขาย";
        }
        delete scp;
        return;
    }

    AnticLock lock;
    if (action == "remove" || action == "delete" || action == "unwatch") {
        if (symbol == "all" || symbol == "*") {
            r["removed"] = (int)gS.jobs.size();
            gS.jobs.clear();
        } else {
            Job* j = findJob(symbol, symbol);
            if (!j) {
                setError(out, "ไม่ได้เฝ้าสินทรัพย์นี้อยู่ (action list ดูรายการ)");
                return;
            }
            r["removed"] = j->name;
            gS.jobs.erase(gS.jobs.begin() + (j - gS.jobs.data()));
        }
        saveState();
        return;
    }
    if (action == "list" || action == "status" || action == "budget") {
        JsonArray arr = r["watching"].to<JsonArray>();
        for (Job& j : gS.jobs) {
            JsonObject o = arr.add<JsonObject>();
            o["symbol"] = j.sym;
            o["name"] = j.name;
            o["timeframe"] = wake::tfLabel(j.tf);
            o["delivery"] = j.direct ? "direct" : "ai";
            int hour = 0;
            for (uint32_t t : j.st.wakes) hour += now && now - t <= 3600;
            o["wakes_last_hour"] = gS.cfg.liveJudge ? String(hour) : String(hour) + "/" + String(gS.cfg.hourlyBudget);
            if (j.st.lastWake) o["last_wake"] = thaiDateTime(j.st.lastWake);
            const wake::MarketStatus ms = wake::marketStatus(wake::marketOf(j.sym.c_str()), now);
            if (!ms.open) o["market"] = ms.reasonTh;
        }
        r["wakes_today"] = String(now && gS.usage.day == now / 86400 ? gS.usage.count : 0) + (gS.cfg.liveJudge ? String() : "/" + String(gS.cfg.dailyBudget));
        JsonObject st = r["stream"].to<JsonObject>();  // T192: the live price
        tvstream::describe(st);
        configJson(r["settings"].to<JsonObject>());
        int demoted = 0;
        for (int f = 0; f < wake::kFactorCount; f++) {
            for (int tf = 0; tf < wake::kTfCount; tf++) demoted += wake::isDemoted(gS.learn, f, tf);
        }
        if (demoted) r["demoted_by_learning"] = demoted;
        if (gS.jobs.empty()) r["note"] = "ยังไม่ได้เฝ้าสินทรัพย์ใด (action create + symbol)";
        return;
    }
    if (action == "factors" || action == "list_factors") {
        JsonObject groups = r["groups"].to<JsonObject>();
        for (int f = 0; f < wake::kFactorCount; f++) {
            const wake::FactorInfo& fi = wake::info(f);
            String line = String((gS.cfg.disabled >> f) & 1u ? "(ปิด) " : "") + fi.id + (fi.kind == wake::Kind::Event ? " [E] " : " [S] ") + fi.nameTh;
            if (wake::isFixed(f)) {
                line += " · ตายตัว";
            } else {
                line += " ·";
                for (int tf = 0; tf < wake::kTfCount; tf++) {
                    const wake::TfVerdict v = wake::tfVerdict(gS.learn, f, tf, wake::M15);
                    if (v == wake::TfVerdict::Record) continue;
                    line += String(" ") + wake::tfLabel(tf) + (v == wake::TfVerdict::Promoted ? "+" : (v == wake::TfVerdict::Demoted ? "-" : ""));
                }
            }
            const char* gname = wake::groupTh(fi.group);
            JsonArray g = groups[gname].is<JsonArray>() ? groups[gname].as<JsonArray>() : groups[gname].to<JsonArray>();
            g.add(line);
        }
        r["count"] = String((int)wake::kFactorCount) + " ปัจจัย " + String((int)wake::Group::Count) + " หมวด";
        r["legend"] = "E = เหตุการณ์ (ปลุก AI ได้) · S = สภาวะ (บริบท) · TF ท้ายบรรทัด = ที่ปลุกได้ (+ เลื่อนชั้น, - ลดชั้นโดยระบบเรียนรู้)";
        r["note"] = "สรุปเป็นหมวดสั้นๆ อย่าอ่านทุกตัว เว้นแต่ผู้ใช้ขอ";
        return;
    }
    if (action == "config" || action == "enable" || action == "disable") {
        uint64_t only = 0, add = 0, rem = 0;
        std::string u1, u2, u3;
        // "A,B" = only these on; "+A,-B" = turn on / off (the app's add_factors / remove_factors are taken too)
        std::string onlyList, addList = a["add_factors"] | "", remList = a["remove_factors"] | "";
        String tok, all = String(a["factors"] | "") + ",";
        for (size_t i = 0; i < all.length(); i++) {
            const char ch = all[i];
            if (ch != ',' && ch != ';' && ch != ' ') {
                tok += ch;
                continue;
            }
            if (tok.startsWith("+")) addList += std::string(",") + (tok.c_str() + 1);
            else if (tok.startsWith("-")) remList += std::string(",") + (tok.c_str() + 1);
            else if (tok.length()) onlyList += std::string(",") + tok.c_str();
            tok = "";
        }
        const bool ok = wake::parseFactorList(onlyList.c_str(), only, u1) & wake::parseFactorList(addList.c_str(), add, u2) &
                        wake::parseFactorList(remList.c_str(), rem, u3);
        if (!ok) {  // nothing is guessed for the user
            setError(out, ("ไม่รู้จักปัจจัย: " + u1 + (u1.empty() || u2.empty() ? "" : ", ") + u2 + ((u1 + u2).empty() || u3.empty() ? "" : ", ") + u3 +
                           " (action factors ดูชื่อที่ถูกต้อง)")
                              .c_str());
            return;
        }
        wake::Config c = gS.cfg;
        if (only) c.disabled = wake::kAllFactors & ~only;
        c.disabled = (c.disabled | rem) & ~add;
        // "hourly_budget=12, check_minutes=5" (one parameter keeps the declaration short); the app's own names too
        String sets = String(a["set"] | "") + ",";
        sets.replace(" ", "");
        for (int from = 0, comma; (comma = sets.indexOf(',', from)) >= 0; from = comma + 1) {
            const String kv = sets.substring(from, comma);
            const int eq = kv.indexOf('=');
            if (eq <= 0) continue;
            const String k = kv.substring(0, eq);
            if (k == "judge") {  // T192: live (the Live model, no request budget) | text
                c.liveJudge = kv.substring(eq + 1) != "text";
                continue;
            }
            const float num = kv.substring(eq + 1).toFloat();  // T225: the account (lot 0.01 is not an int)
            if (k == "balance") {
                c.acct.balance = num;
                continue;
            }
            if (k == "spread") {
                c.acct.spreadPoints = num;
                continue;
            }
            if (k == "lot" || k == "lot_size") {
                c.acct.lot = num;
                continue;
            }
            if (k == "leverage") {
                String lv = kv.substring(eq + 1);  // "2000" or "1:2000"
                const int colon = lv.indexOf(':');
                c.acct.leverage = (colon >= 0 ? lv.substring(colon + 1) : lv).toFloat();
                continue;
            }
            const int val = kv.substring(eq + 1).toInt();
            if (k == "hourly_budget") c.hourlyBudget = val;
            else if (k == "daily_budget") c.dailyBudget = val;
            else if (k == "cooldown_bars") c.cooldownBars = val;
            else if (k == "check_minutes") c.checkMinutes = val;
            else {
                setError(out, ("ไม่รู้จักค่า " + k + " (hourly_budget, daily_budget, cooldown_bars, check_minutes, judge, balance, spread, lot, leverage)").c_str());
                return;
            }
        }
        c.hourlyBudget = a["hourly_budget"] | c.hourlyBudget;
        c.dailyBudget = a["daily_budget"] | c.dailyBudget;
        c.cooldownBars = a["cooldown_bars"] | c.cooldownBars;
        c.checkMinutes = a["check_minutes"] | c.checkMinutes;
        gS.cfg = wake::clampConfig(c);
        saveState();
        configJson(r["settings"].to<JsonObject>());
        r["note"] = "บอกค่าที่ใช้ตอนนี้สั้นๆ (รวมบัญชี: balance spread lot leverage ที่ใช้คิดเงิน USD)";
        return;
    }
    if (action == "learning" || action == "performance" || action == "recommend") {
        struct Row {
            int f, tf;
            double avg;
        };
        std::vector<Row> rows;
        int samples = 0;
        String demoted, promoted;
        for (int f = 0; f < wake::kFactorCount; f++) {
            for (int tf = 0; tf < wake::kTfCount; tf++) {
                const wake::Stat& x = gS.learn.s[f][tf];
                samples += x.n;
                if (x.n >= wake::kMinSamples) rows.push_back({f, tf, x.avg()});
                const String key = String(wake::info(f).id) + "@" + wake::tfLabel(tf);
                if (wake::isDemoted(gS.learn, f, tf)) demoted += (demoted.length() ? ", " : "") + key;
                else if (wake::isPromoted(gS.learn, f, tf) && !wake::isDefaultWakeTf(f, tf, wake::M15)) promoted += (promoted.length() ? ", " : "") + key;
            }
        }
        r["measured_events"] = samples;
        r["waiting_for_12_bars"] = (int)gS.pend.size();
        if (rows.empty()) {
            r["note"] = "ยังไม่มีปัจจัยที่สถิติพอ (ต้องการ n >= 20 ต่อปัจจัยต่อไทม์เฟรม) - ปล่อยให้เครื่องเก็บข้อมูลต่อก่อน";
            return;
        }
        std::sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.avg > y.avg; });
        auto put = [&](JsonArray arr, const Row& x) {
            arr.add(String(wake::info(x.f).id) + " บน " + wake::tfLabel(x.tf) + ": " + wake::describeStat(gS.learn, x.f, x.tf).c_str());
        };
        JsonArray best = r["best"].to<JsonArray>(), worst = r["worst"].to<JsonArray>();
        for (size_t i = 0; i < rows.size() && i < 6; i++) put(best, rows[i]);
        for (size_t i = rows.size(); i > 0 && rows.size() - i < 4 && i > 6; i--) put(worst, rows[i - 1]);
        if (demoted.length()) r["demoted"] = demoted;    // still measured, no longer wakes the AI
        if (promoted.length()) r["promoted"] = promoted;  // outside its first timeframes, proved good
        r["unit"] = "ATR ไปตามทิศที่ปัจจัยชี้ วัด 12 แท่งหลังเกิดบนไทม์เฟรมนั้น · ลดชั้นเมื่อ n >= 40 และเฉลี่ย <= 0";
        r["note"] = "เล่าปัจจัยที่ผลดีและแย่ที่สุดสั้นๆ";
        return;
    }
    if (action == "summary" || action == "report" || action == "results" || action == "stats" || action == "history") {
        if (!now) {
            setError(out, "นาฬิกายังไม่ตรง (รอ Wi-Fi ซิงค์เวลา)");
            return;
        }
        const wake::Period p = wake::period(a["period"] | "", now, TIME_UTC_OFFSET_SEC);
        const String asked = symbol == "all" ? String() : symbol;
        // T219: the views without their reasons (240 at once were ~70 KB of internal RAM - TLS failed); each SKIP
        // reason is read from the JSON (PSRAM) one at a time to tally, and only the few the summary prints are kept
        std::vector<wake::View> views;
        std::vector<JsonObjectConst> objs;  // each view's object in the file
        JsonDocument d(JsonPsramAllocator::instance());
        jsonfile::load(pathOf("antic_views.json").c_str(), d);
        JsonArrayConst arr = d["views"];
        views.reserve(arr.size()), objs.reserve(arr.size());  // one block each (views: PSRAM past 4 KB)
        for (JsonObjectConst o : arr) {
            wake::View v = viewFromJson(o);
            if (v.t < p.start || !wake::matchesSymbol(v.sym, v.name, asked.c_str())) continue;
            std::string().swap(v.reason);
            views.push_back(std::move(v));
            objs.push_back(o);
        }
        const std::vector<size_t> order = wake::newestFirst(views);
        wake::SkipCats cats;
        for (size_t k : order) {
            if (!views[k].notify) wake::addSkipReason(objs[k]["why"] | "", cats);
        }
        wake::sortSkipCats(cats);
        for (size_t k : wake::summaryReasonIndexes(views, order)) views[k].reason = objs[k]["why"] | "";
        r["summary"] = wake::buildSummary(views, asked.c_str(), p, now, TIME_UTC_OFFSET_SEC, &cats, &gS.cfg.acct);
        {  // T225: the days kept in antic_track.json in USD (7 days, or the period's if longer - 30 at most)
            int days = p.start ? (int)((now - p.start + 86399) / 86400) : (int)kTrackDays;
            days = std::min((int)kTrackDays, std::max(7, days));
            const std::string h = wake::historyUsd(trackDays(), asked.c_str(), gS.cfg.acct, now, days);
            if (!h.empty()) r["history_usd"] = h;
        }
        r["kept"] = String("คำตอบของ AI ") + String((int)kMaxViews) + " ครั้งล่าสุด · ประวัติรายวัน " + String((int)kTrackDays) + " วัน";
        r["note"] = "เล่าตามบรรทัดใน summary เป็นคำพูดสั้นๆ (กี่ครั้ง, BUY/SELL, ชน TP/SL, กำไร/ขาดทุนเป็น R และเป็นเงิน USD, ทำไมไม่แจ้ง) บอกชื่อสินทรัพย์ให้ชัด; history_usd = ผลรายวันย้อนหลังเป็นเงิน (บอกยอดรวมและวันที่เด่น)";
        return;
    }
    setError(out, "action ต้องเป็น create remove list scan analyze factors config learning หรือ summary");
}

}  // namespace webtools
