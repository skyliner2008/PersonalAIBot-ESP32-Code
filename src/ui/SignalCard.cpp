/**
 * @file SignalCard.cpp
 * @brief T190: the market_anticipation signal card (320 x 240): order + confidence, entry / TP / SL, one-line reason.
 */

#include "SignalCard.h"

#include <math.h>
#include <string.h>
#include <time.h>

#include <new>
#include <vector>

#include "../app/AppConfig.h"
#include "../util/PsramAlloc.h"
#include "../util/TextWrap.h"

SignalCardScreen& gSignalCard = *new (psramMalloc(sizeof(SignalCardScreen))) SignalCardScreen();

namespace {

constexpr uint16_t BUY_COL = 0x3DEE;   // soft sage/mint green (non-glaring)
constexpr uint16_t SELL_COL = 0xE30C;  // soft coral red (non-glaring)
constexpr uint16_t TRACK = 0x2124;     // the confidence bar's background

struct Guard {
    explicit Guard(SemaphoreHandle_t m) : m(m) { xSemaphoreTake(m, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(m); }
    SemaphoreHandle_t m;
};

/** "Gold Spot / U.S. Dollar (OANDA)" -> "Gold Spot" (the long TradingView names do not fit a title). */
void shortName(char* out, size_t n, const char* name, const char* symbol) {
    const char* src = name && name[0] ? name : (symbol ? symbol : "");
    size_t len = strlen(src);
    for (const char* cut : {" / ", " ("}) {
        const char* at = strstr(src, cut);
        if (at && (size_t)(at - src) < len && at > src) len = (size_t)(at - src);
    }
    if (len >= n) len = n - 1;
    while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) len--;  // never split a Thai character
    memcpy(out, src, len);
    out[len] = '\0';
}

uint16_t confidenceColor(int c) { return c >= 70 ? BUY_COL : (c >= 50 ? ui::WARN : ui::DIM); }

}  // namespace

void SignalCardScreen::begin() { _lock = xSemaphoreCreateMutex(); }

void SignalCardScreen::show(const SignalCardData& d) {
    if (!_lock) return;
    Guard g(_lock);
    memcpy(&_next, &d, sizeof(SignalCardData));
    _pending = true;
}

void SignalCardScreen::activate() {
    if (!_lock) return;
    Guard g(_lock);
    memcpy(&_cur, &_next, sizeof(SignalCardData));
    _pending = false;
    _pinned = false;
    _shownAt = millis();
    _closeAt = _shownAt + kHoldMs;
}

bool SignalCardScreen::hitClose(int16_t x, int16_t y) { return x >= ui::W - 64 && y < ui::kTitleH + 12; }

void SignalCardScreen::onTouch(const TouchEvent& e) {
    if (e.type != TouchEvent::Tap) return;
    if (hitClose(e.x, e.y)) {
        gUi.pop();
        return;
    }
    _pinned = true;  // the user is reading it: it stays until ✕
}

void SignalCardScreen::drawBox(LGFX_Sprite& c, int x, int y, int w, int h, const char* label, const char* value, float pct,
                               uint16_t col) {
    c.fillRoundRect(x, y, w, h, 8, ui::PANEL);
    c.drawRoundRect(x, y, w, h, 8, col);
    c.setFont(&fonts::FreeSansBold9pt7b);
    c.setTextDatum(textdatum_t::middle_left);
    c.setTextColor(col);
    c.drawString(label, x + 8, y + 12);
    char b[16];
    snprintf(b, sizeof(b), "%+.2f%%", pct);
    c.setFont(&fonts::Font2);
    c.setTextDatum(textdatum_t::middle_right);
    c.setTextColor(ui::DIM);
    c.drawString(b, x + w - 8, y + 12);
    gUi.drawFitted(c, value, x + 8, y + h - 14, w - 16, &fonts::FreeSansBold12pt7b, ui::TEXT);
}

void SignalCardScreen::draw(LGFX_Sprite& c) {
    const uint32_t now = millis();
    const SignalCardData& d = _cur;
    const bool buy = d.bias > 0;
    const uint16_t side = buy ? BUY_COL : SELL_COL;
    c.fillScreen(ui::BG);

    // ---- title bar: what it is, pinned or not, the close button ----
    c.fillRect(0, 0, ui::W, ui::kTitleH, ui::PANEL);
    c.fillRect(0, 0, 5, ui::kTitleH, side);
    c.drawFastHLine(0, ui::kTitleH - 1, ui::W, ui::LINE);
    gUi.drawFitted(c, "สัญญาณคาดการณ์", 14, ui::kTitleH / 2, ui::W - (_pinned ? 112 : 58), gUi.thai26(), ui::TEXT);
    if (_pinned) gUi.drawFitted(c, "ค้างไว้", ui::W - 46, ui::kTitleH / 2, 56, gUi.thai20(), ui::WARN, textdatum_t::middle_right);
    const int xc = ui::W - 22, yc = ui::kTitleH / 2;
    c.fillCircle(xc, yc, 13, ui::PANEL_HI);
    for (int t = -1; t <= 1; t++) {
        c.drawLine(xc - 6 + t, yc - 6, xc + 6 + t, yc + 6, ui::TEXT);
        c.drawLine(xc + 6 + t, yc - 6, xc - 6 + t, yc + 6, ui::TEXT);
    }

    // ---- the body pops up: slides 24 px up over a quarter of a second ----
    float in = (now - _shownAt) / 260.0f;
    in = in >= 1 ? 1 : 1 - (1 - in) * (1 - in) * (1 - in);
    const int oy = (int)((1 - in) * 24);

    // name + timeframe / time
    char name[48];
    shortName(name, sizeof(name), d.name, d.symbol);
    char meta[32];
    const time_t t = (time_t)(d.epoch ? d.epoch : time(nullptr));
    struct tm lt {};
    localtime_r(&t, &lt);
    snprintf(meta, sizeof(meta), "%s • %02d:%02d", d.timeframe, lt.tm_hour, lt.tm_min);
    c.setFont(gUi.thai20());
    const int metaW = c.textWidth(meta);
    gUi.drawFitted(c, name, 10, 50 + oy, ui::W - 28 - metaW, gUi.thai26(), ui::TEXT);
    gUi.drawFitted(c, meta, ui::W - 10, 50 + oy, metaW + 4, gUi.thai20(), ui::DIM, textdatum_t::middle_right);

    // the order (narrower pill on 240x240 so "ความมั่นใจ" + "72%" never collide)
    const int py = 68 + oy;
    const bool compact = ui::W < 280;
    const int pillW = compact ? 92 : 124;
    const int bx = 10 + pillW + (compact ? 10 : 12);
    c.fillRoundRect(10, py, pillW, 46, 10, side);
    c.setFont(compact ? (const lgfx::IFont*)&fonts::FreeSansBold12pt7b : (const lgfx::IFont*)&fonts::FreeSansBold18pt7b);
    c.setTextDatum(textdatum_t::middle_center);
    c.setTextColor(ui::BG);
    c.drawString(buy ? "BUY" : "SELL", 10 + pillW / 2, py + 24);

    // the confidence: number + bar
    c.setFont(gUi.thai20());
    c.setTextDatum(textdatum_t::middle_left);
    c.setTextColor(ui::DIM);
    c.drawString("ความมั่นใจ", bx, py + 12);
    char conf[8];
    if (d.confidence >= 0) snprintf(conf, sizeof(conf), "%d%%", (int)d.confidence);
    else snprintf(conf, sizeof(conf), "-");
    c.setFont(compact ? (const lgfx::IFont*)&fonts::FreeSansBold9pt7b : (const lgfx::IFont*)&fonts::FreeSansBold12pt7b);
    c.setTextDatum(textdatum_t::middle_right);
    c.setTextColor(d.confidence >= 0 ? confidenceColor(d.confidence) : ui::DIM);
    c.drawString(conf, ui::W - 10, py + 13);
    const int bw = ui::W - 10 - bx, by = py + 32;
    c.fillRoundRect(bx, by, bw, 10, 5, TRACK);
    if (d.confidence > 0) c.fillRoundRect(bx, by, bw * d.confidence / 100 < 10 ? 10 : bw * d.confidence / 100, 10, 5, confidenceColor(d.confidence));

    // entry + reward : risk
    const int ey = 132 + oy;
    c.setFont(gUi.thai20());
    c.setTextDatum(textdatum_t::middle_left);
    c.setTextColor(ui::DIM);
    c.drawString("เข้าที่", 12, ey);
    char rr[16] = "";
    if (d.rr > 0) snprintf(rr, sizeof(rr), "RR 1:%.2f", d.rr);
    c.setFont(&fonts::FreeSansBold9pt7b);
    const int rrW = rr[0] ? c.textWidth(rr) : 0;
    gUi.drawFitted(c, d.entry, 62, ey, ui::W - 84 - rrW, &fonts::FreeSansBold12pt7b, ui::TEXT);
    if (rr[0]) gUi.drawFitted(c, rr, ui::W - 10, ey, rrW + 4, &fonts::FreeSansBold9pt7b, ui::ACCENT, textdatum_t::middle_right);

    // TP | SL
    const int boxY = 150 + oy, boxW = (ui::W - 26) / 2;
    drawBox(c, 10, boxY, boxW, 44, "TP", d.tp, d.tpPct, BUY_COL);
    drawBox(c, 16 + boxW, boxY, boxW, 44, "SL", d.sl, d.slPct, SELL_COL);

    // the AI's one-line reason, two lines at most
    if (d.summary[0]) {
        c.setFont(gUi.thai20());
        auto widthOf = [&](uint32_t cp) -> int {
            char b[5] = {0};
            if (cp < 0x80) b[0] = (char)cp;
            else if (cp < 0x800) b[0] = (char)(0xC0 | (cp >> 6)), b[1] = (char)(0x80 | (cp & 0x3F));
            else b[0] = (char)(0xE0 | (cp >> 12)), b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)), b[2] = (char)(0x80 | (cp & 0x3F));
            return c.textWidth(b);
        };
        const std::vector<textwrap::Line> lines = textwrap::wrap(d.summary, strlen(d.summary), ui::W - 20, widthOf);
        c.setTextDatum(textdatum_t::middle_left);
        c.setTextColor(ui::DIM);
        char line[200];
        int y = 207 + oy;
        for (size_t k = 0; k < lines.size() && k < 2; k++) {
            size_t len = lines[k].len < sizeof(line) - 4 ? lines[k].len : sizeof(line) - 4;
            memcpy(line, d.summary + lines[k].start, len);
            line[len] = '\0';
            if (k == 1 && lines.size() > 2) strcat(line, "...");
            c.drawString(line, 10, y);
            y += 20;
        }
    }

    // the minute left (none once pinned)
    if (!_pinned && _closeAt) {
        const int32_t left = (int32_t)(_closeAt - now);
        if (left > 0) c.fillRect(0, ui::H - 3, (int)((int64_t)ui::W * left / (int32_t)kHoldMs), 3, side);
    }
}
