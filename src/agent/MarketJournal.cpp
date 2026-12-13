/**
 * @file MarketJournal.cpp
 * @brief market_signals (T160): the strategy signals the board gives are kept (signals.jsonl in the agent dir) and
 *        replayed on the candles after them (stats); watches check charts every few minutes and speak up when a new
 *        buy / sell appears; the journal goes out as CSV, settings come in from a file
 *        T211: the P4 file on the S3 too (a Wanted takes the timeframe here) - a tool in its toolbox (use_tool).
 * @see wiki/19-ESP32-P4-JC4880P443C.md · util/SignalJournal.h (the replay, host tested) · the PersonalAIBot app's
 *      trading_signal_stats / trading_signal_anticipation / trading_signal_data_export / trading_signal_config_import
 *
 * Only on the webTools task (like price alerts): the watches run in its idle time, one TradingView request for all.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "../util/JsonFile.h"
#include "../util/MarketSignals.h"
#include "../util/SignalJournal.h"
#include "MarketHistory.h"
#include "WebTools.h"
#include "WebToolsCommon.h"

namespace webtools {

const char* gJournalDir = "";

namespace {

constexpr int kMaxWatches = 6;
constexpr size_t kMaxEntries = 150;  // the last ones replayed by stats
constexpr int kMaxEvalCharts = 6;    // symbol x timeframe pairs fetched for one stats call
constexpr uint16_t kUp = 0x2FE8, kDown = 0xF9E7, kDim = 0x9CD3;

String pathOf(const char* name) { return String(gJournalDir) + "/" + name; }

struct Entry {
    uint32_t t = 0;
    String sym, name, tf;
    int c = 0;  // consensus -2 .. +2
    double px = 0, atr = 0;
    bool watch = false;  // from a watch (else asked for)
};

journal::Config loadConfig() {
    journal::Config c;
    JsonDocument d(JsonPsramAllocator::instance());
    if (*gJournalDir && jsonfile::load(pathOf("signal_config.json").c_str(), d)) {
        c.slAtr = d["sl_atr"] | c.slAtr;
        c.tpAtr = d["tp_atr"] | c.tpAtr;
        c.minConsensus = d["min_consensus"] | c.minConsensus;
        c.checkMinutes = d["check_minutes"] | c.checkMinutes;
    }
    return journal::clampConfig(c);
}

void configJson(const journal::Config& c, JsonObject o) {
    o["sl_atr"] = c.slAtr;
    o["tp_atr"] = c.tpAtr;
    o["min_consensus"] = c.minConsensus;
    o["check_minutes"] = c.checkMinutes;
}

size_t readEntries(std::vector<Entry>& out) {
    out.clear();
    FILE* f = *gJournalDir ? fopen(pathOf("signals.jsonl").c_str(), "r") : nullptr;
    if (!f) return 0;
    char line[320];
    while (fgets(line, sizeof(line), f)) {
        JsonDocument d(JsonPsramAllocator::instance());
        if (deserializeJson(d, line)) continue;
        Entry e;
        e.t = d["t"] | 0u;
        e.sym = d["sym"] | "";
        e.name = d["name"] | "";
        e.tf = d["tf"] | "1d";
        e.c = d["c"] | 0;
        e.px = d["px"] | 0.0;
        e.atr = d["atr"] | 0.0;
        e.watch = d["w"] | false;
        if (!e.t || e.sym.isEmpty() || !e.c) continue;
        out.push_back(e);
        if (out.size() > kMaxEntries) out.erase(out.begin());
    }
    fclose(f);
    return out.size();
}

const char* dirTh(int c) { return c > 0 ? (c >= 2 ? "ซื้อแรง" : "ซื้อ") : (c <= -2 ? "ขายแรง" : "ขาย"); }

/** One candle of the timeframe, in seconds (TradingView resolution: minutes, or D / W). */
uint32_t barSeconds(const char* tfKey) {
    const mkt::Timeframe* tf = mkt::timeframe(tfKey);
    if (!tf) return 3600;
    const char* r = tf->tv;
    if (strchr(r, 'W')) return 7 * 86400;
    if (strchr(r, 'D')) return 86400;
    const int m = atoi(r);
    return m > 0 ? (uint32_t)m * 60 : 3600;
}

// T164: the signals kept lately (RAM; filled from the file once) - asking for the same chart again within one candle
// journaled the same setup again, and stats counted it as many trades
struct Recent {
    String sym, tf;
    int dir = 0;
    uint32_t t = 0;
};
Recent gRecent[16];
bool gRecentLoaded = false;
uint8_t gRecentNext = 0;

void remember(const String& sym, const String& tf, int dir, uint32_t t) {
    Recent& r = gRecent[gRecentNext++ % 16];
    r.sym = sym, r.tf = tf, r.dir = dir, r.t = t;
}

bool seenLately(const String& sym, const String& tf, int dir, uint32_t now) {
    if (!gRecentLoaded) {
        gRecentLoaded = true;
        std::vector<Entry> es;
        readEntries(es);
        for (size_t i = es.size() > 16 ? es.size() - 16 : 0; i < es.size(); i++) {
            remember(es[i].sym, es[i].tf, es[i].c > 0 ? 1 : -1, es[i].t);
        }
    }
    const uint32_t window = std::max<uint32_t>(barSeconds(tf.c_str()), 300);
    for (const Recent& r : gRecent) {
        if (r.t && r.dir == dir && r.sym == sym && r.tf == tf && now >= r.t && now - r.t < window) return true;
    }
    return false;
}

// T164: the journal is appended to for good; past this size it is cut to its last lines (stats uses 150 of them -
// it used to read and parse the whole, ever-growing file)
constexpr long kJournalMaxBytes = 64 * 1024;
constexpr size_t kJournalKeepLines = 300;

void trimJournal() {
    const String path = pathOf("signals.jsonl"), tmp = pathOf("signals.tmp");
    FILE* in = fopen(path.c_str(), "r");
    if (!in) return;
    std::vector<String> keep;
    char line[320];
    while (fgets(line, sizeof(line), in)) {
        keep.push_back(line);
        if (keep.size() > kJournalKeepLines) keep.erase(keep.begin());
    }
    fclose(in);
    FILE* out = fopen(tmp.c_str(), "w");
    if (!out) return;
    bool ok = true;
    for (const String& s : keep) ok = ok && fputs(s.c_str(), out) >= 0;
    ok = fclose(out) == 0 && ok;
    if (!ok) {
        remove(tmp.c_str());
        return;
    }
    remove(path.c_str());  // (FAT: rename does not replace)
    rename(tmp.c_str(), path.c_str());
}

/** One CSV field: in quotes, with its quotes doubled. */
String csvField(const String& s) {
    String q = s;
    q.replace("\"", "\"\"");
    return "\"" + q + "\"";
}

}  // namespace

void journalSignal(const String& sym, const String& name, const char* tfKey, int consensus, double price, double atr,
                   bool fromWatch) {
    if (!*gJournalDir || !consensus || !(price > 0) || !(atr > 0)) return;
    const uint32_t now = epochNow();
    if (!now) return;  // (stats needs the time of the signal)
    const int dir = consensus > 0 ? 1 : -1;
    if (seenLately(sym, tfKey, dir, now)) return;
    FILE* f = fopen(pathOf("signals.jsonl").c_str(), "a");
    if (!f) return;
    remember(sym, tfKey, dir, now);
    JsonDocument d(JsonPsramAllocator::instance());
    d["t"] = now;
    d["sym"] = sym;
    d["name"] = name;
    d["tf"] = tfKey;
    d["c"] = consensus;
    d["px"] = sig6(price);
    d["atr"] = sig6(atr);
    if (fromWatch) d["w"] = true;
    String s;
    serializeJson(d, s);
    fprintf(f, "%s\n", s.c_str());
    const long size = ftell(f);
    fclose(f);
    if (size > kJournalMaxBytes) trimJournal();
}

bool hasSignalWatches() {
    JsonDocument d(JsonPsramAllocator::instance());
    return *gJournalDir && jsonfile::load(pathOf("signal_watch.json").c_str(), d) && d["watches"].size() > 0;
}

uint32_t signalCheckMs() { return (uint32_t)loadConfig().checkMinutes * 60000u; }

bool checkSignalWatches(String& message) {
    JsonDocument db(JsonPsramAllocator::instance());
    const String path = pathOf("signal_watch.json");
    if (!*gJournalDir || !jsonfile::load(path.c_str(), db)) return false;
    JsonArray ws = db["watches"];
    if (!ws.size()) return false;
    const journal::Config cfg = loadConfig();
    std::vector<Wanted> want(ws.size());
    std::vector<const mkt::Timeframe*> tfs(ws.size());
    for (size_t i = 0; i < ws.size(); i++) {
        tfs[i] = mkt::timeframe(ws[i]["tf"] | "1h");
        if (!tfs[i]) tfs[i] = mkt::timeframe("1h");
        want[i].token = ws[i]["sym"] | "";
        want[i].tf = tfs[i];  // (the P4 takes the TradingView resolution; the S3 the timeframe, for Yahoo too)
        want[i].bars = tfs[i]->bars;
    }
    setStage("signal_watch");
    loadAll(want);
    bool changed = false, said = false;
    for (size_t i = 0; i < ws.size(); i++) {
        if (!want[i].ok) continue;
        if (want[i].used.length() && String(ws[i]["sym"] | "") != want[i].used) {  // T164: the exchange now known
            ws[i]["sym"] = want[i].used;
            changed = true;
        }
        const mkt::Bars& b = *want[i].chosen;
        const mkt::Signals g = mkt::signals(b);
        if (!g.valid) continue;
        const int last = ws[i]["last"] | 0;
        const int now = abs(g.consensus) >= cfg.minConsensus ? g.consensus : 0;
        if (now == last) continue;
        ws[i]["last"] = now;
        changed = true;
        if (!now) continue;  // back to neutral: remembered, not announced
        const double atr = mkt::atr(b, 14);
        journalSignal(want[i].used, want[i].name, tfs[i]->key, now, b.back().c, atr, true);
        char px[24];
        fmtPrice(px, sizeof(px), b.back().c);
        char line[200];
        snprintf(line, sizeof(line), "%sสัญญาณใหม่ %s %s: %s ที่ %s (%s)", said ? " · " : "", want[i].name.c_str(),
                 tfs[i]->label, dirTh(now), px, mkt::regimeTh(g.regime));
        message += line;
        said = true;
    }
    if (changed) jsonfile::save(path.c_str(), db);
    setStage("idle");
    return said;
}

void runMarketSignals(JsonObjectConst a, JsonDocument& out, CardData& card) {
    if (!*gJournalDir) {
        setError(out, "ไม่มีที่เก็บข้อมูล (SD/แฟลช)");
        return;
    }
    const String action = a["action"] | "stats";
    JsonObject r = out["result"].to<JsonObject>();
    const String wpath = pathOf("signal_watch.json");
    JsonDocument db(JsonPsramAllocator::instance());
    jsonfile::load(wpath.c_str(), db);
    if (!db["watches"].is<JsonArray>()) db["watches"].to<JsonArray>();
    JsonArray ws = db["watches"];

    if (action == "watch" || action == "unwatch") {
        const String sym = a["symbol"] | "";
        const mkt::Timeframe* tf = mkt::timeframe(a["timeframe"] | "1h");
        if (sym.isEmpty() || !tf) {
            setError(out, "ต้องมี symbol (และ timeframe 5m 15m 1h 4h 1d 1w)");
            return;
        }
        String used = sym;  // the exact TradingView symbol, so the watch and the journal agree
        String cands[3];
        const char* alias = nullptr;
        const int nc = tickerCandidates(sym, cands, &alias);
        if (nc == 1) used = cands[0];
        // T164: a watch is found by any form of its name - "BTCUSDT" is kept as typed until its first check finds
        // the exchange (BINANCE:BTCUSDT), and either may come back here
        auto same = [&](const String& stored) {
            if (stored == used || stored == sym) return true;
            for (int k = 0; k < nc; k++) {
                if (stored == cands[k]) return true;
            }
            String s2[3];
            const char* al2 = nullptr;
            const int n2 = tickerCandidates(stored, s2, &al2);
            for (int k = 0; k < n2; k++) {
                if (s2[k] == used) return true;
            }
            return false;
        };
        for (size_t i = 0; i < ws.size(); i++) {
            if (same(String(ws[i]["sym"] | "")) && String(ws[i]["tf"] | "") == tf->key) {
                if (action == "unwatch") ws.remove(i);
                r["status"] = action == "unwatch" ? "removed" : "already watched";
                jsonfile::save(wpath.c_str(), db);
                return;
            }
        }
        if (action == "unwatch") {
            setError(out, "ไม่ได้เฝ้ากราฟนี้อยู่");
            return;
        }
        if ((int)ws.size() >= kMaxWatches) {
            setError(out, "เฝ้าได้สูงสุด 6 กราฟ - เลิกเฝ้าอันเก่าก่อน");
            return;
        }
        JsonObject w = ws.add<JsonObject>();
        w["sym"] = used;
        w["tf"] = tf->key;
        w["last"] = 0;
        jsonfile::save(wpath.c_str(), db);
        r["status"] = "watching";
        r["symbol"] = used;
        r["timeframe"] = tf->label;
        r["check_every_min"] = loadConfig().checkMinutes;
        r["note"] = "บอกผู้ใช้สั้นๆ ว่าเครื่องจะเฝ้ากราฟนี้ และจะปลุก/พูดเตือนเองเมื่อเกิดสัญญาณซื้อหรือขายใหม่";
        return;
    }
    if (action == "watches") {
        JsonArray arr = r["watches"].to<JsonArray>();
        for (JsonObjectConst w : ws) {
            JsonObject o = arr.add<JsonObject>();
            o["symbol"] = w["sym"];
            o["timeframe"] = w["tf"];
            const int last = w["last"] | 0;
            o["state"] = last ? dirTh(last) : "รอสัญญาณ";
        }
        configJson(loadConfig(), r["config"].to<JsonObject>());
        return;
    }

    std::vector<Entry> es;
    readEntries(es);
    if (action == "export") {
        const String csv = pathOf("signals.csv");
        FILE* f = fopen(csv.c_str(), "w");
        if (!f) {
            setError(out, "เขียนไฟล์ไม่ได้");
            return;
        }
        fprintf(f, "time,symbol,name,timeframe,signal,price,atr,source\n");
        for (const Entry& e : es) {
            fprintf(f, "%s,%s,%s,%s,%d,%.6g,%.6g,%s\n", thaiDateTime(e.t).c_str(), csvField(e.sym).c_str(),
                    csvField(e.name).c_str(), e.tf.c_str(), e.c, e.px, e.atr, e.watch ? "watch" : "asked");
        }
        fclose(f);
        r["file"] = csv;
        r["rows"] = (uint32_t)es.size();
        r["note"] = "บอกผู้ใช้ว่าไฟล์อยู่ที่การ์ด SD (ดึงได้จากแท็บไฟล์ SD ของ ESP32-AI Studio)";
        return;
    }
    if (action == "import") {
        // the settings as JSON in `config`, else the file the user put next to the journal
        JsonDocument d(JsonPsramAllocator::instance());
        const char* text = a["config"] | "";
        const bool ok = *text ? !deserializeJson(d, text) : jsonfile::load(pathOf("signal_config.json").c_str(), d);
        if (!ok || !d.is<JsonObject>()) {
            setError(out, *text ? "config ไม่ใช่ JSON" : "ไม่พบ signal_config.json ในโฟลเดอร์ agent ของการ์ด SD");
            return;
        }
        journal::Config c = loadConfig();
        c.slAtr = d["sl_atr"] | c.slAtr;
        c.tpAtr = d["tp_atr"] | c.tpAtr;
        c.minConsensus = d["min_consensus"] | c.minConsensus;
        c.checkMinutes = d["check_minutes"] | c.checkMinutes;
        c = journal::clampConfig(c);
        JsonDocument save(JsonPsramAllocator::instance());
        configJson(c, save.to<JsonObject>());
        jsonfile::save(pathOf("signal_config.json").c_str(), save);
        configJson(c, r["config"].to<JsonObject>());
        r["note"] = "บอกผู้ใช้ค่าที่ใช้ตอนนี้ (stop / target เป็นเท่าของ ATR, ความแรงขั้นต่ำ, เฝ้าทุกกี่นาที)";
        return;
    }

    // ---- stats: every kept signal replayed on the candles after it ----
    if (es.empty()) {
        setError(out, "ยังไม่มีสัญญาณที่บันทึกไว้ (ดู market_chart view signals หรือสั่ง market_signals watch ก่อน)");
        return;
    }
    const journal::Config cfg = loadConfig();
    struct Chart {
        String sym, tf;
    };
    std::vector<Chart> charts;
    for (auto it = es.rbegin(); it != es.rend() && (int)charts.size() < kMaxEvalCharts; ++it) {
        bool have = false;
        for (const Chart& c : charts) have = have || (c.sym == it->sym && c.tf == it->tf);
        if (!have) charts.push_back({it->sym, it->tf});
    }
    std::vector<Wanted> want(charts.size());
    for (size_t i = 0; i < charts.size(); i++) {
        const mkt::Timeframe* tf = mkt::timeframe(charts[i].tf.c_str());
        want[i].token = charts[i].sym;
        want[i].tf = tf ? tf : mkt::timeframe("1h");
        want[i].bars = tf ? tf->bars : 300;
    }
    setStage("market_signals: stats");
    loadAll(want, true);
    journal::Stats all, strong, normal;
    JsonArray per = r["by_chart"].to<JsonArray>();
    for (size_t i = 0; i < charts.size(); i++) {
        journal::Stats s;
        for (const Entry& e : es) {
            if (e.sym != charts[i].sym || e.tf != charts[i].tf) continue;
            const journal::Outcome o = want[i].ok ? journal::evaluate(*want[i].chosen, e.t, e.c > 0 ? 1 : -1, e.px, e.atr, cfg)
                                                  : journal::Outcome();
            s.add(o);
            all.add(o);
            (abs(e.c) >= 2 ? strong : normal).add(o);
        }
        JsonObject o = per.add<JsonObject>();
        o["symbol"] = charts[i].sym;
        o["timeframe"] = charts[i].tf;
        o["signals"] = s.total;
        o["wins"] = s.wins, o["losses"] = s.losses, o["open"] = s.open;
        if (!isnan(s.winRate())) o["win_rate_pct"] = (int)lround(s.winRate());
        if (!want[i].ok) o["error"] = want[i].err;
        if (card.rows < CardData::kMaxRows - 1) {
            CardData::Row& row = card.row[card.rows++];
            snprintf(row.name, sizeof(row.name), "%s • %s", want[i].ok ? want[i].name.c_str() : charts[i].sym.c_str(),
                     charts[i].tf.c_str());
            if (s.wins + s.losses) snprintf(row.extra, sizeof(row.extra), "ชนะ %d/%d", s.wins, s.wins + s.losses);
            else snprintf(row.extra, sizeof(row.extra), "เปิดอยู่ %d", s.open);
            row.color = s.wins + s.losses ? (s.winRate() >= 50 ? kUp : kDown) : kDim;
        }
    }
    r["signals"] = all.total;
    r["closed"] = all.wins + all.losses;
    r["wins"] = all.wins, r["losses"] = all.losses, r["open"] = all.open;
    if (!isnan(all.winRate())) r["win_rate_pct"] = round(all.winRate() * 10) / 10;
    if (!isnan(all.avgR())) r["avg_r"] = round(all.avgR() * 100) / 100;  // per closed signal, in risk units
    if (strong.wins + strong.losses) r["strong_win_rate_pct"] = (int)lround(strong.winRate());
    if (normal.wins + normal.losses) r["normal_win_rate_pct"] = (int)lround(normal.winRate());
    configJson(cfg, r["rules"].to<JsonObject>());
    card.kind = CardData::Table;
    copyStr(card.title, sizeof(card.title), "สถิติสัญญาณที่บันทึกไว้");
    if (all.wins + all.losses) {
        snprintf(card.subtitle, sizeof(card.subtitle), "ชนะ %.0f%% (%d/%d) • เฉลี่ย %+.2fR • เปิดอยู่ %d", all.winRate(),
                 all.wins, all.wins + all.losses, all.avgR(), all.open);
    } else {
        snprintf(card.subtitle, sizeof(card.subtitle), "%d สัญญาณ ยังไม่มีตัวไหนถึงเป้า/จุดตัดขาดทุน", all.total);
    }
    r["note"] = "จอแสดงสถิติ เล่าอัตราชนะ ค่าเฉลี่ย R และกราฟที่ดี/แย่ที่สุด (target / stop = เท่าของ ATR ตอนเกิดสัญญาณ; "
                "แท่งเดียวที่โดนทั้งคู่นับเป็นขาดทุน) แล้วชวนต่อ 1 อย่าง ห้ามปิดด้วยคำเตือนการลงทุน";
}

}  // namespace webtools
