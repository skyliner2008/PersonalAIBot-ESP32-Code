/**
 * @file TvStream.cpp
 * @brief T192: one TradingView websocket kept open - the live price, M1 bars and on-connection history reads for
 *        market_anticipation (see TvStream.h). The same file on the ES3C28P and the ESP32-P4.
 */

#include "TvStream.h"

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_random.h>

#include <algorithm>
#include <string>

#include "../system/PsramTask.h"
#include "../util/JsonAlloc.h"
#include "../util/PsramAlloc.h"
#include "MarketHistory.h"

namespace tvstream {

namespace {

namespace ws = webtools::tvws;

constexpr size_t kBars = 300;
constexpr uint32_t kSilentMs = 30000;        // no message this long (a heartbeat comes every 10 s): the link is dead
constexpr uint32_t kLiveMs = 30000;          // a price older than this is not "live"
constexpr uint32_t kFetchMs = 12000;         // a history read on the open connection
constexpr uint32_t kRetryMinMs = 5000, kRetryMaxMs = 300000;  // reconnect: 5 s, 10, 20 ... 5 min

struct Guard {
    explicit Guard(SemaphoreHandle_t m) : m(m) { xSemaphoreTake(m, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(m); }
    SemaphoreHandle_t m;
};

struct Sym {
    String sym, name, session;
    mkt::Bars bars;                 // M1, the newest still forming
    bool loaded = false;            // this connection's first 300 bars came
    bool completed = false, error = false;
    double price = 0;
    uint32_t lastMs = 0;
    std::vector<Level> levels;
    livewatch::MoveWatch move;
};

struct Job {
    String session, symbol, name, err;
    const char* resolution = "5";
    uint16_t bars = 0;
    mkt::Bars out;
    bool done = false, ok = false;
};

SemaphoreHandle_t gLock = nullptr, gFetchDone = nullptr;
TaskHandle_t gTask = nullptr;
std::vector<String> gWanted;
bool gWantedDirty = false;
std::vector<Sym> gSyms;
std::vector<Job> gJobs;
bool gFetchPending = false, gFetchActive = false, gFetchAborted = false;
uint32_t gFetchSentAt = 0;
std::vector<String> gOrphans;  // chart sessions to delete (a finished or abandoned read, a symbol no longer watched)
volatile bool gConnected = false;
volatile bool gPaused = false;
bool gClosed = false;
std::vector<LevelHit> gHits;
std::vector<FastMove> gMoves;
uint32_t gConnects = 0, gDrops = 0, gMessages = 0, gConnectedAt = 0, gSeq = 0;
String gLastErr;

Sym* findSym(const String& symbol) {
    for (Sym& s : gSyms) {
        if (s.sym == symbol) return &s;
    }
    return nullptr;
}

bool createSeries(WiFiClientSecure& tls, const char* session, const String& symbol, const char* resolution, int bars) {
    JsonDocument sym;
    sym["symbol"] = symbol.c_str();
    sym["adjustment"] = "splits";
    sym["session"] = "regular";
    std::string body;
    serializeJson(sym, body);
    const std::string symJson = "=" + body;
    return ws::send(tls, ws::cmd("chart_create_session", {session, ""})) &&
           ws::send(tls, ws::cmd("resolve_symbol", {session, "sds_sym_1", symJson.c_str()})) &&
           ws::send(tls, ws::cmd("create_series", {session, "sds_1", "s1", "sds_sym_1", resolution, ""}, bars, 5));
}

bool barOf(JsonObjectConst b, mkt::Bar& x) {
    JsonArrayConst v = b["v"];
    if (v.size() < 5) return false;
    x.t = (uint32_t)(v[0] | 0.0);
    x.o = v[1] | 0.0;
    x.h = v[2] | 0.0;
    x.l = v[3] | 0.0;
    x.c = v[4] | 0.0;
    x.v = v[5] | 0.0;
    return x.t != 0;
}

/** (lock held) A new price of a streamed symbol: the levels it reached, a fast move. */
void onPrice(Sym& s, uint32_t nowMs) {
    std::vector<Level> hit;
    livewatch::reached(s.levels, s.price, hit);
    for (const Level& l : hit) {
        if (gHits.size() < 16) gHits.push_back({s.sym, l, s.price, nowMs});
    }
    double from = 0;
    uint32_t sec = 0;
    if (s.move.add(nowMs, s.price, from, sec) && gMoves.size() < 8) gMoves.push_back({s.sym, from, s.price, sec});
}

/** (lock held) A message of a streamed symbol's session. */
void onSeries(Sym& s, const char* m, JsonDocument& d) {
    if (!strcmp(m, "symbol_resolved")) {
        s.name = d["p"][2]["description"] | "";
    } else if (!strcmp(m, "timescale_update") || !strcmp(m, "du")) {
        JsonArrayConst arr = d["p"][1]["sds_1"]["s"];
        if (arr.isNull() || !arr.size()) return;
        if (!s.loaded && !strcmp(m, "timescale_update")) {
            s.bars.clear();  // what an earlier connection left is replaced whole
            s.bars.reserve(kBars + 20);
            s.loaded = true;
        }
        bool opened = false;
        for (JsonObjectConst b : arr) {
            mkt::Bar x;
            if (barOf(b, x)) opened |= livewatch::upsert(s.bars, x, kBars);
        }
        if (s.bars.empty()) return;
        s.price = s.bars.back().c;
        s.lastMs = millis();
        if (!s.completed) return;
        if (opened) gClosed = true;  // the bar before it is final now
        onPrice(s, s.lastMs);
    } else if (!strcmp(m, "series_completed")) {
        s.completed = true;
        Serial.printf("[Stream] %s live: %u M1 bars, price %.5g\n", s.sym.c_str(), (unsigned)s.bars.size(), s.price);
    } else if (!strcmp(m, "symbol_error") || !strcmp(m, "series_error")) {
        s.error = true;
        Serial.printf("[Stream] %s: TradingView %s\n", s.sym.c_str(), m);
    }
}

/** (lock held) Every job answered: the reader is told, the sessions are deleted by the task. */
void finishFetchLocked(bool aborted) {
    if (!gFetchPending && !gFetchActive) return;
    for (Job& j : gJobs) {
        if (j.session.length()) gOrphans.push_back(j.session);
        j.session = "";
        if (!j.done) j.done = true, j.ok = false, j.err = aborted ? "stream closed" : "timeout";
    }
    gFetchPending = gFetchActive = false;
    gFetchAborted = aborted;
    xSemaphoreGive(gFetchDone);
}

/** (lock held) A message of a history read's session. */
void onJob(Job& j, const char* m, JsonDocument& d) {
    if (j.done) return;
    if (!strcmp(m, "symbol_resolved")) {
        j.name = d["p"][2]["description"] | "";
    } else if (!strcmp(m, "timescale_update")) {
        JsonArrayConst arr = d["p"][1]["sds_1"]["s"];
        j.out.reserve(j.out.size() + arr.size());
        for (JsonObjectConst b : arr) {
            mkt::Bar x;
            if (barOf(b, x)) j.out.push_back(x);
        }
    } else if (!strcmp(m, "series_completed")) {
        j.done = true;
        j.ok = !j.out.empty();
    } else if (!strcmp(m, "symbol_error") || !strcmp(m, "series_error")) {
        j.done = true;
        j.err = String("TradingView ") + m;
    } else {
        return;
    }
    if (!j.done) return;
    for (const Job& x : gJobs) {
        if (!x.done) return;
    }
    finishFetchLocked(false);
}

void onMessage(JsonDocument& d, bool& fatal) {
    const char* m = d["m"] | "";
    const char* sid = d["p"][0] | "";
    if (!strcmp(m, "critical_error") || !strcmp(m, "protocol_error")) {
        Guard g(gLock);
        gLastErr = String("TradingView ") + m;
        fatal = true;
        return;
    }
    if (!*m || !*sid) return;
    Guard g(gLock);
    for (Sym& s : gSyms) {
        if (s.session == sid) {
            onSeries(s, m, d);
            return;
        }
    }
    if (!gFetchActive) return;
    for (Job& j : gJobs) {
        if (j.session == sid) {
            onJob(j, m, d);
            return;
        }
    }
}

/** The connection is open: stream until it drops, nothing is wanted any more or TradingView goes silent. */
void run(WiFiClientSecure& tls, uint32_t tag) {
    {
        Guard g(gLock);
        for (Sym& s : gSyms) s.session = "", s.loaded = s.completed = s.error = false;
        gWantedDirty = true;  // every wanted symbol gets its series on this connection
    }
    PsString msg;
    uint32_t lastRx = millis();
    bool fatal = false;
    while (!fatal && !gPaused && tls.connected() && WiFi.status() == WL_CONNECTED) {
        // ---- the symbols wanted now ----
        std::vector<String> create, createSession, drop;
        std::vector<Job> send;
        bool none = false;
        {
            Guard g(gLock);
            if (gWantedDirty) {
                gWantedDirty = false;
                std::vector<Sym> next;
                for (const String& w : gWanted) {
                    Sym* have = findSym(w);
                    if (have) {
                        next.push_back(std::move(*have));
                        have->sym = "";
                    } else {
                        next.emplace_back();
                        next.back().sym = w;
                    }
                }
                for (const Sym& s : gSyms) {
                    if (s.sym.length() && s.session.length()) drop.push_back(s.session);
                }
                gSyms.swap(next);
                for (Sym& s : gSyms) {
                    if (s.session.length()) continue;
                    char session[24];
                    snprintf(session, sizeof(session), "cs_s%06lx_%lu", (unsigned long)tag, (unsigned long)gSeq++);
                    s.session = session;
                    create.push_back(s.sym);
                    createSession.push_back(s.session);
                }
            }
            none = gSyms.empty();
            drop.insert(drop.end(), gOrphans.begin(), gOrphans.end());
            gOrphans.clear();
            if (gFetchPending) {
                gFetchPending = false;
                gFetchActive = true;
                gFetchSentAt = millis();
                for (Job& j : gJobs) {
                    char session[24];
                    snprintf(session, sizeof(session), "cs_f%06lx_%lu", (unsigned long)tag, (unsigned long)gSeq++);
                    j.session = session;
                    Job copy;  // (the request only: sent with the lock released)
                    copy.session = j.session;
                    copy.symbol = j.symbol;
                    copy.resolution = j.resolution;
                    copy.bars = j.bars;
                    send.push_back(copy);
                }
            } else if (gFetchActive && millis() - gFetchSentAt > kFetchMs) {
                finishFetchLocked(false);
            }
        }
        for (const String& s : drop) ws::send(tls, ws::cmd("chart_delete_session", {s.c_str()}));
        if (none) return;
        for (size_t i = 0; i < create.size(); i++) createSeries(tls, createSession[i].c_str(), create[i], "1", (int)kBars);
        for (const Job& j : send) createSeries(tls, j.session.c_str(), j.symbol, j.resolution, j.bars);

        // ---- what TradingView sent ----
        if (tls.available() <= 0) {
            if (millis() - lastRx > kSilentMs) {
                Guard g(gLock);
                gLastErr = "TradingView silent";
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (!ws::read(tls, msg, millis() + 8000)) return;
        lastRx = millis();
        size_t pos = 0, start = 0, n = 0;
        while (mkt::nextTvMessage(msg.data(), msg.size(), pos, start, n)) {
            const char* p = msg.data() + start;
            if (n >= 3 && !strncmp(p, "~h~", 3)) {  // heartbeat: echo it
                ws::send(tls, std::string(p, n));
                continue;
            }
            if (n < 8 || *p != '{') continue;
            JsonDocument d(JsonPsramAllocator::instance());
            if (deserializeJson(d, p, n)) continue;
            gMessages = gMessages + 1;
            onMessage(d, fatal);
        }
    }
}

void task(void*) {
    uint32_t retryMs = kRetryMinMs, nextTry = 0;
    for (;;) {
        bool wanted;
        {
            Guard g(gLock);
            wanted = !gWanted.empty();
            if (!wanted) gSyms.clear();
        }
        if (gPaused || !wanted || WiFi.status() != WL_CONNECTED || (int32_t)(millis() - nextTry) < 0) {
            {
                Guard g(gLock);
                finishFetchLocked(true);  // (a read asked for while not connected)
            }
            vTaskDelay(pdMS_TO_TICKS(400));
            continue;
        }
        WiFiClientSecure tls;
        String err;
        const uint32_t t0 = millis();
        if (!ws::open(tls, err, 10000)) {
            Serial.printf("[Stream] %s - again in %lu s\n", err.c_str(), (unsigned long)(retryMs / 1000));
            {
                Guard g(gLock);
                gLastErr = err;
            }
            nextTry = millis() + retryMs;
            retryMs = retryMs * 2 > kRetryMaxMs ? kRetryMaxMs : retryMs * 2;
            continue;
        }
        gConnects = gConnects + 1;
        gConnectedAt = millis();
        gConnected = true;
        Serial.printf("[Stream] TradingView connected in %lu ms\n", (unsigned long)(millis() - t0));
        run(tls, esp_random() & 0xFFFFFF);
        gConnected = false;
        ws::close(tls);
        const uint32_t held = millis() - gConnectedAt;
        {
            Guard g(gLock);
            for (Sym& s : gSyms) s.completed = false;
            finishFetchLocked(true);
            gOrphans.clear();  // (the sessions went with the connection)
        }
        bool still;
        {
            Guard g(gLock);
            still = !gWanted.empty();
        }
        if (gPaused) {
            Serial.println("[Stream] paused for firmware update");
            retryMs = kRetryMinMs;
            continue;
        }
        if (!still) {
            Serial.println("[Stream] closed: nothing to watch");
            retryMs = kRetryMinMs;
            continue;
        }
        gDrops = gDrops + 1;
        if (held > 120000) retryMs = kRetryMinMs;  // it had been working: try again soon
        Serial.printf("[Stream] dropped after %lu s (%s) - again in %lu s\n", (unsigned long)(held / 1000),
                      gLastErr.length() ? gLastErr.c_str() : "closed", (unsigned long)(retryMs / 1000));
        nextTry = millis() + retryMs;
        retryMs = retryMs * 2 > kRetryMaxMs ? kRetryMaxMs : retryMs * 2;
    }
}

}  // namespace

void begin() {
    if (gTask) return;
    gLock = xSemaphoreCreateMutex();
    gFetchDone = xSemaphoreCreateBinary();
    // 12 KB (PSRAM): the TLS handshake and the JSON of a message are on this stack, like the web task's
    if (!gLock || !gFetchDone || !startPsramTask(task, "tvstream", 12288, nullptr, 2, &gTask, 0)) {
        gTask = nullptr;
        Serial.println("[Stream] no task");
    }
}

void setPaused(bool paused) { gPaused = paused; }

void setSymbols(const std::vector<String>& symbols) {
    if (!gLock) return;
    Guard g(gLock);
    if (symbols == gWanted) return;
    gWanted = symbols;
    gWantedDirty = true;
}

bool connected() { return gConnected; }

bool live(const String& symbol) {
    if (!gLock || !gConnected) return false;
    Guard g(gLock);
    const Sym* s = findSym(symbol);
    return s && s->completed && !s->bars.empty() && millis() - s->lastMs <= kLiveMs;
}

bool snapshot(const String& symbol, mkt::Bars& m1, double& price, uint32_t& ageMs, String* name) {
    if (!gLock || !gConnected) return false;
    Guard g(gLock);
    const Sym* s = findSym(symbol);
    if (!s || !s->completed || s->bars.empty()) return false;
    ageMs = millis() - s->lastMs;
    if (ageMs > kLiveMs) return false;
    m1.assign(s->bars.begin(), s->bars.end());
    price = s->price;
    if (name) *name = s->name;
    return true;
}

bool price(const String& symbol, double& price, uint32_t& ageMs) {
    if (!gLock || !gConnected) return false;
    Guard g(gLock);
    const Sym* s = findSym(symbol);
    if (!s || !s->completed || s->bars.empty()) return false;
    ageMs = millis() - s->lastMs;
    price = s->price;
    return ageMs <= kLiveMs;
}

bool fetch(std::vector<Fetch>& reqs, uint32_t timeoutMs) {
    if (reqs.empty()) return true;
    if (!gLock || !gConnected) return false;
    {
        Guard g(gLock);
        if (gFetchPending || gFetchActive) return false;
        gJobs.clear();
        for (const Fetch& r : reqs) {
            gJobs.emplace_back();
            gJobs.back().symbol = r.symbol;
            gJobs.back().resolution = r.resolution;
            gJobs.back().bars = r.bars;
        }
        xSemaphoreTake(gFetchDone, 0);
        gFetchAborted = false;
        gFetchPending = true;
    }
    const bool got = xSemaphoreTake(gFetchDone, pdMS_TO_TICKS(timeoutMs)) == pdTRUE;
    Guard g(gLock);
    const bool ok = got && !gFetchAborted && gJobs.size() == reqs.size();
    if (ok) {
        for (size_t i = 0; i < reqs.size(); i++) {
            reqs[i].ok = gJobs[i].ok;
            reqs[i].out.swap(gJobs[i].out);
            reqs[i].name = gJobs[i].name;
            reqs[i].err = gJobs[i].err;
        }
    } else {
        for (const Job& j : gJobs) {
            if (j.session.length()) gOrphans.push_back(j.session);
        }
    }
    gJobs.clear();
    gFetchPending = gFetchActive = false;
    return ok;
}

bool takeClosed() {
    if (!gLock) return false;
    Guard g(gLock);
    const bool c = gClosed;
    gClosed = false;
    return c;
}

void setLevels(const String& symbol, const std::vector<Level>& levels) {
    if (!gLock) return;
    Guard g(gLock);
    if (Sym* s = findSym(symbol)) s->levels = levels;
}

bool takeHit(LevelHit& out) {
    if (!gLock) return false;
    Guard g(gLock);
    if (gHits.empty()) return false;
    out = gHits.front();
    gHits.erase(gHits.begin());
    return true;
}

void setFastMove(const String& symbol, double distance, uint32_t windowSec, uint32_t quietSec) {
    if (!gLock) return;
    Guard g(gLock);
    if (Sym* s = findSym(symbol)) {
        s->move.distance = distance;
        s->move.windowMs = windowSec * 1000u;
        s->move.quietMs = quietSec * 1000u;
    }
}

bool takeFastMove(FastMove& out) {
    if (!gLock) return false;
    Guard g(gLock);
    if (gMoves.empty()) return false;
    out = gMoves.front();
    gMoves.erase(gMoves.begin());
    return true;
}

void describe(JsonObject o) {
    o["connected"] = (bool)gConnected;
    o["connects"] = gConnects;
    o["drops"] = gDrops;
    o["messages"] = gMessages;
    if (gConnected) o["held_s"] = (millis() - gConnectedAt) / 1000;
    if (!gLock) return;
    Guard g(gLock);
    if (gLastErr.length()) o["last_error"] = gLastErr;
    JsonArray a = o["symbols"].to<JsonArray>();
    for (const Sym& s : gSyms) {
        JsonObject x = a.add<JsonObject>();
        x["symbol"] = s.sym;
        x["live"] = s.completed && millis() - s.lastMs <= kLiveMs;
        x["price"] = s.price;
        x["age_ms"] = millis() - s.lastMs;
        x["m1_bars"] = s.bars.size();
        x["levels"] = s.levels.size();
        if (s.move.distance > 0) x["fast_move_distance"] = s.move.distance;
    }
}

}  // namespace tvstream
