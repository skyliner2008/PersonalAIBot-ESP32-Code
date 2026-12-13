/**
 * @file DayTrade.cpp
 * @brief day_trade (T151): the day-trader-skill workflow on TradingView candles - the opening-range breakout of
 *        today with an exit plan and size, the rule replayed on the past sessions, a Monte Carlo of the trade;
 *        daily chart setups for a list of symbols. A card in the hologram window.
 *        T211: the P4 file on the S3 too (a Wanted takes the timeframe here, not the TradingView resolution) - a
 *        tool in its toolbox (use_tool).
 * @see wiki/11-Data-Tools-and-Cards.md · util/DayTradeMath.h (the math, host tested)
 *
 * The user (2026-11-01): "เรียนรู้ repo นี้ แล้วสร้างเป็น tool เพิ่มให้ ai โดยใช้ข้อมูลจาก tradingview"
 * (github.com/Jakeschincariol/day-trader-skill, MIT). Its broker, budget-file and alert parts are left out: the board
 * places no orders (no broker connection, README) and price_alert already watches prices.
 */

#include <math.h>
#include <time.h>

#include <algorithm>

#include "../util/DayTradeMath.h"
#include "MarketHistory.h"
#include "WebTools.h"
#include "WebToolsCommon.h"

namespace webtools {

namespace {

constexpr uint16_t kUp = 0x2FE8, kDown = 0xF9E7, kDim = 0x9CD3, kWhite = 0xFFFF, kAmber = 0xFE60;
constexpr uint32_t kBarSec = 300;    // 5-minute candles
constexpr uint16_t kIntraday = 2500; // ~32 US / ~46 SET / ~8 crypto sessions
constexpr int kReplays = 2000;

double round2(double v) { return round(v * 100) / 100; }
// (sig6 / fmtPrice: MarketHistory.h, shared with market_chart since T160)
void fmtPx(char* out, size_t n, double v) { fmtPrice(out, n, v); }

/** Thai local "HH:MM" (the board's TZ). */
String hhmm(uint32_t t) {
    const time_t tt = t;
    struct tm lt{};
    localtime_r(&tt, &lt);
    char b[8];
    snprintf(b, sizeof(b), "%02d:%02d", lt.tm_hour, lt.tm_min);
    return b;
}

String dayLabel(uint32_t t) {
    static const char* const kMon[] = {"ม.ค.", "ก.พ.", "มี.ค.", "เม.ย.", "พ.ค.", "มิ.ย.",
                                       "ก.ค.", "ส.ค.", "ก.ย.", "ต.ค.", "พ.ย.", "ธ.ค."};
    const time_t tt = t;
    struct tm lt{};
    localtime_r(&tt, &lt);
    return String(lt.tm_mday) + " " + kMon[lt.tm_mon % 12];
}

void addBox(CardData& card, const char* name, const char* value, uint16_t color = 0) {
    if (card.rows >= CardData::kMaxRows) return;
    CardData::Row& r = card.row[card.rows++];
    copyStr(r.name, sizeof(r.name), name);
    copyStr(r.extra, sizeof(r.extra), value);
    r.color = color;
}

const char* stopTh(const dt::StopSpec& s) {
    switch (s.rule) {
        case dt::StopRule::OrMid: return "กึ่งกลางกรอบ";
        case dt::StopRule::OrRange: return "ขอบกรอบอีกด้าน";
        case dt::StopRule::Pct: return "เปอร์เซ็นต์จากจุดเข้า";
        case dt::StopRule::Atr: return "ATR";
    }
    return "";
}

// ---------------------------------------------------------------- daily setups

void runSetups(JsonObjectConst a, JsonDocument& out, CardData& card) {
    String list = a["symbols"] | (a["symbol"] | "");
    if (list.isEmpty()) {
        setError(out, "ต้องระบุ symbols (คั่นด้วยจุลภาค สูงสุด 8 ตัว)");
        return;
    }
    std::vector<Wanted> want;
    for (int start = 0; start < (int)list.length() && want.size() < 8;) {
        int comma = list.indexOf(',', start);
        if (comma < 0) comma = list.length();
        String tok = list.substring(start, comma);
        tok.trim();
        start = comma + 1;
        if (tok.isEmpty()) continue;
        Wanted w;
        w.token = tok;
        w.tf = mkt::timeframe("1d");
        w.bars = 90;
        want.push_back(w);
    }
    setStage("day_trade: daily bars");
    loadAll(want);
    const uint32_t now = epochNow();
    struct Hit {
        Wanted* w;
        dt::Setups s;
        double turnover;
        String tags;
    };
    std::vector<Hit> hits;
    JsonArray arr = out["result"]["symbols"].to<JsonArray>();
    for (Wanted& w : want) {
        JsonObject o = arr.add<JsonObject>();
        o["symbol"] = w.ok ? w.used : w.token;
        if (!w.ok) {
            o["error"] = w.err;
            continue;
        }
        mkt::Bars& d = *w.chosen;
        // today's candle counts once its session is over: a 24-hour market (bars on Saturdays) after 24 h,
        // the others ~12 h after their open (all of SET / US hours)
        bool allWeek = false;
        for (const mkt::Bar& x : d) {
            const time_t tt = x.t;
            struct tm g{};
            gmtime_r(&tt, &g);
            allWeek = allWeek || g.tm_wday == 6;
        }
        if (now) dt::dropOpenBars(d, allWeek ? 86400 : 12 * 3600, now);
        const dt::Setups s = dt::dailySetups(d);
        o["name"] = w.name;
        if (d.size() < 30) {
            o["error"] = "ประวัติรายวันไม่พอ (ต้องมีอย่างน้อย 30 วัน)";
            continue;
        }
        o["close"] = sig6(s.last);
        o["close_date"] = dayLabel(d.back().t);
        o["rsi14"] = round(s.rsi * 10) / 10;
        JsonArray tags = o["setups"].to<JsonArray>();
        String th;
        auto tag = [&](bool on, const char* id, const char* thai) {
            if (!on) return;
            tags.add(id);
            if (th.length()) th += ", ";
            th += thai;
        };
        tag(s.breakout20, "breakout_20d", "ทะลุจุดสูง 20 วัน");
        tag(s.bullFlag, "bull_flag", "ธงขาขึ้น");
        tag(s.reclaim20, "reclaim_ma20", "กลับเหนือเส้น 20 วัน");
        tag(s.oversold, "oversold", "RSI ต่ำกว่า 30");
        tag(s.bounce, "oversold_bounce", "เด้งจาก RSI ต่ำ");
        hits.push_back({&w, s, s.last * d.back().v, th});
    }
    // setups first, then the most traded (price x volume) - like the scanner's ranking
    std::sort(hits.begin(), hits.end(), [](const Hit& x, const Hit& y) {
        if (x.s.any() != y.s.any()) return x.s.any();
        return x.turnover > y.turnover;
    });
    card.kind = CardData::Table;
    copyStr(card.title, sizeof(card.title), "รูปแบบกราฟรายวัน");
    copyStr(card.subtitle, sizeof(card.subtitle), "TradingView รายวัน • ราคาปิดล่าสุด");
    int found = 0;
    for (const Hit& h : hits) {
        if (card.rows >= CardData::kMaxRows) break;
        CardData::Row& r = card.row[card.rows++];
        // the ticker ("DELTA", "NVDA") - company names are too long for the row; an alias keeps its Thai name
        const int colon = h.w->used.indexOf(':');
        const String tick = h.w->alias ? h.w->name : h.w->used.substring(colon + 1);
        copyStr(r.name, sizeof(r.name), tick.c_str());
        char rsi[16];
        snprintf(rsi, sizeof(rsi), "RSI %.0f", h.s.rsi);
        copyStr(r.extra, sizeof(r.extra), h.tags.length() ? h.tags.c_str() : rsi);
        r.color = h.s.any() ? kUp : kDim;
        found += h.s.any() ? 1 : 0;
    }
    if (!card.rows) {
        card.kind = CardData::None;
        setError(out, "ดึงกราฟรายวันไม่สำเร็จ");
        return;
    }
    out["result"]["with_setups"] = found;
    out["result"]["note"] =
        "รายการนี้คือกราฟที่เข้าเงื่อนไข ไม่ใช่รายการหุ้นที่ควรซื้อ · เล่าตัวที่มีรูปแบบก่อน บอกรูปแบบเป็นภาษาไทยพร้อมราคาปิดและ RSI "
        "ถ้าไม่มีตัวไหนเข้าเงื่อนไขให้บอกตรงๆ · ปิดท้ายด้วยข้อเสนอที่ช่วยต่อได้ 1 อย่าง (ดูเบรกกรอบเปิดตลาดของตัวที่น่าสนใจ ตั้งแจ้งเตือนราคา)";
}

// ---------------------------------------------------------------- opening-range breakout (+ replay, simulation)

void runOrb(JsonObjectConst a, JsonDocument& out, CardData& card, bool oddsCard) {
    const String symbol = a["symbol"] | (a["symbols"] | "");
    if (symbol.isEmpty()) {
        setError(out, "ต้องระบุ symbol");
        return;
    }
    int orMin = a["or_minutes"] | 15;
    if (orMin < 5 || orMin > 120 || orMin % 5) {
        setError(out, "or_minutes ต้องเป็น 5-120 และหารด้วย 5 ลงตัว");
        return;
    }
    const String sideArg = a["side"] | "long";
    const int side = sideArg == "short" ? -1 : (sideArg == "both" ? 0 : 1);
    dt::StopSpec stop;
    if (!dt::parseStop(a["stop"] | "or_mid", stop)) {
        setError(out, "stop ต้องเป็น or_mid, or_range, pct:<เปอร์เซ็นต์> หรือ atr:<เท่า>");
        return;
    }
    double targetR = a["target_r"] | 2.0;
    if (!(targetR >= 0.5 && targetR <= 10)) targetR = 2;
    const double account = a["account"] | 0.0, riskPct = a["risk_percent"] | 1.0;
    double maxLoss = a["max_loss"] | 0.0;
    if (maxLoss <= 0 && account > 0) maxLoss = account * riskPct / 100;

    std::vector<Wanted> want(1);
    want[0].token = symbol;
    want[0].tf = mkt::timeframe("5m");
    want[0].bars = kIntraday;
    setStage("day_trade: 5-minute bars");
    loadAll(want);
    Wanted& w = want[0];
    if (!w.ok) {
        setError(out, w.err.length() ? w.err.c_str() : "ดึงกราฟ 5 นาทีจาก TradingView ไม่สำเร็จ");
        return;
    }
    mkt::Bars& b = *w.chosen;
    const uint32_t now = epochNow();
    if (now) dt::dropOpenBars(b, kBarSec, now);
    const std::vector<dt::Session> ss = dt::sessions(b);
    if (ss.size() < 2) {
        setError(out, "ประวัติ 5 นาทีไม่พอ");
        return;
    }
    const size_t usual = dt::usualSessionBars(ss), minBars = usual * 9 / 10;
    const int orBars = orMin / 5;
    const dt::Session& day = ss.back();
    const bool live = now && now - (b.back().t + kBarSec) < (uint32_t)(w.info.delayMin * 60 + 2 * kBarSec);
    double lot = a["lot"] | 0.0;
    if (lot <= 0) lot = w.used.startsWith("SET:") ? 100 : 1;  // SET's board lot

    dt::Orb o = dt::openingRange(b, day, orBars, side);
    JsonObject r = out["result"].to<JsonObject>();
    r["symbol"] = w.used;
    r["name"] = w.name;
    r["timeframe"] = "5m";
    r["session"] = dayLabel(b[day.first].t);
    r["session_open"] = hhmm(b[day.first].t);
    r["live"] = live;
    if (w.info.delayMin) r["delay_min"] = w.info.delayMin;
    r["last_price"] = sig6(b[day.end - 1].c);
    r["last_bar"] = hhmm(b[day.end - 1].t + kBarSec);
    const char* state;
    uint16_t stateColor = kWhite;
    if (!o.ok) {
        state = "ยังไม่ครบช่วงเปิด";
        stateColor = kDim;
        r["status"] = "forming";
        r["note_range"] = "กรอบเปิดตลาดยังไม่ครบ " + String(orMin) + " นาที";
    } else {
        JsonObject orr = r["opening_range"].to<JsonObject>();
        orr["minutes"] = orMin;
        orr["high"] = sig6(o.hi);
        orr["low"] = sig6(o.lo);
        if (o.trigger >= 0) {
            state = o.dir > 0 ? "ทะลุกรอบขึ้นแล้ว" : "หลุดกรอบลงแล้ว";
            stateColor = o.dir > 0 ? kUp : kDown;
            r["status"] = "triggered";
            JsonObject br = r["breakout"].to<JsonObject>();
            br["direction"] = o.dir > 0 ? "up" : "down";
            br["at"] = hhmm(b[o.trigger].t + kBarSec);
            br["close"] = sig6(o.entry);
            br["pct_beyond_range"] = round2(o.pctOver);
        } else {
            state = live ? "รอสัญญาณ (ยังไม่ทะลุ)" : "วันนี้ไม่ทะลุกรอบ";
            stateColor = kDim;
            r["status"] = live ? "waiting" : "no_breakout";
        }
    }
    // the plan: from the breakout, or (not yet) from the edge of the range it would break
    dt::Plan p;
    size_t entrySlot = day.size() ? day.size() - 1 : 0;
    if (o.ok) {
        const int dir = o.trigger >= 0 ? o.dir : (side < 0 ? -1 : 1);
        dt::Orb e = o;
        if (o.trigger < 0) e.entry = dir > 0 ? o.hi : o.lo;
        const size_t upto = o.trigger >= 0 ? (size_t)o.trigger : day.end - 1;
        const double atrV = dt::sessionAtr(b, day.first, upto);
        p = dt::makePlan(e.entry, dir, dt::stopPrice(e, dir, stop, atrV), targetR, maxLoss, lot);
        if (o.trigger >= 0) entrySlot = (size_t)o.trigger - day.first;
        JsonObject pl = r["plan"].to<JsonObject>();
        if (p.err) {
            pl["error"] = p.err;
        } else {
            pl["entry"] = sig6(p.entry);
            pl["entry_is"] = o.trigger >= 0 ? "breakout close" : "if it closes beyond the range (not triggered)";
            pl["stop"] = sig6(p.stop);
            pl["stop_rule"] = stopTh(stop);
            pl["target"] = sig6(p.target);
            pl["target_r"] = targetR;
            pl["risk_per_share"] = sig6(p.risk);
            if (maxLoss > 0) {
                pl["max_loss"] = round2(maxLoss);
                pl["quantity"] = p.qty;
                pl["lot"] = lot;
                pl["cost"] = round2(p.cost);
                pl["loss_at_stop"] = round2(p.lossAtStop);
                pl["gain_at_target"] = round2(p.gainAtTarget);
                if (!p.qty) pl["quantity_note"] = "เงินที่ยอมเสียน้อยกว่าความเสี่ยงต่อ 1 หน่วยซื้อขาย";
            }
            // out by the usual close, win or lose (5 minutes before a full session's last bar ends)
            for (size_t k = ss.size() - 1; k-- > 0;) {
                if (ss[k].size() < minBars) continue;
                pl["flat_by"] = hhmm(b[ss[k].end - 1].t);
                break;
            }
        }
    }
    // the same rule on every past session, and today's trade simulated
    const dt::History h = dt::replay(b, ss, orBars, side, stop, targetR, minBars);
    JsonObject hi = r["history"].to<JsonObject>();
    hi["sessions"] = h.sessions;
    hi["triggered"] = h.triggered;
    hi["target_first"] = h.target;
    hi["stop_first"] = h.stop;
    hi["neither_by_close"] = h.close;
    hi["avg_r"] = round2(h.avgR);
    const char* verdict = dt::verdictTh(h.target, h.stop, targetR);
    hi["verdict"] = verdict;
    dt::Odds od;
    if (!p.err && o.ok) od = dt::monteCarlo(b, ss, usual, entrySlot, p, kReplays);
    if (od.replays) {
        JsonObject mc = r["simulation"].to<JsonObject>();
        mc["replays"] = od.replays;
        mc["past_sessions_resampled"] = od.pool;
        mc["p_target_first"] = round2(od.pTarget * 100);
        mc["p_stop_first"] = round2(od.pStop * 100);
        mc["p_neither"] = round2(od.pNeither * 100);
        mc["p_green"] = round2(od.pGreen * 100);
        mc["avg_r"] = round2(od.avgR);
        mc["close_p5"] = sig6(od.p5);
        mc["close_median"] = sig6(od.median);
        mc["close_p95"] = sig6(od.p95);
        if (od.pNeither > 0.4) mc["note"] = "มากกว่า 40% จบวันโดยไม่ถึงทั้งเป้าและจุดตัดขาดทุน";
    }
    r["note"] =
        "เล่าเป็นขั้น: กรอบเปิดตลาด → สถานะ (ทะลุแล้วตอนกี่โมง/ยังรอ) → แผน (จุดเข้า ตัดขาดทุน เป้า จำนวน ออกก่อนปิด) → "
        "ผลย้อนหลังและผลจำลอง (เป็นการจำลองจากข้อมูลย้อนหลัง ไม่ใช่การทำนาย) · บอร์ดนี้ไม่ส่งคำสั่งซื้อขาย · "
        "จุดตัดขาดทุนอาจได้ราคาแย่กว่าที่ตั้งในตลาดที่เร็ว · ปิดท้ายด้วยข้อเสนอที่ช่วยต่อได้ 1 อย่าง "
        "(ตั้งแจ้งเตือนราคาที่จุดเข้า/ตัดขาดทุน ลองจุดตัดขาดทุนแบบอื่น ทดสอบย้อนหลัง)" +
        String(w.info.delayMin ? " · ข้อมูล TradingView ช้า " + String(w.info.delayMin) + " นาที" : String(""));

    // ---- the card ----
    // (T211: the S3 has no Trade card - a table: its first row is the state / verdict the P4 shows big, no ladder /
    //  odds bar)
    card.kind = CardData::Table;
    char buf[64], px[24];
    // the ticker in the title ("PTT Public Co., Ltd. • เบรกกรอบเปิดตลาด" is past its 72 bytes); an alias its Thai name
    const String tick = w.alias ? w.name : w.used.substring(w.used.indexOf(':') + 1);
    snprintf(card.title, sizeof(card.title), "%s • %s", tick.c_str(), oddsCard ? "ทดสอบย้อนหลัง" : "เบรกกรอบเปิดตลาด");
    snprintf(card.subtitle, sizeof(card.subtitle), "TradingView 5 นาที • %s • กรอบ %d นาทีแรก%s", dayLabel(b[day.first].t).c_str(),
             orMin, w.info.delayMin ? " • ช้า 15 นาที" : "");
    if (w.info.delayMin && w.info.delayMin != 15) {
        snprintf(card.subtitle, sizeof(card.subtitle), "TradingView 5 นาที • %s • กรอบ %d นาทีแรก • ช้า %d นาที",
                 dayLabel(b[day.first].t).c_str(), orMin, w.info.delayMin);
    }
    if (!oddsCard) {
        fmtPx(px, sizeof(px), b[day.end - 1].c);
        snprintf(buf, sizeof(buf), "%s", state);
        addBox(card, buf, px, stateColor);
        if (o.ok && !p.err) {
            fmtPx(px, sizeof(px), p.entry);
            addBox(card, o.trigger >= 0 ? "เข้า" : "เข้าถ้าทะลุ", px);
            fmtPx(px, sizeof(px), p.stop);
            addBox(card, "ตัดขาดทุน", px, kDown);
            snprintf(buf, sizeof(buf), "เป้า %.3gR", targetR);
            fmtPx(px, sizeof(px), p.target);
            addBox(card, buf, px, kUp);
            if (maxLoss > 0) snprintf(buf, sizeof(buf), "%ld", p.qty);
            else snprintf(buf, sizeof(buf), "-");
            addBox(card, "จำนวน", buf);
            snprintf(buf, sizeof(buf), "เป้า %d / ตัด %d", h.target, h.stop);
            addBox(card, "ย้อนหลัง", buf, h.target >= h.stop ? kUp : kDown);
            if (od.replays) snprintf(buf, sizeof(buf), "เป้าก่อน %.0f%%", od.pTarget * 100);
            else snprintf(buf, sizeof(buf), "-");
            addBox(card, "จำลอง", buf, kAmber);
        } else if (o.ok) {
            fmtPx(px, sizeof(px), o.hi);
            addBox(card, "กรอบบน", px);
            fmtPx(px, sizeof(px), o.lo);
            addBox(card, "กรอบล่าง", px);
            addBox(card, "แผน", p.err ? p.err : "-", kDown);
        }
    } else {
        const double gap = h.target + h.stop > 0 ? (double)h.target / (h.target + h.stop) - 1 / (1 + targetR) : 0;
        if (od.replays) snprintf(buf, sizeof(buf), "เป้าก่อน %.0f%%", od.pTarget * 100);
        else copyStr(buf, sizeof(buf), "-");
        addBox(card, verdict, buf, fabs(gap) < 0.05 ? kDim : (gap > 0 ? kUp : kDown));
        snprintf(buf, sizeof(buf), "%d วัน", h.sessions);
        addBox(card, "ย้อนหลัง", buf);
        snprintf(buf, sizeof(buf), "%d ครั้ง", h.triggered);
        addBox(card, "เข้าเงื่อนไข", buf);
        snprintf(buf, sizeof(buf), "%d", h.target);
        addBox(card, "ถึงเป้าก่อน", buf, kUp);
        snprintf(buf, sizeof(buf), "%d", h.stop);
        addBox(card, "โดนตัดก่อน", buf, kDown);
        snprintf(buf, sizeof(buf), "%d", h.close);
        addBox(card, "ไม่ถึงทั้งคู่", buf, kDim);
        snprintf(buf, sizeof(buf), "%+.2fR", h.avgR);
        addBox(card, "เฉลี่ยต่อครั้ง", buf, h.avgR >= 0 ? kUp : kDown);
        if (od.replays) {
            snprintf(buf, sizeof(buf), "%.0f%%", od.pGreen * 100);
            addBox(card, "จำลอง: กำไร", buf, kAmber);
            fmtPx(px, sizeof(px), od.median);
            addBox(card, "ราคาปิดกลาง", px);
        }
    }
}

}  // namespace

void runDayTrade(JsonObjectConst a, JsonDocument& out, CardData& card) {
    const String action = a["action"] | "orb";
    if (action == "setups" || action == "scan") return runSetups(a, out, card);
    if (action == "orb" || action == "plan") return runOrb(a, out, card, false);
    if (action == "backtest" || action == "odds" || action == "timemachine") return runOrb(a, out, card, true);
    setError(out, "action ต้องเป็น orb, backtest หรือ setups");
}

}  // namespace webtools
