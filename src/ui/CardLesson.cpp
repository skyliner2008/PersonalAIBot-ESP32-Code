/**
 * @file CardLesson.cpp
 * @brief The language lesson's cards (T215, wiki 11): colour panels, drawn icons, the word large, score rings
 *
 * AgentLessons.cpp fills CardData::ls (kind Lesson); four views:
 *   Word   - a word shown or reviewed: the word in a coloured panel, its reading, its meaning, the Leitner box
 *   Drill  - the pronunciation drill: progress, the sentence, a mic (listening) or the score ring (a try's result)
 *   Stats  - start / progress / stop: the level medallion + four coloured tiles
 *   Result - the drill's summary: the average ring, stars, one row per sentence
 * The user (2.8" panel): text alone, white on black, was hard to read and looked bare.
 */

#include <math.h>
#include <string.h>

#include <vector>

#include "CardScreen.h"
#include "../util/TextWrap.h"

namespace {

constexpr uint16_t kTeal = 0x0576, kBlue = 0x14BF, kPurple = 0x699F, kAmber = 0xD460, kOrange = 0xFC60;
constexpr uint16_t kGreen = 0x3DEE, kCoral = 0xE30C, kYellow = 0xFE60;

// `col` at `a` (0..1) over black: the tinted fills of the panels
uint16_t tint(uint16_t col, float a) {
    const int r = (int)(((col >> 11) & 31) * a), g = (int)(((col >> 5) & 63) * a), b = (int)((col & 31) * a);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

uint16_t scoreColor(int pct) { return pct < 0 ? ui::DIM : pct >= 90 ? kGreen : pct >= 70 ? kYellow : kCoral; }

bool asciiOnly(const char* s) {
    for (; *s; s++) {
        if ((unsigned char)*s >= 0x80) return false;
    }
    return true;
}

// Japanese / Chinese / Korean in the text: their fonts are 16 px bitmaps, drawn twice the size on these cards
bool hasCjk(const char* s) {
    // UTF-8 lead bytes: E3-E9 = U+3000-U+9FFF (kana, CJK), EA-ED = U+A000-U+DFFF (Hangul), EF BC / EF BD =
    // the full-width forms (Thai is E0 B8 / E0 B9)
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if (*p >= 0xE3 && *p <= 0xED) return true;
        if (*p == 0xEF && (p[1] == 0xBC || p[1] == 0xBD)) return true;
    }
    return false;
}

int widthOf(LGFX_Sprite& c, uint32_t cp) {
    char b[5] = {0};
    if (cp < 0x80) b[0] = (char)cp;
    else if (cp < 0x800) b[0] = (char)(0xC0 | (cp >> 6)), b[1] = (char)(0x80 | (cp & 0x3F));
    else b[0] = (char)(0xE0 | (cp >> 12)), b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)), b[2] = (char)(0x80 | (cp & 0x3F));
    return c.textWidth(b);
}

// wrapped lines, each centred on cx; the block is centred on cy. Returns the lines drawn.
int wrapCentered(LGFX_Sprite& c, const char* text, int cx, int cy, int maxW, int maxLines, int lineH,
                 const lgfx::IFont* font, uint16_t col) {
    c.setFont(font);
    c.setTextSize(1);
    const std::vector<textwrap::Line> lines =
        textwrap::wrap(text, strlen(text), maxW, [&](uint32_t cp) { return widthOf(c, cp); });
    const int n = lines.size() < (size_t)maxLines ? (int)lines.size() : maxLines;
    c.setTextColor(col);
    c.setTextDatum(textdatum_t::middle_center);
    char line[200];
    int y = cy - (n - 1) * lineH / 2;
    for (int k = 0; k < n; k++, y += lineH) {
        size_t len = lines[k].len < sizeof(line) - 4 ? lines[k].len : sizeof(line) - 4;
        memcpy(line, text + lines[k].start, len);
        line[len] = '\0';
        if (k == n - 1 && lines.size() > (size_t)n) strcat(line, "...");
        c.drawString(line, cx, y);
    }
    return n;
}

// the word / sentence as large as it fits: CJK twice the size, plain ASCII in the big sans font, else the
// 28 px font, wrapped on two lines when it is long
void bigText(LGFX_Sprite& c, const char* text, int cx, int cy, int maxW, uint16_t col) {
    c.setTextColor(col);
    c.setTextDatum(textdatum_t::middle_center);
    if (asciiOnly(text)) {
        for (const lgfx::IFont* f : {(const lgfx::IFont*)&fonts::FreeSansBold18pt7b,
                                     (const lgfx::IFont*)&fonts::FreeSansBold12pt7b}) {
            c.setFont(f);
            if (c.textWidth(text) <= maxW) {
                c.drawString(text, cx, cy);
                return;
            }
        }
    }
    c.setFont(gUi.thai26());
    if (hasCjk(text)) {  // 2x, else 1.5x (a longer sentence)
        for (const float s : {2.0f, 1.5f}) {
            c.setTextSize(s);
            if (c.textWidth(text) <= maxW) {
                c.drawString(text, cx, cy);
                c.setTextSize(1);
                return;
            }
        }
        c.setTextSize(1);
    }
    if (c.textWidth(text) <= maxW) {
        c.drawString(text, cx, cy);
        return;
    }
    wrapCentered(c, text, cx, cy, maxW, 2, 30, gUi.thai26(), col);
}

// ---------------------------------------------------------------- icons (the fonts have no emoji)

void star(LGFX_Sprite& c, int cx, int cy, int r, uint16_t col) {
    float px[10], py[10];
    for (int i = 0; i < 10; i++) {
        const float a = -1.5708f + i * 0.6283f;
        const float rr = (i & 1) ? r * 0.45f : r;
        px[i] = cx + cosf(a) * rr;
        py[i] = cy + sinf(a) * rr;
    }
    for (int i = 0; i < 10; i++) {
        const int j = (i + 1) % 10;
        c.fillTriangle(cx, cy, (int)px[i], (int)py[i], (int)px[j], (int)py[j], col);
    }
}

void check(LGFX_Sprite& c, int cx, int cy, int s, uint16_t col) {
    c.drawWideLine(cx - s, cy, cx - s / 3, cy + s * 2 / 3, 2.5f, col);
    c.drawWideLine(cx - s / 3, cy + s * 2 / 3, cx + s, cy - s * 2 / 3, 2.5f, col);
}

void cross(LGFX_Sprite& c, int cx, int cy, int s, uint16_t col) {
    c.drawWideLine(cx - s, cy - s, cx + s, cy + s, 2.5f, col);
    c.drawWideLine(cx - s, cy + s, cx + s, cy - s, 2.5f, col);
}

void flame(LGFX_Sprite& c, int cx, int cy, int s) {
    c.fillSmoothCircle(cx, cy + s / 3, s * 2 / 3, kOrange);
    c.fillTriangle(cx - s * 2 / 3, cy + s / 3, cx + s * 2 / 3, cy + s / 3, cx + s / 6, cy - s, kOrange);
    c.fillSmoothCircle(cx, cy + s / 2, s / 3, kYellow);
    c.fillTriangle(cx - s / 3, cy + s / 2, cx + s / 3, cy + s / 2, cx, cy - s / 6, kYellow);
}

void book(LGFX_Sprite& c, int cx, int cy, int s, uint16_t col) {  // a closed book: cover, pages, ribbon
    const int x = cx - s * 3 / 4, y = cy - s, w = s * 3 / 2, h = s * 2;
    c.fillRoundRect(x, y, w, h, 2, col);
    c.fillRect(x + w - 3, y + 2, 2, h - 4, ui::TEXT);  // the pages' edge
    c.drawFastVLine(x + 3, y + 1, h - 2, tint(col, 0.5f));  // the spine
    c.fillTriangle(x + w / 2 - 2, y, x + w / 2 + 3, y, x + w / 2 - 2, y + s, ui::ERR);  // the ribbon
    c.fillTriangle(x + w / 2 + 3, y, x + w / 2 + 3, y + s, x + w / 2 - 2, y, ui::ERR);
    c.fillTriangle(x + w / 2 - 2, y + s, x + w / 2 + 3, y + s, x + w / 2 + 1, y + s - 3, col);
}

void refresh(LGFX_Sprite& c, int cx, int cy, int s, uint16_t col) {  // two arrows round a circle: review
    c.drawArc(cx, cy, s, s - 3, 200, 340, col);
    c.drawArc(cx, cy, s, s - 3, 20, 160, col);
    c.fillTriangle(cx + s + 3, cy - 1, cx + s - 6, cy - 1, cx + s - 1, cy + 5, col);
    c.fillTriangle(cx - s - 3, cy + 1, cx - s + 6, cy + 1, cx - s + 1, cy - 5, col);
}

void mic(LGFX_Sprite& c, int cx, int cy, int s, uint16_t col) {
    c.fillSmoothRoundRect(cx - s / 3, cy - s, s * 2 / 3 + 1, s * 5 / 4, s / 3, col);
    c.drawArc(cx, cy - s / 6, s * 2 / 3, s * 2 / 3 - 2, 0, 180, col);
    c.fillRect(cx - 1, cy + s / 2, 3, s / 3, col);
    c.fillRect(cx - s / 3, cy + s * 5 / 6, s * 2 / 3 + 1, 2, col);
}

void clockIcon(LGFX_Sprite& c, int cx, int cy, int s, uint16_t col) {
    c.drawArc(cx, cy, s, s - 2, 0, 360, col);
    c.drawWideLine(cx, cy, cx, cy - s * 2 / 3, 2.0f, col);
    c.drawWideLine(cx, cy, cx + s / 2, cy, 2.0f, col);
}

enum Icon : int { kNone, kFlame, kBook, kRefresh, kMic, kClock, kCheck, kStar, kCross };

void icon(LGFX_Sprite& c, int id, int cx, int cy, int s, uint16_t col) {
    switch (id) {
        case kFlame: flame(c, cx, cy, s); break;
        case kBook: book(c, cx, cy, s, col); break;
        case kRefresh: refresh(c, cx, cy, s, col); break;
        case kMic: mic(c, cx, cy, s, col); break;
        case kClock: clockIcon(c, cx, cy, s, col); break;
        case kCheck: check(c, cx, cy, s, col); break;
        case kStar: star(c, cx, cy, s, col); break;
        case kCross: cross(c, cx, cy, s * 2 / 3, col); break;
        default: break;
    }
}

// a ring that fills to pct % (clockwise from the top) with the number inside
void ring(LGFX_Sprite& c, int cx, int cy, int r, int pct, bool big) {
    const uint16_t col = scoreColor(pct);
    const int in = r - (big ? 7 : 6);
    c.fillArc(cx, cy, in, r, 0, 360, ui::LINE);
    if (pct > 0) {  // from the top (270°) clockwise; past 360° in two parts
        const int end = 270 + 360 * (pct > 100 ? 100 : pct) / 100;
        c.fillArc(cx, cy, in, r, 270, end < 360 ? end : 360, col);
        if (end > 360) c.fillArc(cx, cy, in, r, 0, end - 360, col);
    }
    char buf[8];
    snprintf(buf, sizeof(buf), pct < 0 ? "-" : "%d%%", pct);
    c.setFont(big ? &fonts::FreeSansBold12pt7b : &fonts::FreeSansBold9pt7b);
    if (c.textWidth(buf) > 2 * in - 8) c.setFont(&fonts::FreeSansBold9pt7b);
    if (c.textWidth(buf) > 2 * in - 8) snprintf(buf, sizeof(buf), "%d", pct);  // "100" inside a small ring
    c.setTextDatum(textdatum_t::middle_center);
    c.setTextColor(ui::TEXT);
    c.drawString(buf, cx, cy + 1);
}

// the title bar, a stripe in the card's colour under it, and an optional note at the right of the bar
void header(LGFX_Sprite& c, const char* title, uint16_t col, const char* right) {
    gUi.drawTitle(c, title, true);
    c.fillRect(0, ui::kTitleH - 1, ui::W, 3, col);
    if (right && *right) gUi.drawFitted(c, right, ui::W - 10, ui::kTitleH / 2, 110, gUi.thai20(), ui::DIM, textdatum_t::middle_right);
}

// a rounded pill: icon + text, centred on cx
void pill(LGFX_Sprite& c, int cx, int cy, const char* text, uint16_t col, int iconId) {
    c.setFont(gUi.thai20());
    const int tw = c.textWidth(text), iw = iconId ? 22 : 0, w = tw + iw + 26, h = 26;
    const int x = cx - w / 2;
    c.fillSmoothRoundRect(x, cy - h / 2, w, h, h / 2, tint(col, 0.30f));
    c.drawRoundRect(x, cy - h / 2, w, h, h / 2, col);
    if (iconId) icon(c, iconId, x + 13 + 7, cy, 7, col);
    gUi.drawFitted(c, text, x + 13 + iw, cy, tw + 2, gUi.thai20(), ui::TEXT, textdatum_t::middle_left);
}

}  // namespace

void CardScreen::drawLesson(LGFX_Sprite& c) {
    switch (_cur.ls.view) {
        case CardData::LessonView::Drill: drawLessonDrill(c); break;
        case CardData::LessonView::Stats: drawLessonStats(c); break;
        case CardData::LessonView::Result: drawLessonResult(c); break;
        default: drawLessonWord(c); break;
    }
    c.setTextSize(1);
}

// ---- a word: [pill] / panel (word, reading, meaning) / Leitner box dots + note
void CardScreen::drawLessonWord(LGFX_Sprite& c) {
    const CardData::LessonView& L = _cur.ls;
    const uint16_t col = L.verdict > 0 ? kGreen : L.verdict < 0 ? kCoral : kTeal;
    header(c, _cur.title, col, nullptr);
    int top = ui::kTitleH + 8;
    if (L.badge[0]) {
        pill(c, ui::W / 2, top + 13, L.badge, col, L.verdict > 0 ? kCheck : L.verdict < 0 ? kCross : kStar);
        top += 32;
    }
    const int bottom = 200, h = bottom - top;
    c.fillSmoothRoundRect(8, top, ui::W - 16, h, 14, tint(col, 0.16f));
    c.drawRoundRect(8, top, ui::W - 16, h, 14, col);
    // word / reading / meaning spread over the panel
    const bool rd = L.reading[0], mn = L.meaning[0];
    const int parts = 1 + rd + mn;
    const int wordY = top + (parts == 1 ? h / 2 : parts == 2 ? h * 2 / 5 : h * 3 / 10);
    bigText(c, L.text, ui::W / 2, wordY, ui::W - 36, ui::TEXT);
    int y = wordY + (parts == 3 ? h * 27 / 100 : h * 7 / 20);
    if (rd) {
        gUi.drawFitted(c, L.reading, ui::W / 2, y, ui::W - 36, gUi.thai20(), ui::ACCENT, textdatum_t::middle_center);
        y += h / 4;
    }
    if (mn) {
        char buf[132];
        snprintf(buf, sizeof(buf), "= %s", L.meaning);
        gUi.drawFitted(c, buf, ui::W / 2, y, ui::W - 36, gUi.thai26(), kYellow, textdatum_t::middle_center);
    }
    // the Leitner box: 5 dots (how well it is known) + the note
    int x = 14;
    if (L.box >= 0) {
        for (int i = 1; i <= 5; i++) {
            const int dx = x + 6 + (i - 1) * 15;
            if (i <= L.box) c.fillSmoothCircle(dx, 220, 5, col);
            else c.drawCircle(dx, 220, 5, ui::DIM);
        }
        x += 82;
    }
    if (L.foot[0]) gUi.drawFitted(c, L.foot, ui::W - 12, 220, ui::W - 12 - x - 6, gUi.thai20(), ui::DIM, textdatum_t::middle_right);
}

// ---- the drill: progress / the sentence / mic (listening) or the score ring
void CardScreen::drawLessonDrill(LGFX_Sprite& c) {
    const CardData::LessonView& L = _cur.ls;
    header(c, _cur.title, kPurple, "แตะจอ = ข้าม");
    // progress: one segment per sentence
    if (L.steps) {
        const int gap = 4, w = (ui::W - 16 - gap * (L.steps - 1)) / L.steps;
        for (int i = 0; i < L.steps; i++) {
            const uint16_t sc = i < L.step ? kPurple : i == L.step ? ui::ACCENT : ui::LINE;
            c.fillRoundRect(8 + i * (w + gap), ui::kTitleH + 6, w, 5, 2, sc);
        }
    }
    // the sentence
    const int top = ui::kTitleH + 16, h = 100;
    c.fillSmoothRoundRect(8, top, ui::W - 16, h, 14, tint(kPurple, 0.18f));
    c.drawRoundRect(8, top, ui::W - 16, h, 14, kPurple);
    const bool rd = L.reading[0], mn = L.meaning[0];
    const int textY = top + (rd || mn ? 32 : h / 2);
    bigText(c, L.text, ui::W / 2, textY, ui::W - 32, ui::TEXT);
    int y = top + 70;
    if (rd && mn) {
        gUi.drawFitted(c, L.reading, ui::W / 2, y - 6, ui::W - 32, gUi.thai20(), ui::ACCENT, textdatum_t::middle_center);
        char buf[132];
        snprintf(buf, sizeof(buf), "= %s", L.meaning);
        gUi.drawFitted(c, buf, ui::W / 2, y + 16, ui::W - 32, gUi.thai20(), kYellow, textdatum_t::middle_center);
    } else if (rd || mn) {
        char buf[132];
        snprintf(buf, sizeof(buf), rd ? "%s" : "= %s", rd ? L.reading : L.meaning);
        gUi.drawFitted(c, buf, ui::W / 2, y + 4, ui::W - 32, gUi.thai20(), rd ? ui::ACCENT : kYellow,
                       textdatum_t::middle_center);
    }
    // the status panel
    const int py = top + h + 6, ph = ui::H - py - 4;
    c.fillSmoothRoundRect(8, py, ui::W - 16, ph, 14, ui::PANEL);
    const int cx = 44, cy = py + ph / 2, tx = 84, tw = ui::W - tx - 16;
    if (L.score < 0) {  // listening: the mic with a pulse
        const uint16_t mc = L.retry ? kYellow : kPurple;
        const int pulse = (int)((millis() / 45) % 14);
        c.drawCircle(cx, cy, 24 + pulse, tint(mc, 1.0f - pulse / 14.0f));
        c.fillSmoothCircle(cx, cy, 24, mc);
        icon(c, kMic, cx, cy, 12, ui::TEXT);
        gUi.drawFitted(c, L.retry ? "ลองอีกครั้ง" : "พูดได้เลย", tx, cy - 14, tw, gUi.thai26(), L.retry ? kYellow : ui::TEXT);
        char buf[200];
        if (L.heard[0]) {
            snprintf(buf, sizeof(buf), "ได้ยิน: %s", L.heard);
            gUi.drawFitted(c, buf, tx, cy + 15, tw, gUi.thai20(), ui::TEXT);
        } else if (L.missed[0]) {
            snprintf(buf, sizeof(buf), "ยังขาด: %s", L.missed);
            gUi.drawFitted(c, buf, tx, cy + 15, tw, gUi.thai20(), kYellow);
        } else {
            gUi.drawFitted(c, "อ่านประโยคข้างบนออกเสียง", tx, cy + 15, tw, gUi.thai20(), ui::DIM);
        }
        return;
    }
    ring(c, cx, cy, 32, L.score, false);
    const char* word = L.score >= 90 ? "ยอดเยี่ยม" : L.score >= 70 ? "ดีมาก" : L.retry ? "ลองอีกครั้ง" : "ไปข้อต่อไป";
    const uint16_t wc = scoreColor(L.score);
    if (L.score >= 90) star(c, tx + 8, cy - 16, 9, kYellow);
    gUi.drawFitted(c, word, tx + (L.score >= 90 ? 22 : 0), cy - 16, tw, gUi.thai26(), wc);
    char buf[200];
    snprintf(buf, sizeof(buf), "ได้ยิน: %s", L.heard[0] ? L.heard : "-");
    if (L.missed[0]) {
        gUi.drawFitted(c, buf, tx, cy + 6, tw, gUi.thai20(), ui::TEXT);
        snprintf(buf, sizeof(buf), "ยังขาด: %s", L.missed);
        gUi.drawFitted(c, buf, tx, cy + 28, tw, gUi.thai20(), kYellow);
    } else {
        gUi.drawFitted(c, buf, tx, cy + 14, tw, gUi.thai20(), ui::TEXT);
    }
}

// ---- start / progress / stop: the level medallion + four tiles + the note
void CardScreen::drawLessonStats(LGFX_Sprite& c) {
    const CardData::LessonView& L = _cur.ls;
    header(c, _cur.title, kBlue, nullptr);
    // level
    const int mx = 60, my = 96, mr = 40;
    c.fillSmoothCircle(mx, my, mr, kBlue);
    c.fillSmoothCircle(mx, my, mr - 4, tint(kBlue, 0.25f));
    const char* lv = L.badge[0] ? L.badge : "?";
    c.setTextDatum(textdatum_t::middle_center);
    c.setTextColor(ui::TEXT);
    c.setFont(&fonts::FreeSansBold18pt7b);
    if (asciiOnly(lv) && c.textWidth(lv) <= 2 * mr - 12) c.drawString(lv, mx, my + 1);
    else wrapCentered(c, lv, mx, my, 2 * mr - 12, 2, 22, gUi.thai20(), ui::TEXT);
    gUi.drawFitted(c, "ระดับ", mx, my + mr + 14, 100, gUi.thai20(), ui::DIM, textdatum_t::middle_center);
    // tiles
    const int x0 = 116, tw = (ui::W - 8 - x0 - 6) / 2, th = 58;
    for (int i = 0; i < _cur.rows && i < 4; i++) {
        const CardData::Row& r = _cur.row[i];
        const int x = x0 + (i % 2) * (tw + 6), y = ui::kTitleH + 8 + (i / 2) * (th + 6);
        const uint16_t col = r.color ? r.color : kTeal;
        c.fillSmoothRoundRect(x, y, tw, th, 10, tint(col, 0.22f));
        c.drawRoundRect(x, y, tw, th, 10, col);
        icon(c, (int)r.value, x + 17, y + 19, 9, col);
        c.setTextDatum(textdatum_t::middle_left);
        c.setTextColor(ui::TEXT);
        c.setFont(&fonts::FreeSansBold12pt7b);
        if (asciiOnly(r.extra) && c.textWidth(r.extra) <= tw - 36) c.drawString(r.extra, x + 32, y + 20);
        else gUi.drawFitted(c, r.extra, x + 32, y + 19, tw - 36, gUi.thai26(), ui::TEXT);
        gUi.drawFitted(c, r.name, x + 8, y + 44, tw - 14, gUi.thai20(), ui::DIM);
    }
    // the note
    if (L.foot[0]) {
        const int fy = ui::kTitleH + 8 + 2 * (th + 6) + 2, fh = ui::H - fy - 6;
        c.fillSmoothRoundRect(8, fy, ui::W - 16, fh, 12, ui::PANEL);
        c.fillSmoothRoundRect(8, fy, 5, fh, 2, kBlue);
        wrapCentered(c, L.foot, ui::W / 2 + 2, fy + fh / 2, ui::W - 40, 2, 24, gUi.thai20(), ui::TEXT);
    }
}

// ---- the drill's summary: the average ring + stars / one row per sentence
void CardScreen::drawLessonResult(LGFX_Sprite& c) {
    const CardData::LessonView& L = _cur.ls;
    header(c, _cur.title, kAmber, nullptr);
    const int top = ui::kTitleH + 6;
    ring(c, 46, top + 38, 34, L.score, true);
    const char* word = L.score < 0 ? "ไม่ได้ยินเสียง" : L.score >= 90 ? "ยอดเยี่ยม" : L.score >= 70 ? "ดีมาก" : "ฝึกต่ออีกนิด";
    gUi.drawFitted(c, word, 94, top + 22, 130, gUi.thai26(), scoreColor(L.score));
    if (L.foot[0]) gUi.drawFitted(c, L.foot, 94, top + 54, ui::W - 102, gUi.thai20(), ui::DIM);
    const int stars = L.score >= 90 ? 3 : L.score >= 70 ? 2 : L.score > 0 ? 1 : 0;
    for (int i = 0; i < 3; i++) {
        const int sx = 238 + i * 26, sy = top + 22;
        if (i < stars) star(c, sx, sy, 11, kYellow);
        else star(c, sx, sy, 11, ui::LINE);
    }
    // the sentences
    const int lt = top + 82;
    c.drawFastHLine(8, lt - 4, ui::W - 16, ui::LINE);
    const int maxRows = (ui::H - lt - 4) / 24, n = _cur.rows < maxRows ? _cur.rows : maxRows;
    const int rowH = n ? ((ui::H - lt - 4) / n > 30 ? 30 : (ui::H - lt - 4) / n) : 24;
    for (int i = 0; i < n; i++) {
        const CardData::Row& r = _cur.row[i];
        const int pct = (int)r.value, cy = lt + i * rowH + rowH / 2;
        const uint16_t col = scoreColor(pct);
        c.fillSmoothRoundRect(8, cy - 11, 60, 23, 11, tint(col, 0.40f));
        c.drawRoundRect(8, cy - 11, 60, 23, 11, col);
        char buf[16];
        snprintf(buf, sizeof(buf), pct < 0 ? "ข้าม" : "%d%%", pct);
        if (pct < 0) {
            gUi.drawFitted(c, buf, 38, cy, 54, gUi.thai20(), ui::DIM, textdatum_t::middle_center);
        } else {
            c.setFont(&fonts::FreeSansBold9pt7b);
            c.setTextDatum(textdatum_t::middle_center);
            c.setTextColor(ui::TEXT);
            c.drawString(buf, 38, cy + 1);
        }
        gUi.drawFitted(c, r.name, 78, cy, ui::W - 86, gUi.thai20(), ui::TEXT);
    }
}
