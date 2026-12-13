/**
 * @file FaceScreen.cpp
 * @brief Eyes + status + subtitles home screen + multi-theme power-save screensaver with weather
 */

#include "FaceScreen.h"

#include <math.h>
#include <string.h>

#include <vector>

#include "../app/Settings.h"
#include "../display/fonts/ClockDigits116.h"  // Oswald Bold (SIL OFL), T135 big-digit face
#include "../display/fonts/ClockDigits64.h"
#include "../display/fonts/ClockText20.h"
#include "../display/fonts/ClockText28.h"
#include "../display/fonts/ClockText42.h"
#include "../util/TextWrap.h"
#include "../util/Utf8.h"
#include "AaIcon.h"
#include "CardScreen.h"

FaceScreen gFace;

namespace {

struct Guard {
    SemaphoreHandle_t m;
    explicit Guard(SemaphoreHandle_t mutex) : m(mutex) {
        if (m) xSemaphoreTake(m, portMAX_DELAY);
    }
    ~Guard() {
        if (m) xSemaphoreGive(m);
    }
};

void copyUtf8(char* dst, size_t cap, const char* src) {
    const size_t n = utf8::clampToBoundary(src, strlen(src), cap - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

#if defined(LCD_SQUARE_PANEL)
// T230: the 240x240 panel shows the canvas' centre square x 40-279 (UiManager::present): everything stays inside
constexpr int kLeft = 0, kRight = 240;  // the canvas is the panel's 240x240
constexpr int kSubtitleY = 158;  // 3 lines of the 24 px font (26 px apart): a narrow line holds fewer words
constexpr int kSubLines = 3, kSubLineH = 26;
constexpr int kFactsY = 168;
constexpr int kRadioBtnX = 176, kRadioBtnY = 218;
constexpr int kLangBtnX = 136, kLangBtnY = 218;  // T238 (never drawn on this face: no setOpenLanguage)
constexpr int kMicX = 24, kMicY = 218;
// T230: the four corner icons (shown on a tap): Wi-Fi top left, settings top right, battery bottom left, bell
// bottom right - each in a curved glass tab hugging its corner
constexpr int kGearX = 218, kWifiX = 22, kBellX = 218, kBatteryX = 22;
constexpr int kGearY = 21, kWifiY = 23, kBellY = 219, kBatteryY = 211;
constexpr uint32_t kCornersMs = 5000;
#else
constexpr int kLeft = 0, kRight = 320;
constexpr int kSubtitleY = 174;
constexpr int kSubLines = 2, kSubLineH = 30;
constexpr int kFactsY = 166;   // T226: the fact box's top - under the eyes, where the subtitle (hidden meanwhile) was
constexpr int kRadioBtnX = 297, kRadioBtnY = 216; // radio / MP3 player shortcut (bottom right; T271: the dash's place)
constexpr int kLangBtnX = 256, kLangBtnY = 216;   // T238: the language modes (interpreter, lessons, meetings)
constexpr int kMicX = 23, kMicY = 216;            // mic on / off (bottom left, T137: was top left)
constexpr int kGearX = 302, kWifiX = 19, kBellX = 50, kBatteryX = 260;
constexpr int kGearY = 15, kWifiY = 15, kBellY = 15, kBatteryY = 15;
#endif
constexpr int kTextW = kRight - kLeft;            // T230: the subtitle / fact box width
#if defined(LCD_SQUARE_PANEL)
constexpr float kEyesYIdle = 116.0f;     // T236: the eyes on the 240x240 face - a little above the middle
constexpr float kEyesYSubtitle = 96.0f;  // ... and clear of the 3-line board message at y 158
#else
constexpr float kEyesYIdle = 112.0f;
constexpr float kEyesYSubtitle = 90.0f;
#endif

void drawSleepingEyes(LGFX_Sprite& c, int cx, int y, int w, int gap, uint16_t col) {
    c.fillSmoothRoundRect(cx - gap / 2 - w, y, w, 5, 2, col);
    c.fillSmoothRoundRect(cx + gap / 2, y, w, 5, 2, col);
}

// T135: LovyanGFX's VLW drawChar copies the whole glyph onto the stack (alloca w*h): a big digit is ~6 KB, as big as
// the UI task's 6 KB stack (stack canary panic on the board). The big digits are drawn straight from the font
// in flash instead, blended towards the black background.
namespace bigfont {
int32_t be32(const uint8_t* p) { return (int32_t)((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | p[2] << 8 | p[3]); }

struct Glyph {
    int32_t h, w, adv, dY, dX;
    const uint8_t* bmp;
};

// one UTF-8 code point ("°" is 2 bytes); advances s
int32_t next(const char*& s) {
    const uint8_t c = (uint8_t)*s++;
    if (c < 0x80) return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    int32_t cp = c & (0x3F >> extra);
    while (extra-- && ((uint8_t)*s & 0xC0) == 0x80) cp = (cp << 6) | ((uint8_t)*s++ & 0x3F);
    return cp;
}

bool find(const uint8_t* f, int32_t cp, Glyph& g) {
    const int32_t count = be32(f);
    const uint8_t* rec = f + 24;
    const uint8_t* bmp = rec + count * 28;
    for (int32_t i = 0; i < count; i++, rec += 28) {
        const int32_t h = be32(rec + 4), w = be32(rec + 8);
        if (be32(rec) == cp) {
            g = {h, w, be32(rec + 12), be32(rec + 16), be32(rec + 20), bmp};
            return true;
        }
        bmp += h * w;
    }
    return false;
}

// the widest digit: with `tabular` every digit takes this much, like a real clock - a "1" no longer pulls the time
// off centre or moves the rest of the line when the minute changes
int digitCell(const uint8_t* f) {
    int w = 0;
    Glyph g;
    for (char d = '0'; d <= '9'; d++) {
        if (find(f, d, g) && g.adv > w) w = g.adv;
    }
    return w;
}

int width(const uint8_t* f, const char* s, bool tabular = false) {
    const int cell = tabular ? digitCell(f) : 0;
    int w = 0;
    Glyph g;
    while (*s) {
        const int32_t cp = next(s);
        if (find(f, cp, g)) w += tabular && cp >= '0' && cp <= '9' ? cell : g.adv;
    }
    return w;
}

/** `s` with its vertical middle at y; datum: 0 left, 1 centre, 2 right of x. */
void draw(LGFX_Sprite& c, const uint8_t* f, const char* s, int x, int y, int datum, uint16_t col,
          bool tabular = false) {
    const int32_t ascent = be32(f + 16), descent = be32(f + 20);
    const int baseline = y - (ascent + descent) / 2 + ascent;
    const int cell = tabular ? digitCell(f) : 0;
    if (datum) x -= width(f, s, tabular) / (datum == 1 ? 2 : 1);
    uint16_t shade[16];  // the colour at 16 alpha levels over black
    const int r = col >> 11, gr = (col >> 5) & 63, b = col & 31;
    for (int a = 0; a < 16; a++) {
        shade[a] = (uint16_t)(((r * (a + 1) / 16) << 11) | ((gr * (a + 1) / 16) << 5) | (b * (a + 1) / 16));
    }
    Glyph g;
    while (*s) {
        const int32_t cp = next(s);
        if (!find(f, cp, g)) continue;
        const bool inCell = tabular && cp >= '0' && cp <= '9';
        const int left = x + g.dX + (inCell ? (cell - g.adv) / 2 : 0), top = baseline - g.dY;
        for (int yy = 0; yy < g.h; yy++) {
            const uint8_t* row = g.bmp + yy * g.w;
            for (int xx = 0; xx < g.w; xx++) {
#if defined(LCD_SQUARE_PANEL)
                // T230: over the sound-wave circle - blend with the pixel under it, not toward black
                if (row[xx] >= 16) {
                    const int a = row[xx], k = 255 - a;
                    const uint16_t d = c.readPixel(left + xx, top + yy);
                    const int rr = (r * a + (d >> 11) * k) / 255, gg = (gr * a + ((d >> 5) & 63) * k) / 255,
                              bb = (b * a + (d & 31) * k) / 255;
                    c.drawPixel(left + xx, top + yy, (uint16_t)((rr << 11) | (gg << 5) | bb));
                }
#else
                if (row[xx] >= 16) c.drawPixel(left + xx, top + yy, shade[row[xx] >> 4]);
#endif
            }
        }
        x += inCell ? cell : g.adv;
    }
}
}  // namespace bigfont

// the colour at pct % brightness (over the black background)
uint16_t dimTo(uint16_t c, int pct) {
    const int r = (c >> 11) * pct / 100, g = ((c >> 5) & 63) * pct / 100, b = (c & 31) * pct / 100;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void drawWeatherCard(LGFX_Sprite& c, const UiStatus& st, int x, int y, int w, int h, uint16_t P, uint16_t S,
                     uint16_t D) {
    c.fillSmoothRoundRect(x, y, w, h, 10, dimTo(P, 8));
    c.drawRoundRect(x, y, w, h, 10, D);
    if (!st.wxValid) {
        char waitMsg[96];
        snprintf(waitMsg, sizeof(waitMsg), "สภาพอากาศ %s • กำลังซิงค์...", st.wxCity[0] ? st.wxCity : "อัตโนมัติ");
        gUi.drawFitted(c, waitMsg, x + w / 2, y + h / 2, w - 20, gUi.thai20(), S, textdatum_t::middle_center);
        return;
    }
    const int my = y + h / 2;
    wx::drawIcon(c, x + 32, my, h > 64 ? 32 : 26, st.wxCode, st.wxIsDay);
    char tBuf[16];
    snprintf(tBuf, sizeof(tBuf), "%.1f°C", st.wxTemp);
    bigfont::draw(c, ClockText42, tBuf, x + 64, my + 1, 0, P);
    const int right = x + w - 12, textW = w - 64 - bigfont::width(ClockText42, tBuf) - 22;
    gUi.drawFitted(c, st.wxCity[0] ? st.wxCity : "ตำแหน่งปัจจุบัน", right, my - 12, textW, gUi.thai20(), P,
                   textdatum_t::middle_right);
    char cond[96];
    if (st.wxPm25 >= 0) snprintf(cond, sizeof(cond), "%s • PM2.5 %d", wx::describe(st.wxCode), (int)st.wxPm25);
    else snprintf(cond, sizeof(cond), "%s • ชื้น %d%%", wx::describe(st.wxCode), (int)st.wxHumidity);
    gUi.drawFitted(c, cond, right, my + 12, textW, gUi.thai20(), S, textdatum_t::middle_right);
}

// T136: crisp 7-segment digits drawn as hexagon segments at any size (Font7 scaled x2 came out stair-stepped);
// the unlit segments glow faintly like a real LED clock
namespace seg7 {
void horiz(LGFX_Sprite& c, int x0, int x1, int y, int t, uint16_t col) {  // tip (x0, y) to tip (x1, y)
    const int h = t / 2;
    if (x1 - x0 <= 2 * h) return;
    c.fillRect(x0 + h, y - h, x1 - x0 - 2 * h, 2 * h + 1, col);
    c.fillTriangle(x0, y, x0 + h, y - h, x0 + h, y + h, col);
    c.fillTriangle(x1, y, x1 - h, y - h, x1 - h, y + h, col);
}

void vert(LGFX_Sprite& c, int x, int y0, int y1, int t, uint16_t col) {  // tip (x, y0) to tip (x, y1)
    const int h = t / 2;
    if (y1 - y0 <= 2 * h) return;
    c.fillRect(x - h, y0 + h, 2 * h + 1, y1 - y0 - 2 * h, col);
    c.fillTriangle(x, y0, x - h, y0 + h, x + h, y0 + h, col);
    c.fillTriangle(x, y1, x - h, y1 - h, x + h, y1 - h, col);
}

constexpr uint8_t kMask[] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};  // bits a..g

/** One digit in the box (x, y, w, h), segments t thick; unlit ones in `off` (0 = not drawn). */
void digit(LGFX_Sprite& c, char ch, int x, int y, int w, int h, int t, uint16_t on, uint16_t off) {
    const uint8_t m = ch >= '0' && ch <= '9' ? kMask[ch - '0'] : (ch == '-' ? 0x40 : 0);
    const int g = t / 3 + 1;  // the gap where two segments meet
    const int l = x + t / 2, r = x + w - t / 2 - 1, top = y + t / 2, mid = y + h / 2, bot = y + h - t / 2 - 1;
    for (int pass = 0; pass < 2; pass++) {  // unlit first, lit on top
        for (int s = 0; s < 7; s++) {
            const bool lit = m & (1 << s);
            if (lit != (pass == 1) || (!lit && !off)) continue;
            const uint16_t col = lit ? on : off;
            switch (s) {
                case 0: horiz(c, l + g, r - g, top, t, col); break;   // a
                case 1: vert(c, r, top + g, mid - g, t, col); break;  // b
                case 2: vert(c, r, mid + g, bot - g, t, col); break;  // c
                case 3: horiz(c, l + g, r - g, bot, t, col); break;   // d
                case 4: vert(c, l, mid + g, bot - g, t, col); break;  // e
                case 5: vert(c, l, top + g, mid - g, t, col); break;  // f
                default: horiz(c, l + g, r - g, mid, t, col); break;  // g
            }
        }
    }
}

/** "HH:MM" centred on (cx, cy) with the colon in the middle; the colon lit when `colon`. */
void hhmm(LGFX_Sprite& c, const char* hh, const char* mm, int cx, int cy, int w, int h, int t, uint16_t on,
          uint16_t off, bool colon) {
    const int gap = w / 5, colonW = t * 3;
    int x = cx - (4 * w + 4 * gap + colonW) / 2;
    const int y = cy - h / 2;
    digit(c, hh[0], x, y, w, h, t, on, off);
    x += w + gap;
    digit(c, hh[1], x, y, w, h, t, on, off);
    x += w + 2 * gap + colonW;
    digit(c, mm[0], x, y, w, h, t, on, off);
    x += w + gap;
    digit(c, mm[1], x, y, w, h, t, on, off);
    if (const uint16_t dot = colon ? on : off) {
        const int d = t + 1;
        c.fillRect(cx - d / 2, cy - h / 4 - d / 2, d, d, dot);
        c.fillRect(cx - d / 2, cy + h / 4 - d / 2, d, d, dot);
    }
}
}  // namespace seg7

}  // namespace

void FaceScreen::begin(std::function<void()> openMenu, std::function<void()> openRadio) {
    _openMenu = openMenu;
    _openRadio = openRadio;
    _lock = xSemaphoreCreateMutex();
    _eyes.begin(ui::W, ui::H);  // T236: the 240x240 face has them too (Settings::faceTheme)
}

// ============================================================
// Thread-safe setters
// ============================================================

void FaceScreen::setState(AvatarState s) { _state = s; }

void FaceScreen::setStatus(const UiStatus& s) {
    Guard g(_lock);
    _status = s;
}

void FaceScreen::pushTranscript(char role, const char* fragment) {
    if (!fragment || !*fragment) return;
    Guard g(_lock);
    // T226: the subtitle had gone (7 s of silence) - a new answer starts afresh, its numbers may float up again
    if (role != _role || (!_textForever && !_textTimer.active(millis()))) {
        _text[0] = '\0';
        _role = role;
        _newTurn = true;
    }
    size_t cur = strlen(_text), add = strlen(fragment);
    if (cur + add + 1 > kTextCap) {  // keep the newest text
        const size_t overflow = cur + add + 1 - kTextCap;
        if (overflow >= cur) {
            cur = 0;
            const size_t skip = utf8::alignForward(fragment, add, add - (kTextCap - 1));
            fragment += skip;
            add -= skip;
        } else {
            const size_t drop = utf8::alignForward(_text, cur, overflow);
            memmove(_text, _text + drop, cur - drop + 1);
            cur -= drop;
        }
    }
    memcpy(_text + cur, fragment, add);
    _text[cur + add] = '\0';
    _textTimer.arm(millis(), 7000);
    _textForever = false;
    _textDirty = true;
}

void FaceScreen::setSystemText(const char* text, uint32_t holdMs) {
    Guard g(_lock);
    _role = 's';
    copyUtf8(_text, kTextCap, text ? text : "");
    // holdMs == 0: keep it until replaced (was a deadline 24.8 days ahead: such errors vanished then)
    _textForever = holdMs == 0;
    _textTimer.arm(millis(), holdMs);
    _textDirty = true;
}

void FaceScreen::setHint(const char* text, uint32_t durationMs) {
    Guard g(_lock);
    copyUtf8(_hint, sizeof(_hint), text ? text : "");
    _hintTimer.arm(millis(), durationMs);
}

void FaceScreen::setExpression(Emotion e, uint32_t holdMs) {
    Guard g(_lock);
    _expr = e;
    _exprTimer.arm(millis(), holdMs);
}

// ============================================================
// Touch
// ============================================================

void FaceScreen::onTouch(const TouchEvent& e) {
    _lastActive = millis();
#if defined(LCD_SQUARE_PANEL)
    // Power save (dim clock face): any tap wakes the screen immediately — do not mute the mic via onMic or wait for
    // a second tap via cornersVisible().
    if (_powerSave) {
        if (e.type == TouchEvent::Tap && gUi.host()) gUi.host()->uiTap();
        return;
    }
    // T230: a tap shows the corner icons (5 s; a tap while they show keeps them); with them up a corner opens its
    // page and the middle is the usual tap (stop / wake / talk) · a sideways swipe opens the music / radio player
    const int corner = (e.startY < 60 ? 0 : (e.startY >= ui::H - 60 ? 2 : -10)) + (e.startX < kLeft + 60 ? 0 : (e.startX >= kRight - 60 ? 1 : -10));
    // the mic in the middle (the user): a tap turns it on / off - a little larger than the hub, easy to hit
    const float hx = e.startX - _orb.hubX(), hy = e.startY - _orb.hubY();
    // T236: the eyes face has no mic in the middle - a tap there is the usual tap (stop / wake / poke)
    const bool onMic = !_eyesFace && hx * hx + hy * hy <= (WaveOrb::kHubR + 12.0f) * (WaveOrb::kHubR + 12.0f);
    if (e.type == TouchEvent::Tap && onMic && _state != AVATAR_SETUP) {
        _orb.kick(0.6f);
        if (gUi.host()) gUi.host()->uiToggleMic();
        return;
    }
    if (e.type == TouchEvent::Tap) {
        const bool shown = cornersVisible();
        _cornersUntil = _now + kCornersMs;
        if (!shown) return;
        switch (corner) {
            case 0:
                if (_openWifi) _openWifi();
                break;
            case 1:
                if (_openMenu) _openMenu();
                break;
            case 2: {
                UiStatus st;
                {
                    Guard g(_lock);
                    st = _status;
                }
                char b[48];
                if (st.battery < 0) snprintf(b, sizeof(b), "ไฟจาก USB");
                else snprintf(b, sizeof(b), "แบต %d%%%s", st.battery > 100 ? 100 : st.battery, st.charging ? " • กำลังชาร์จ" : "");
                setHint(b, 2500);
                break;
            }
            case 3:
                if (_openAlerts) _openAlerts();
                break;
            default:
                if (gUi.host()) gUi.host()->uiTap();
                break;
        }
    } else if (e.type == TouchEvent::Up) {
        const int dx = e.x - e.startX, dy = e.y - e.startY;
        if (abs(dx) > 60 && abs(dx) > abs(dy) * 3 / 2 && _openRadio) _openRadio();
    } else if (e.type == TouchEvent::LongPress && corner < 0 && gUi.host()) {
        gUi.host()->uiLongPress();
    }
    return;
#endif
    const bool gear = e.startX >= kGearX - 36 && e.startY <= 56;
    const bool mic = e.startX <= kMicX + 24 && e.startY >= kMicY - 26 && _micShown;
    const bool bell = e.startX >= kBellX - 16 && e.startX <= kBellX + 22 && e.startY <= 36 && _bellShown;
    const bool radioBtn = e.startX >= kRadioBtnX - 22 && e.startY >= kRadioBtnY - 26 && _radioBtnShown;
    const bool langBtn = e.startX >= kLangBtnX - 20 && e.startX < kRadioBtnX - 22 && e.startY >= kLangBtnY - 26 && _langBtnShown;
    const bool radioBar = e.startY >= 204 && e.startX > kMicX + 24 &&
                          e.startX < (_langBtnShown ? kLangBtnX - 20 : kRadioBtnX - 22) && _radioShown;
    if (e.type == TouchEvent::Tap) {
        if (gear) {
            if (_openMenu) _openMenu();
        } else if (bell) {
            if (_openAlerts) _openAlerts();
        } else if (langBtn) {  // T238
            if (_openLang) _openLang();
        } else if (radioBtn || radioBar) {
            if (_openRadio) _openRadio();
        } else if (mic) {
            if (gUi.host()) gUi.host()->uiToggleMic();
        } else if (gUi.host()) {
            gUi.host()->uiTap();
        }
    } else if (e.type == TouchEvent::LongPress && !gear && !mic && !bell && !radioBtn && !langBtn &&
               gUi.host()) {
        gUi.host()->uiLongPress();
    }
}

// ============================================================
// Animation state
// ============================================================

// T230 profiling (console "uistat", FACE line): tick, the subtitle layout, the facts box, draw - smoothed, and the max
uint32_t gFaceProfUs[4] = {0, 0, 0, 0}, gFaceProfMaxUs[4] = {0, 0, 0, 0};
static inline void faceProf(int i, uint32_t us) {
    gFaceProfUs[i] = (gFaceProfUs[i] * 7 + us) / 8;
    if (us > gFaceProfMaxUs[i]) gFaceProfMaxUs[i] = us;
}

void FaceScreen::tick(uint32_t now, float dt) {
    const uint32_t profT0 = micros();
    struct ProfTick {
        uint32_t t0;
        ~ProfTick() { faceProf(0, micros() - t0); }
    } profTick{profT0};
    _now = now;
    Emotion expr;
    bool exprActive, relayout = false, newTurn = false;
    {
        Guard g(_lock);
        expr = _expr;
        exprActive = _exprTimer.active(now);
        newTurn = _newTurn;
        _newTurn = false;
        if (_textDirty) {
            memcpy(_render, _text, kTextCap);
            _renderRole = _role;
            _textDirty = false;
            relayout = true;
        }
        _subtitleVisible = _render[0] && (_textForever || _textTimer.active(now));
        // T230 (the user): no conversation subtitles on the 240x240 face - only the board's own messages (setup,
        // errors, hints: role 's'); the fact box still pops up with the numbers the AI says
        if (UiManager::kSquarePanel && _renderRole != 's') _subtitleVisible = false;
    }
    if (newTurn) _facts.reset();
    if (relayout) {
        const uint32_t p0 = micros();
        layout();
        const uint32_t p1 = micros();
        if (_renderRole == 'a') _facts.feed(_render, now);  // T226
        else _facts.reset();
        faceProf(1, p1 - p0);
        faceProf(2, micros() - p1);
    }
    _facts.tick(now);

#if defined(LCD_SQUARE_PANEL)
    if (_eyesFace) {  // T236: the eyes (the subtitle - board messages only - sits under them)
        tickEyes(now, dt, expr, exprActive, _subtitleVisible ? kEyesYSubtitle : kEyesYIdle);
        return;
    }
    // T230: the sound-wave circle instead of the eyes
    WaveOrb::Mode om = WaveOrb::Mode::Idle;
    switch (_state) {
        case AVATAR_BOOT:
        case AVATAR_CONNECTING: om = WaveOrb::Mode::Connecting; break;
        case AVATAR_LISTENING: om = WaveOrb::Mode::Listening; break;
        case AVATAR_THINKING: om = WaveOrb::Mode::Thinking; break;
        case AVATAR_SPEAKING: om = WaveOrb::Mode::Speaking; break;
        case AVATAR_ERROR: om = WaveOrb::Mode::Error; break;
        case AVATAR_SLEEP: om = WaveOrb::Mode::Sleeping; break;
        default: break;
    }
    _orb.setMode(om);
    {
        Guard g(_lock);
        _orb.setMuted(_status.muted);  // T230: no mic icon on this face - the circle turns grey while the mic is off
    }
    // the person's voice moves the left side, the assistant's the right (the user, T230)
    _orb.setLevels(_state == AVATAR_LISTENING ? _micLevel * 9.0f : 0.0f, _state == AVATAR_SPEAKING ? _speechLevel * 2.2f : 0.0f);
    // the face fills the screen (the user, T230): the icons and text are a layer above it, it never moves aside
    _orb.setPlace(ui::W / 2.0f, ui::H / 2.0f);
    if (_pokePending) {
        _pokePending = false;
        _orb.kick(1.0f);
    }
    _orb.update(now, dt);
#else
    tickEyes(now, dt, expr, exprActive, _subtitleVisible ? kEyesYSubtitle : kEyesYIdle);
#endif
}

void FaceScreen::tickEyes(uint32_t now, float dt, Emotion expr, bool exprActive, float centerY) {
    Eyes::Mode mode = Eyes::Mode::Awake;
    Emotion base = Emotion::Neutral;
    switch (_state) {
        case AVATAR_CONNECTING: mode = Eyes::Mode::Searching; break;
        case AVATAR_LISTENING: mode = Eyes::Mode::Listening; break;
        case AVATAR_THINKING: mode = Eyes::Mode::Thinking; base = Emotion::Thinking; break;
        case AVATAR_SPEAKING: mode = Eyes::Mode::Speaking; break;
        case AVATAR_ERROR: base = Emotion::Worried; break;
        case AVATAR_SLEEP: mode = Eyes::Mode::Sleeping; base = Emotion::Sleepy; break;
        case AVATAR_SETUP: base = Emotion::Curious; break;
        default: break;
    }
    if (exprActive && _state != AVATAR_SLEEP) base = expr;
    _eyes.setMode(mode);
    _eyes.setEmotion(base);
    float level = _state == AVATAR_SPEAKING ? _speechLevel * 1.8f : 0.0f;
    _eyes.setSpeechLevel(level > 1.0f ? 1.0f : level);
    _eyes.setCenterY(centerY);
    if (_pokePending) {
        _pokePending = false;
        _eyes.kick(1.0f);
    }
    _eyes.update(now, dt);
}

/** T230: darken a box of the canvas to keep/256 of its brightness, rounded ends (a see-through scrim over the
 *  sound-wave circle, so text above it stays readable). */
static void dimBox(LGFX_Sprite& c, int x, int y, int w, int h, int keep) {
    uint16_t* buf = (uint16_t*)c.getBuffer();
    const int W = c.width(), H = c.height(), rad = h / 2;
    for (int j = 0; j < h; j++) {
        const int py = y + j;
        if (py < 0 || py >= H) continue;
        const int dy = j < rad ? rad - j : (j >= h - rad ? j - (h - rad - 1) : 0);
        const int inset = dy ? rad - (int)sqrtf((float)(rad * rad - dy * dy)) : 0;  // the rounded ends
        for (int i = inset; i < w - inset; i++) {
            const int px = x + i;
            if (px < 0 || px >= W) continue;
            uint16_t& sp = buf[py * W + px];
            const uint16_t v = (uint16_t)((sp >> 8) | (sp << 8));  // the canvas is in the panel's byte order
            const uint16_t r = (uint16_t)(((v >> 11) * keep) >> 8), g = (uint16_t)((((v >> 5) & 63) * keep) >> 8),
                           b = (uint16_t)(((v & 31) * keep) >> 8);
            const uint16_t o = (uint16_t)((r << 11) | (g << 5) | b);
            sp = (uint16_t)((o >> 8) | (o << 8));
        }
    }
}

/** T230: the subtitle font - the 24 px one on the 240x240 panel (3 lines), the 28 px one elsewhere (2 lines). */
static const lgfx::IFont* subtitleFont() { return UiManager::kSquarePanel ? gUi.thai20() : gUi.thai26(); }

void FaceScreen::layout() {
    const lgfx::IFont* font = subtitleFont();  // a MultiFont: the width of a glyph of any script it can show
    const size_t len = strlen(_render);
    std::vector<textwrap::Line> lines = textwrap::wrap(_render, len, kTextW - 20, [&](uint32_t cp) -> int {
        if (cp > 0xFFFF) return 10;
        lgfx::FontMetrics m;
        font->updateFontMetric(&m, (uint16_t)cp);
        return m.x_advance;
    });
    const size_t first = lines.size() > (size_t)kSubLines ? lines.size() - kSubLines : 0;
    _lineCount = 0;
    for (size_t i = first; i < lines.size(); i++) {
        _lines[_lineCount++] = Line{(uint16_t)lines[i].start, (uint16_t)lines[i].len};
    }
}

// ============================================================
// Rendering
// ============================================================

// T137 (the user: the status bar items were different sizes, the buttons looked jagged): every icon is drawn
// anti-aliased (AaIcon) once per state and cached; the status bar is one height (~20 px) with Oswald text
namespace {
aa::Icon gGearIcon(26, 26), gMicIcon(38, 38), gWifiIcon(30, 22), gBatteryIcon(30, 16), gRadioBtnIcon(38, 38),
    gRadioIcon(22, 18), gBellIcon(24, 24), gLangBtnIcon(38, 38);
constexpr float kPi = 3.14159265f;
}  // namespace

void FaceScreen::drawGear(LGFX_Sprite& c, int cx, int cy, uint16_t color) {
    gGearIcon.draw(c, cx, cy, color, [color](aa::Painter& p) {
        float d = aa::circle(p.x(), p.y(), 0, 0, 7.0f);
        for (int i = 0; i < 8; i++) {
            const float a = i * kPi / 4;
            d = fminf(d, aa::segment(p.x(), p.y(), cosf(a) * 5.5f, sinf(a) * 5.5f, cosf(a) * 9.5f, sinf(a) * 9.5f, 2.1f));
        }
        p.layer(d, color);
        p.layer(aa::circle(p.x(), p.y(), 0, 0, 3.0f), ui::BG);
    });
}

// Mic button (bottom left, T137): green mic = on (also while asleep: voice wakes it), blue = hearing you,
// red + slash = off (the grey "on" looked switched off to the user)
void FaceScreen::drawMic(LGFX_Sprite& c, int cx, int cy, bool muted, bool hearing) {
    const uint16_t bg = muted ? ui::ERR : (hearing ? ui::ACCENT : ui::PANEL_HI);
    const uint16_t fg = (muted || hearing) ? ui::TEXT : ui::OK;
    gMicIcon.draw(c, cx, cy, (muted ? 1 : 0) | (hearing ? 2 : 0), [=](aa::Painter& p) {
        const float x = p.x(), y = p.y();
        p.layer(aa::circle(x, y, 0, 0, 17.0f), bg);
        float d = aa::segment(x, y, 0, -7.5f, 0, -1.5f, 4.3f);              // capsule
        d = fminf(d, aa::arc(x, y, 0, -3.0f, 8.0f, 1.15f, 10.0f, 170.0f));  // holder
        d = fminf(d, aa::segment(x, y, 0, 5.0f, 0, 9.0f, 1.15f));           // stem
        d = fminf(d, aa::segment(x, y, -4.5f, 9.5f, 4.5f, 9.5f, 1.15f));    // base
        p.layer(d, fg);
        if (muted) {
            p.layer(aa::segment(x, y, -9.5f, -9.5f, 9.5f, 9.5f, 2.8f), bg);  // a gap around the slash
            p.layer(aa::segment(x, y, -9.5f, -9.5f, 9.5f, 9.5f, 1.3f), fg);
        }
    });
}

void FaceScreen::drawStatus(LGFX_Sprite& c, const UiStatus& s) {
    const int cy = 15;
    // Wi-Fi: a fan of 3 arcs over a dot, lit by signal strength
    int bars = 0;
    if (s.wifi) bars = s.rssi > -58 ? 4 : (s.rssi > -68 ? 3 : (s.rssi > -78 ? 2 : 1));
    const uint16_t off = !s.wifi ? (s.configured ? 0x4208 : ui::ERR) : 0x2945;
    gWifiIcon.draw(c, kWifiX, kWifiY, bars | (s.wifi ? 8 : 0) | (s.configured ? 16 : 0), [=](aa::Painter& p) {
        const float x = p.x(), y = p.y() - 7.0f;  // the fan's origin sits low in the icon
        p.layer(aa::circle(x, y, 0, 0, 2.0f), bars >= 1 ? ui::OK : off);
        static const float kR[] = {5.5f, 10.0f, 14.5f};
        for (int i = 0; i < 3; i++) {
            p.layer(aa::arc(x, y, 0, 0, kR[i], 1.45f, 225.0f, 315.0f), bars >= i + 2 ? ui::OK : off);
        }
    });

    // T141/T187: notification bell - always shown so the user can check active alerts or past anticipation history;
    // lit in amber when any reminder / timer / price alert / anticipation watch is active
    _bellShown = (bool)_openAlerts;
    if (_bellShown) {
        const bool active = (s.reminders + s.priceAlerts + s.anticWatches) > 0;
        const uint16_t bellCol = active ? ui::WARN : ui::DIM;
        gBellIcon.draw(c, kBellX, kBellY, active ? 1 : 0, [bellCol](aa::Painter& p) {
            const float x = p.x(), y = p.y() - 0.5f;
            float d = aa::circle(x, y, 0, -2.0f, 6.0f);                          // the dome
            d = fminf(d, aa::roundRect(x, y, 0, 2.0f, 6.0f, 4.0f, 1.0f));         // the body
            d = fminf(d, aa::roundRect(x, y, 0, 5.8f, 8.6f, 1.3f, 1.2f));         // the rim
            d = fminf(d, aa::circle(x, y, 0, -8.6f, 1.6f));                       // the knob
            p.layer(d, bellCol);
            p.layer(aa::circle(x, y, 0, 9.0f, 2.1f), bellCol);                   // the clapper
        });
    }

    // the clock: Oswald, equal-width digits (nothing moves when a minute changes)
#if !defined(LCD_SQUARE_PANEL)  // T230: the 240x240 face shows only the four corner icons
    if (s.clock[0]) bigfont::draw(c, ClockText28, s.clock, ui::W / 2, cy, 1, ui::TEXT, true);
#endif

    // battery % or USB power
    const int bx = kBatteryX;
    const bool usb = s.battery < 0;
    const int pct = usb ? 0 : (s.battery > 100 ? 100 : s.battery);
    const bool charging = !usb && s.charging;  // T170: on USB with a cell - the percent plus a bolt over the fill
    const uint16_t batCol = usb ? ui::OK : (pct > 30 ? ui::OK : (pct > 20 ? ui::WARN : ui::ERR));
    gBatteryIcon.draw(c, bx, kBatteryY, usb ? -1 : (charging ? 1000 + pct : pct), [=](aa::Painter& p) {
        const float x = p.x(), y = p.y();
        p.layer(fabsf(aa::roundRect(x, y, -1.5f, 0, 11.5f, 6.8f, 2.6f)) - 0.8f, usb || charging ? ui::OK : ui::DIM);
        p.layer(aa::roundRect(x, y, 11.6f, 0, 1.5f, 3.0f, 1.0f), usb || charging ? ui::OK : ui::DIM);
        if (!usb && pct > 0) {
            const float w = 18.0f * pct / 100.0f;
            p.layer(aa::roundRect(x, y, -10.5f + w / 2, 0, w / 2, 4.2f, 1.2f), charging ? ui::DIM : batCol);
        }
        if (usb || charging) {  // a lightning bolt
            float d = aa::segment(x, y, 1.0f, -5.0f, -4.5f, 0.8f, 1.05f);
            d = fminf(d, aa::segment(x, y, -4.5f, 0.8f, 1.5f, -0.8f, 1.05f));
            d = fminf(d, aa::segment(x, y, 1.5f, -0.8f, -4.0f, 5.0f, 1.05f));
            p.layer(d, ui::OK);
        }
    });
    char buf[8];
    if (usb) snprintf(buf, sizeof(buf), "USB");
    else snprintf(buf, sizeof(buf), "%d%%", pct);
#if defined(LCD_SQUARE_PANEL)
    // Show battery % (or USB) right below the icon inside the bottom-left corner glass tab
    const uint16_t pctCol = (usb || charging) ? ui::OK : (pct > 20 ? ui::TEXT : ui::ERR);
    bigfont::draw(c, ClockText20, buf, bx, kBatteryY + 18, 1, pctCol, true);
#else
    bigfont::draw(c, ClockText20, buf, bx - 18, cy, 2, usb ? ui::OK : ui::TEXT, true);
#endif

    const bool attention = _state == AVATAR_SETUP && (_now / 600) % 2;
    drawGear(c, kGearX, kGearY, attention ? ui::ACCENT : (UiManager::kSquarePanel ? ui::TEXT : ui::DIM));
}

// Lightweight fingerprint of what drawClock() renders: allows uiTask to skip redraws + SPI pushes
// when nothing changed (1 fps for themes with seconds/blinking colon, 1/min for static square themes).
uint32_t FaceScreen::clockSignature(uint32_t now) const {
    const time_t t = time(nullptr);
    struct tm lt{};
    localtime_r(&t, &lt);
    const bool synced = t > 1700000000;
    const SettingsData cfg = gSettings.get();
    const uint8_t theme = cfg.clockTheme % kClockThemeCount;
#if defined(LCD_SQUARE_PANEL)
    // Themes 2 (flip cards) and 5 (huge HH/MM) on the 240x240 panel have no seconds or blinking colon.
    const bool perSec = (theme != 2 && theme != 5);
    const uint16_t color = clockColorRgb565(cfg.clockColor) ? clockColorRgb565(cfg.clockColor) : _eyeColor;
#else
    const bool perSec = true;  // every 320x240 clock theme blinks its colon or moves a second hand/ring
    const uint16_t color = clockColorRgb565(cfg.clockColor) ? clockColorRgb565(cfg.clockColor) : _eyes.color();
#endif
    UiStatus st;
    {
        Guard g(_lock);
        st = _status;
    }
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t v) {
        h ^= v;
        h *= 16777619u;
    };
    mix(theme);
    mix(color);
    mix(synced ? 1u : 0u);
    if (synced) {
        mix((uint32_t)lt.tm_year);
        mix((uint32_t)lt.tm_yday);
        mix((uint32_t)lt.tm_hour);
        mix((uint32_t)lt.tm_min);
        if (perSec) mix((uint32_t)lt.tm_sec);
    }
    mix(st.wxValid ? 1u : 0u);
    if (st.wxValid) {
        mix((uint32_t)(int32_t)lroundf(st.wxTemp * 10.0f));
        mix((uint32_t)st.wxCode);
        mix(st.wxIsDay ? 1u : 0u);
        mix((uint32_t)(int32_t)st.wxPm25);
        mix((uint32_t)(int32_t)st.wxHumidity);
    }
    mix(gUi.toastActive(now) ? 1u : 0u);
    return h;
}

// Power save: 7 clock themes (T129 / T135 / T136) in one neon colour the user picks: the clock as big as the screen
// allows, no "พูดหรือแตะเพื่อปลุก" line, nothing drifts (the user: text moving every minute looked broken)
void FaceScreen::drawClock(LGFX_Sprite& c) {
    static const char* const kMonths[] = {"มกราคม", "กุมภาพันธ์", "มีนาคม", "เมษายน", "พฤษภาคม", "มิถุนายน",
                                          "กรกฎาคม", "สิงหาคม", "กันยายน", "ตุลาคม", "พฤศจิกายน", "ธันวาคม"};
    static const char* const kShortMonths[] = {"ม.ค.", "ก.พ.", "มี.ค.", "เม.ย.", "พ.ค.", "มิ.ย.",
                                               "ก.ค.", "ส.ค.", "ก.ย.", "ต.ค.", "พ.ย.", "ธ.ค."};
    static const char* const kDays[] = {"อาทิตย์", "จันทร์", "อังคาร", "พุธ", "พฤหัสบดี", "ศุกร์", "เสาร์"};
    c.fillScreen(ui::BG);
    const time_t t = time(nullptr);
    struct tm lt{};
    localtime_r(&t, &lt);
    const bool synced = t > 1700000000;
    const int cx = ui::W / 2;

    UiStatus st;
    {
        Guard g(_lock);
        st = _status;
    }

    const SettingsData cfg = gSettings.get();
    const uint8_t theme = cfg.clockTheme % kClockThemeCount;
    // the neon set: P the colour, S softer text, D lines / unlit parts, U the unlit 7-segment glow
#if defined(LCD_SQUARE_PANEL)
    const uint16_t P = clockColorRgb565(cfg.clockColor) ? clockColorRgb565(cfg.clockColor) : _eyeColor;
#else
    const uint16_t P = clockColorRgb565(cfg.clockColor) ? clockColorRgb565(cfg.clockColor) : _eyes.color();
#endif
    const uint16_t S = dimTo(P, 62), D = dimTo(P, 24), U = dimTo(P, 9);
    const bool colon = !synced || !(lt.tm_sec & 1);

    char hh[4] = "--", mm[4] = "--", ss[6] = ":--";
    if (synced) {
        snprintf(hh, sizeof(hh), "%02d", lt.tm_hour);
        snprintf(mm, sizeof(mm), "%02d", lt.tm_min);
        snprintf(ss, sizeof(ss), ":%02d", lt.tm_sec);
    }
    char longDate[96] = "", shortDate[48] = "";
    if (synced) {
        snprintf(longDate, sizeof(longDate), "วัน%sที่ %d %s %d", kDays[lt.tm_wday % 7], lt.tm_mday,
                 kMonths[lt.tm_mon % 12], lt.tm_year + 1900 + 543);
        snprintf(shortDate, sizeof(shortDate), "%s %d", kShortMonths[lt.tm_mon % 12], lt.tm_year + 1900 + 543);
    }

#if defined(LCD_SQUARE_PANEL)
    // T230: the seven themes as 240x240 watch faces (they were laid out for 320 px: cut off at the sides)
    {
        static const char* const kMonEn[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                             "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
        static const char* const kDayEn[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
        char shortLine[64] = "";  // "เสาร์ 21 พ.ย." - the date that fits 240 px
        if (synced) snprintf(shortLine, sizeof(shortLine), "%s %d %s", kDays[lt.tm_wday % 7], lt.tm_mday, kShortMonths[lt.tm_mon % 12]);
        char hm[8];
        snprintf(hm, sizeof(hm), "%s:%s", hh, mm);
        char wxLine[96] = "";
        if (st.wxValid) {
            if (st.wxPm25 >= 0) snprintf(wxLine, sizeof(wxLine), "%.0f°C %s • PM2.5 %d", st.wxTemp, wx::describe(st.wxCode), (int)st.wxPm25);
            else snprintf(wxLine, sizeof(wxLine), "%.0f°C %s • ชื้น %d%%", st.wxTemp, wx::describe(st.wxCode), (int)st.wxHumidity);
        }
        const int cy = ui::H / 2;
        switch (theme) {
            case 0:  // digital + weather
                seg7::hhmm(c, hh, mm, cx, 58, 40, 78, 8, P, U, colon);
                gUi.drawFitted(c, shortLine, cx, 118, ui::W - 16, gUi.thai26(), S, textdatum_t::middle_center);
                drawWeatherCard(c, st, 6, 144, ui::W - 12, 90, P, S, D);
                break;
            case 1: {  // a 60-second ring around the whole face
                const int R = 114;
                c.fillSmoothCircle(cx, cy, R, dimTo(P, 6));
                for (int i = 0; i < 60; i++) {
                    const float a = (i * 6 - 90) * 0.0174533f;
                    const bool lit = synced && i <= lt.tm_sec;
                    const bool major = (i % 5) == 0;
                    const float r0 = major ? R - 15.0f : R - 10.0f, r1 = R - 3.0f;
                    const uint16_t col = lit ? (i == lt.tm_sec ? ui::TEXT : P) : (major ? D : U);
                    c.drawWideLine(cx + cosf(a) * r0, cy + sinf(a) * r0, cx + cosf(a) * r1, cy + sinf(a) * r1,
                                   major ? 2.2f : 1.4f, col);
                }
                gUi.drawFitted(c, shortLine, cx, cy - 52, 150, gUi.thai20(), S, textdatum_t::middle_center);
                bigfont::draw(c, ClockDigits64, hm, cx, cy - 2, 1, P, true);
                bigfont::draw(c, ClockText28, ss, cx, cy + 42, 1, S, true);
                if (st.wxValid) {
                    char tBuf[16];
                    snprintf(tBuf, sizeof(tBuf), "%.0f°C", st.wxTemp);
                    gUi.drawFitted(c, tBuf, cx, cy + 74, 100, gUi.thai20(), S, textdatum_t::middle_center);
                }
                break;
            }
            case 2: {  // two flip cards
                const int cardW = 104, cardH = 108, cardY = 8;
                for (int k = 0; k < 2; k++) {
                    const int x = k ? cx + 6 : cx - 6 - cardW;
                    c.fillSmoothRoundRect(x, cardY, cardW, cardH, 14, dimTo(P, 10));
                    c.drawRoundRect(x, cardY, cardW, cardH, 14, P);
                    bigfont::draw(c, ClockDigits64, k ? mm : hh, x + cardW / 2, cardY + cardH / 2 + 2, 1, P, true);
                    c.drawFastHLine(x + 2, cardY + cardH / 2, cardW - 4, ui::BG);
                    c.drawFastHLine(x + 2, cardY + cardH / 2 + 1, cardW - 4, ui::BG);
                }
                gUi.drawFitted(c, shortLine, cx, 134, ui::W - 16, gUi.thai26(), S, textdatum_t::middle_center);
                drawWeatherCard(c, st, 6, 156, ui::W - 12, 78, P, S, D);
                break;
            }
            case 4: {  // analog dial, the whole face
                const int R = 116;
                c.fillSmoothCircle(cx, cy, R, dimTo(P, 6));
                c.drawCircle(cx, cy, R, D);
                for (int i = 0; i < 60; i++) {
                    const float a = (i * 6 - 90) * 0.0174533f;
                    const bool major = (i % 5) == 0;
                    const float r0 = major ? R - 15.0f : R - 8.0f, r1 = R - 4.0f;
                    c.drawWideLine(cx + cosf(a) * r0, cy + sinf(a) * r0, cx + cosf(a) * r1, cy + sinf(a) * r1,
                                   major ? 1.8f : 0.8f, major ? S : D);
                }
                static const char* const kNum[] = {"12", "3", "6", "9"};
                for (int q = 0; q < 4; q++) {
                    const float a = (q * 90 - 90) * 0.0174533f;
                    bigfont::draw(c, ClockText28, kNum[q], cx + (int)(cosf(a) * (R - 30)), cy + (int)(sinf(a) * (R - 30)), 1, P);
                }
                if (synced) {  // the date in the lower half, under the hands' hub
                    char d[16];
                    snprintf(d, sizeof(d), "%s %d", kDayEn[lt.tm_wday % 7], lt.tm_mday);
                    gUi.drawFitted(c, d, cx, cy + 44, 100, gUi.thai20(), S, textdatum_t::middle_center);
                    const float sec = lt.tm_sec, m = lt.tm_min + sec / 60.0f, h = (lt.tm_hour % 12) + m / 60.0f;
                    const auto hand = [&](float deg, float len, float tail, float r, uint16_t col) {
                        const float a = (deg - 90) * 0.0174533f;
                        c.drawWideLine(cx - cosf(a) * tail, cy - sinf(a) * tail, cx + cosf(a) * len, cy + sinf(a) * len, r, col);
                    };
                    hand(h * 30, R * 0.52f, 10, 4.5f, P);
                    hand(m * 6, R * 0.78f, 12, 3.0f, P);
                    hand(sec * 6, R * 0.86f, 18, 1.1f, ui::TEXT);
                }
                c.fillSmoothCircle(cx, cy, 6, P);
                c.fillSmoothCircle(cx, cy, 2, ui::BG);
                break;
            }
            case 5: {  // huge digits, hours over minutes, the day / date / temperature between them
                bigfont::draw(c, ClockDigits116, hh, cx, 62, 1, P, true);
                bigfont::draw(c, ClockDigits116, mm, cx, 180, 1, S, true);
                char mid[48];
                if (st.wxValid) snprintf(mid, sizeof(mid), "%s %d • %.0f°C", kDayEn[lt.tm_wday % 7], lt.tm_mday, st.wxTemp);
                else snprintf(mid, sizeof(mid), "%s %s %d", kDayEn[lt.tm_wday % 7], kMonEn[lt.tm_mon % 12], lt.tm_mday);
                if (synced) gUi.drawFitted(c, mid, cx, 121, ui::W - 12, gUi.thai20(), S, textdatum_t::middle_center);
                break;
            }
            case 6: {  // sun & moon over the horizon, 7-segment time under it
                const int hy = 84, arx = 100, ary = 58;
                const int mod = lt.tm_hour * 60 + lt.tm_min;
                const bool day = mod >= 360 && mod < 1080;
                const float frac = day ? (mod - 360) / 720.0f : ((mod - 1080 + 1440) % 1440) / 720.0f;
                constexpr int kDots = 40;
                for (int k = 0; k <= kDots; k++) {
                    const float a = 3.14159f * k / kDots;
                    const bool passed = synced && (float)k / kDots <= frac;
                    c.fillCircle(cx - (int)(cosf(a) * arx), hy - (int)(sinf(a) * ary), passed ? 2 : 1, passed ? P : D);
                }
                c.drawFastHLine(cx - arx - 10, hy, 2 * arx + 20, D);
                if (synced) {
                    const float a = 3.14159f * frac;
                    const int bx = cx - (int)(cosf(a) * arx), by = hy - (int)(sinf(a) * ary);
                    if (day) {
                        for (int r = 0; r < 8; r++) {
                            const float ra = r * 0.785398f;
                            c.drawWideLine(bx + cosf(ra) * 13, by + sinf(ra) * 13, bx + cosf(ra) * 18, by + sinf(ra) * 18, 1.0f, ui::WARN);
                        }
                        c.fillSmoothCircle(bx, by, 10, ui::WARN);
                    } else {
                        c.fillSmoothCircle(bx, by, 10, 0xE71C);
                        c.fillSmoothCircle(bx + 5, by - 4, 9, ui::BG);
                    }
                    const int left = day ? 1080 - mod : (mod < 360 ? 360 - mod : 1800 - mod);
                    char lineLeft[64];
                    if (left >= 60) snprintf(lineLeft, sizeof(lineLeft), "อีก %d:%02d ชม. %s", left / 60, left % 60, day ? "ตะวันตก" : "ตะวันขึ้น");
                    else snprintf(lineLeft, sizeof(lineLeft), "อีก %d นาที %s", left, day ? "ตะวันตก" : "ตะวันขึ้น");
                    gUi.drawFitted(c, lineLeft, cx, hy - 30, 150, gUi.thai20(), S, textdatum_t::middle_center);
                }
                seg7::hhmm(c, hh, mm, cx, 150, 40, 70, 8, P, U, colon);
                if (synced) gUi.drawFitted(c, wxLine[0] ? wxLine : shortLine, cx, 216, ui::W - 12, gUi.thai20(), S, textdatum_t::middle_center);
                break;
            }
            default:  // 3: classic minimal - sleeping eyes, the largest 7-segment time, date, weather
                drawSleepingEyes(c, cx, 12, 26, 30, P);
                seg7::hhmm(c, hh, mm, cx, 100, 44, 100, 10, P, U, colon);
                gUi.drawFitted(c, shortLine, cx, 176, ui::W - 12, gUi.thai26(), S, textdatum_t::middle_center);
                if (wxLine[0]) gUi.drawFitted(c, wxLine, cx, 214, ui::W - 12, gUi.thai20(), S, textdatum_t::middle_center);
                break;
        }
        (void)longDate;
        return;
    }
#else
    if (theme == 0) {
        // ============================================================
        // Theme 0: ดิจิทัล + สภาพอากาศ - 7-segment time across the screen, date, weather card
        // ============================================================
        seg7::hhmm(c, hh, mm, cx, 62, 54, 100, 11, P, U, colon);
        gUi.drawFitted(c, longDate, cx, 136, 304, gUi.thai26(), S, textdatum_t::middle_center);
        drawWeatherCard(c, st, 8, 158, ui::W - 16, 76, P, S, D);

    } else if (theme == 1) {
        // ============================================================
        // Theme 1: สมาร์ทวอช วงแหวน - 60-second ring filling the height, date + weather complications on the right
        // ============================================================
        const int rcx = 112, rcy = 120, R = 106;
        c.fillSmoothCircle(rcx, rcy, R, dimTo(P, 6));
        for (int i = 0; i < 60; i++) {
            const float a = (i * 6 - 90) * 0.0174533f;
            const bool lit = synced && i <= lt.tm_sec;
            const bool major = (i % 5) == 0;
            const float r0 = major ? R - 15.0f : R - 10.0f, r1 = R - 3.0f;
            const uint16_t col = lit ? (i == lt.tm_sec ? ui::TEXT : P) : (major ? D : U);
            c.drawWideLine(rcx + cosf(a) * r0, rcy + sinf(a) * r0, rcx + cosf(a) * r1, rcy + sinf(a) * r1,
                           major ? 2.2f : 1.4f, col);
        }
        drawSleepingEyes(c, rcx, rcy - 52, 16, 10, S);
        char hm[8];
        snprintf(hm, sizeof(hm), "%s:%s", hh, mm);
        bigfont::draw(c, ClockDigits64, hm, rcx, rcy - 2, 1, P, true);
        bigfont::draw(c, ClockText28, ss, rcx, rcy + 46, 1, S, true);

        const int rx = 226, rw = 88, rmid = rx + rw / 2;
        c.fillSmoothRoundRect(rx, 12, rw, 102, 10, dimTo(P, 8));
        c.fillSmoothRoundRect(rx, 12, rw, 28, 10, P);
        c.fillRect(rx, 28, rw, 12, P);
        if (synced) {
            gUi.drawFitted(c, kDays[lt.tm_wday % 7], rmid, 26, rw - 8, gUi.thai20(), ui::BG, textdatum_t::middle_center);
            char day[4];
            snprintf(day, sizeof(day), "%d", lt.tm_mday);
            bigfont::draw(c, ClockText42, day, rmid, 68, 1, P, true);
            gUi.drawFitted(c, shortDate, rmid, 100, rw - 8, gUi.thai20(), S, textdatum_t::middle_center);
        }
        c.fillSmoothRoundRect(rx, 124, rw, 104, 10, dimTo(P, 8));
        c.drawRoundRect(rx, 124, rw, 104, 10, D);
        if (st.wxValid) {
            wx::drawIcon(c, rmid, 152, 28, st.wxCode, st.wxIsDay);
            char tBuf[16];
            snprintf(tBuf, sizeof(tBuf), "%.0f°C", st.wxTemp);
            bigfont::draw(c, ClockText42, tBuf, rmid, 188, 1, P, true);
            char sub[32];
            if (st.wxPm25 >= 0) snprintf(sub, sizeof(sub), "PM2.5 %d", (int)st.wxPm25);
            else snprintf(sub, sizeof(sub), "ชื้น %d%%", (int)st.wxHumidity);
            gUi.drawFitted(c, sub, rmid, 214, rw - 8, gUi.thai20(), S, textdatum_t::middle_center);
        } else {
            gUi.drawFitted(c, "รออากาศ...", rmid, 176, rw - 8, gUi.thai20(), D, textdatum_t::middle_center);
        }

    } else if (theme == 2) {
        // ============================================================
        // Theme 2: ฟลิปการ์ด ไซเบอร์ - two tall flip cards with the big Oswald digits, date, weather card
        // ============================================================
        const int cardY = 6, cardH = 136, cardW = 140;
        const int lx = cx - 10 - cardW, rx = cx + 10;
        for (int k = 0; k < 2; k++) {
            const int x = k ? rx : lx;
            c.fillSmoothRoundRect(x, cardY, cardW, cardH, 14, dimTo(P, 10));
            c.drawRoundRect(x, cardY, cardW, cardH, 14, P);
            bigfont::draw(c, ClockDigits116, k ? mm : hh, x + cardW / 2, cardY + cardH / 2 + 2, 1, P, true);
            c.drawFastHLine(x + 2, cardY + cardH / 2, cardW - 4, ui::BG);  // the fold
            c.drawFastHLine(x + 2, cardY + cardH / 2 + 1, cardW - 4, ui::BG);
        }
        if (colon) {
            c.fillSmoothCircle(cx, cardY + cardH / 2 - 24, 5, P);
            c.fillSmoothCircle(cx, cardY + cardH / 2 + 24, 5, P);
        }
        gUi.drawFitted(c, longDate, cx, 160, 304, gUi.thai26(), S, textdatum_t::middle_center);
        drawWeatherCard(c, st, 8, 178, ui::W - 16, 58, P, S, D);

    } else if (theme == 4) {
        // ============================================================
        // Theme 4: อนาล็อก เข็มนาฬิกา (T135) - dial the full height, date / time / weather column on the right
        // ============================================================
        const int acx = 114, acy = 120, R = 110;
        c.fillSmoothCircle(acx, acy, R, dimTo(P, 6));
        c.drawCircle(acx, acy, R, D);
        for (int i = 0; i < 60; i++) {
            const float a = (i * 6 - 90) * 0.0174533f;
            const bool major = (i % 5) == 0;
            const float r0 = major ? R - 15.0f : R - 8.0f, r1 = R - 4.0f;
            c.drawWideLine(acx + cosf(a) * r0, acy + sinf(a) * r0, acx + cosf(a) * r1, acy + sinf(a) * r1,
                           major ? 1.8f : 0.8f, major ? S : D);
        }
        static const char* const kNum[] = {"12", "3", "6", "9"};
        for (int q = 0; q < 4; q++) {
            const float a = (q * 90 - 90) * 0.0174533f;
            bigfont::draw(c, ClockText28, kNum[q], acx + (int)(cosf(a) * (R - 30)), acy + (int)(sinf(a) * (R - 30)),
                          1, P);
        }
        drawSleepingEyes(c, acx, acy + 36, 16, 10, S);
        if (synced) {
            const float s = lt.tm_sec, m = lt.tm_min + s / 60.0f, h = (lt.tm_hour % 12) + m / 60.0f;
            const auto hand = [&](float deg, float len, float tail, float r, uint16_t col) {
                const float a = (deg - 90) * 0.0174533f;
                c.drawWideLine(acx - cosf(a) * tail, acy - sinf(a) * tail, acx + cosf(a) * len, acy + sinf(a) * len, r,
                               col);
            };
            hand(h * 30, R * 0.52f, 10, 4.5f, P);
            hand(m * 6, R * 0.78f, 12, 3.0f, P);
            hand(s * 6, R * 0.86f, 18, 1.1f, ui::TEXT);
        }
        c.fillSmoothCircle(acx, acy, 6, P);
        c.fillSmoothCircle(acx, acy, 2, ui::BG);

        const int rmid = 272, rw = 88;
        if (synced) {
            gUi.drawFitted(c, kDays[lt.tm_wday % 7], rmid, 20, rw, gUi.thai20(), P, textdatum_t::middle_center);
            char day[4];
            snprintf(day, sizeof(day), "%d", lt.tm_mday);
            bigfont::draw(c, ClockText42, day, rmid, 56, 1, P, true);
            gUi.drawFitted(c, shortDate, rmid, 88, rw, gUi.thai20(), S, textdatum_t::middle_center);
            char hm[8];
            snprintf(hm, sizeof(hm), "%s:%s", hh, mm);
            bigfont::draw(c, ClockText28, hm, rmid, 118, 1, S, true);
        }
        c.drawFastHLine(rmid - rw / 2 + 6, 138, rw - 12, D);
        if (st.wxValid) {
            wx::drawIcon(c, rmid, 162, 26, st.wxCode, st.wxIsDay);
            char tBuf[16];
            snprintf(tBuf, sizeof(tBuf), "%.0f°C", st.wxTemp);
            bigfont::draw(c, ClockText42, tBuf, rmid, 198, 1, P, true);
            char sub[32];
            if (st.wxPm25 >= 0) snprintf(sub, sizeof(sub), "PM2.5 %d", (int)st.wxPm25);
            else snprintf(sub, sizeof(sub), "ชื้น %d%%", (int)st.wxHumidity);
            gUi.drawFitted(c, sub, rmid, 226, rw, gUi.thai20(), S, textdatum_t::middle_center);
        } else {
            gUi.drawFitted(c, "รออากาศ...", rmid, 176, rw, gUi.thai20(), D, textdatum_t::middle_center);
        }

    } else if (theme == 5) {
        // ============================================================
        // Theme 5: ตัวเลขใหญ่ ตั้งโต๊ะ (T135, the user's photo of a desk clock: date / huge digits / day + weather)
        // ============================================================
        // English like the photo (the user: these faces need not be Thai - sharp and good-looking first), all Oswald
        static const char* const kMonEn[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                             "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
        static const char* const kDayEn[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
        if (synced) {
            char date[32];
            snprintf(date, sizeof(date), "%s %d, %d", kMonEn[lt.tm_mon % 12], lt.tm_mday, lt.tm_year + 1900);
            bigfont::draw(c, ClockText42, date, cx, 24, 1, P, true);
        }
        // HH : MM in equal digit cells around the centre colon: always centred, nothing moves when a digit changes
        const int colonW = bigfont::width(ClockDigits116, ":");
        bigfont::draw(c, ClockDigits116, hh, cx - colonW / 2 - 2, 112, 2, P, true);
        bigfont::draw(c, ClockDigits116, mm, cx + colonW / 2 + 2, 112, 0, P, true);
        if (colon) bigfont::draw(c, ClockDigits116, ":", cx, 106, 1, P);
        if (synced) bigfont::draw(c, ClockText42, kDayEn[lt.tm_wday % 7], 14, 200, 0, P);
        if (st.wxValid) {
            char tBuf[16];
            snprintf(tBuf, sizeof(tBuf), "%.0f°C", st.wxTemp);
            bigfont::draw(c, ClockText42, tBuf, 308, 200, 2, P, true);
            wx::drawIcon(c, 308 - bigfont::width(ClockText42, tBuf, true) - 30, 198, 36, st.wxCode, st.wxIsDay);
        }

    } else if (theme == 6) {
        // ============================================================
        // Theme 6: ดวงอาทิตย์ & ดวงจันทร์ (T135) - sky arc 06:00 - 18:00 - 06:00, 7-segment time under the horizon
        // ============================================================
        const int hy = 94, arx = 134, ary = 72;
        const int mod = lt.tm_hour * 60 + lt.tm_min;  // minutes since midnight
        const bool day = mod >= 360 && mod < 1080;
        const float frac = day ? (mod - 360) / 720.0f : ((mod - 1080 + 1440) % 1440) / 720.0f;
        constexpr int kDots = 48;
        for (int k = 0; k <= kDots; k++) {
            const float a = 3.14159f * k / kDots;
            const bool passed = synced && (float)k / kDots <= frac;
            c.fillCircle(cx - (int)(cosf(a) * arx), hy - (int)(sinf(a) * ary), passed ? 2 : 1, passed ? P : D);
        }
        c.drawFastHLine(cx - arx - 10, hy, 2 * arx + 20, D);
        if (synced) {
            const float a = 3.14159f * frac;
            const int bx = cx - (int)(cosf(a) * arx), by = hy - (int)(sinf(a) * ary);
            if (day) {
                for (int r = 0; r < 8; r++) {
                    const float ra = r * 0.785398f;
                    c.drawWideLine(bx + cosf(ra) * 14, by + sinf(ra) * 14, bx + cosf(ra) * 19, by + sinf(ra) * 19, 1.0f,
                                   ui::WARN);
                }
                c.fillSmoothCircle(bx, by, 11, ui::WARN);
            } else {
                c.fillSmoothCircle(bx, by, 11, 0xE71C);
                c.fillSmoothCircle(bx + 6, by - 4, 10, ui::BG);  // crescent
            }
            // time to the next sunrise / sunset (fixed 06:00 / 18:00: Thailand is near the equator)
            const int left = day ? 1080 - mod : (mod < 360 ? 360 - mod : 1800 - mod);
            char lineLeft[80];
            if (left >= 60) {
                snprintf(lineLeft, sizeof(lineLeft), "อีก %d ชม. %d นาที %s", left / 60, left % 60,
                         day ? "ตะวันตกดิน" : "ตะวันขึ้น");
            } else {
                snprintf(lineLeft, sizeof(lineLeft), "อีก %d นาที %s", left, day ? "ตะวันตกดิน" : "ตะวันขึ้น");
            }
            gUi.drawFitted(c, lineLeft, cx, hy - 36, 190, gUi.thai20(), S, textdatum_t::middle_center);
        }
        drawSleepingEyes(c, cx, hy - 14, 18, 10, P);

        seg7::hhmm(c, hh, mm, cx, 158, 46, 82, 10, P, U, colon);
        char line[128];
        if (st.wxValid) {
            snprintf(line, sizeof(line), "%s %d %s • %.0f°C %s", kDays[lt.tm_wday % 7], lt.tm_mday,
                     kShortMonths[lt.tm_mon % 12], st.wxTemp, wx::describe(st.wxCode));
        } else {
            snprintf(line, sizeof(line), "%s", longDate);
        }
        if (synced) gUi.drawFitted(c, line, cx, 222, 308, gUi.thai20(), S, textdatum_t::middle_center);

    } else {
        // ============================================================
        // Theme 3: คลาสสิก มินิมอล - sleeping eyes over the largest 7-segment time, date, one weather line
        // ============================================================
        drawSleepingEyes(c, cx, 10, 36, 40, P);
        seg7::hhmm(c, hh, mm, cx, 100, 56, 128, 12, P, U, colon);
        gUi.drawFitted(c, longDate, cx, 190, 304, gUi.thai26(), S, textdatum_t::middle_center);
        if (st.wxValid) {
            char wxLine[128];
            if (st.wxPm25 >= 0) {
                snprintf(wxLine, sizeof(wxLine), "%s %.1f°C • %s • PM2.5 %d", st.wxCity[0] ? st.wxCity : "อากาศ",
                         st.wxTemp, wx::describe(st.wxCode), (int)st.wxPm25);
            } else {
                snprintf(wxLine, sizeof(wxLine), "%s %.1f°C • %s • ชื้น %d%%", st.wxCity[0] ? st.wxCity : "อากาศ",
                         st.wxTemp, wx::describe(st.wxCode), (int)st.wxHumidity);
            }
            gUi.drawFitted(c, wxLine, cx, 222, 304, gUi.thai20(), S, textdatum_t::middle_center);
        }
    }
#endif  // !LCD_SQUARE_PANEL
}

// Small radio: body, speaker grille and antenna (fonts have no emoji)
void FaceScreen::drawRadioIcon(LGFX_Sprite& c, int cx, int cy, uint16_t color) {
    gRadioIcon.draw(c, cx, cy, color, [color](aa::Painter& p) {
        const float x = p.x(), y = p.y() - 2.0f;
        float d = fabsf(aa::roundRect(x, y, 0, 3.0f, 9.0f, 6.0f, 2.0f)) - 0.8f;  // body
        d = fminf(d, aa::circle(x, y, -3.5f, 3.5f, 2.8f));                         // speaker
        d = fminf(d, aa::segment(x, y, 3.0f, 1.0f, 3.0f, 6.0f, 0.75f));            // tuner
        d = fminf(d, aa::segment(x, y, 6.0f, 1.0f, 6.0f, 6.0f, 0.75f));
        d = fminf(d, aa::segment(x, y, -6.0f, -3.0f, 4.0f, -7.0f, 0.8f));          // antenna
        p.layer(d, color);
    });
}

// Radio / MP3 player shortcut button (bottom right)
void FaceScreen::drawRadioButton(LGFX_Sprite& c, int cx, int cy, bool active) {
    const uint16_t bg = active ? 0x0A32 : ui::PANEL_HI, note = active ? ui::ACCENT : ui::TEXT;
    const uint16_t beam = active ? ui::TEXT : ui::ACCENT;
    gRadioBtnIcon.draw(c, cx, cy, active, [=](aa::Painter& p) {
        const float x = p.x(), y = p.y();
        p.layer(aa::circle(x, y, 0, 0, 17.0f), bg);
        if (active) p.layer(fabsf(aa::circle(x, y, 0, 0, 16.2f)) - 0.8f, ui::ACCENT);
        float d = aa::circle(x, y, -5.0f, 5.0f, 3.3f);  // two beamed eighth notes
        d = fminf(d, aa::circle(x, y, 4.5f, 3.0f, 3.3f));
        d = fminf(d, aa::segment(x, y, -2.1f, 5.0f, -2.1f, -5.5f, 1.0f));
        d = fminf(d, aa::segment(x, y, 7.4f, 3.0f, 7.4f, -7.5f, 1.0f));
        p.layer(d, note);
        p.layer(aa::segment(x, y, -2.1f, -5.8f, 7.4f, -7.8f, 1.8f), beam);
    });
}

// T238: the language modes - a round button with two speech bubbles
void FaceScreen::drawLangButton(LGFX_Sprite& c, int cx, int cy) {
    gLangBtnIcon.draw(c, cx, cy, 0, [](aa::Painter& p) {
        const float x = p.x(), y = p.y();
        p.layer(aa::circle(x, y, 0, 0, 17.0f), ui::PANEL_HI);
        p.layer(aa::roundRect(x, y, -3.5f, -3.0f, 6.5f, 4.5f, 2.5f), ui::TEXT);  // the first bubble
        p.layer(aa::segment(x, y, -6.5f, 1.0f, -8.5f, 5.5f, 1.2f), ui::TEXT);
        p.layer(aa::roundRect(x, y, 3.5f, 3.5f, 6.0f, 4.5f, 2.5f), ui::ACCENT);  // the answer
        p.layer(aa::segment(x, y, 6.5f, 7.5f, 8.5f, 11.0f, 1.2f), ui::ACCENT);
    });
}

#if defined(LCD_SQUARE_PANEL)
namespace {
aa::Icon gCornerTab[4] = {aa::Icon(64, 64), aa::Icon(64, 64), aa::Icon(64, 64), aa::Icon(64, 64)};
}

/** T230: a curved glass tab in each corner of the face (a quarter disc of dark see-through glass, a thin rim). */
void FaceScreen::drawCorners(LGFX_Sprite& c) {
    for (int i = 0; i < 4; i++) {
        const float sx = (i & 1) ? 1.0f : -1.0f, sy = (i & 2) ? 1.0f : -1.0f;
        const int cx = (i & 1) ? kRight - 32 : kLeft + 32, cy = (i & 2) ? ui::H - 32 : 32;
        gCornerTab[i].draw(c, cx, cy, 1, [sx, sy](aa::Painter& p) {
            const float d = aa::circle(p.x(), p.y(), sx * 32.0f, sy * 32.0f, 54.0f);  // centred on the screen corner
            p.layer(d, 0x0841, 0.72f);
            p.layer(fabsf(d) - 0.8f, 0x3A7F, 0.85f);
        });
    }
}
#endif

void FaceScreen::draw(LGFX_Sprite& c) {
    struct ProfDraw {
        uint32_t t0;
        ~ProfDraw() { faceProf(3, micros() - t0); }
    } profDraw{micros()};
    if (_powerSave) {
        _radioShown = false;
        _radioBtnShown = false;
        _langBtnShown = false;
        _micShown = false;
        _bellShown = false;
        drawClock(c);
        return;
    }
#if defined(LCD_SQUARE_PANEL)
    if (_eyesFace) {  // T236
        c.fillScreen(ui::BG);
        _eyes.draw(c);
    } else {
        _orb.draw(c);  // (paints its own nebula background - the user: not plain black)
    }
#else
    c.fillScreen(ui::BG);
    _eyes.draw(c);
#endif

    UiStatus status;
    char hint[sizeof(_hint)];
    bool showHint;
    {
        Guard g(_lock);
        status = _status;
        showHint = _hint[0] && _hintTimer.active(_now);
        if (showHint) memcpy(hint, _hint, sizeof(hint));
    }
#if defined(LCD_SQUARE_PANEL)
    // T230: no buttons on the face (PWR = mic, a swipe = the player); the four corner icons only after a tap
    _radioBtnShown = _micShown = _radioShown = false;
    _bellShown = cornersVisible() && (bool)_openAlerts;
    if (cornersVisible()) {
        drawCorners(c);
        drawStatus(c, status);
    }
    // T236: the eyes face has no grey circle to show the mic is off - a small red mic under the eyes does
    if (_eyesFace && status.muted && !_subtitleVisible && !_facts.visible()) {
        drawMic(c, ui::W / 2, kMicY - 18, true, false);
    }
    if ((false)) {
#else
    drawStatus(c, status);
    {
#endif
    _radioBtnShown = _openRadio && !_subtitleVisible;
    if (_radioBtnShown) drawRadioButton(c, kRadioBtnX, kRadioBtnY, status.radio[0] != '\0');
    _langBtnShown = _openLang && !_subtitleVisible;  // T238
    if (_langBtnShown) drawLangButton(c, kLangBtnX, kLangBtnY);

    _micShown = !_subtitleVisible;
    if (_micShown) drawMic(c, kMicX, kMicY, status.muted, !status.muted && _state == AVATAR_LISTENING);

    _radioShown = status.radio[0] && !_subtitleVisible;
    if (status.radio[0] && !_subtitleVisible) {  // Internet radio: what is playing, between the mic and the buttons
        drawRadioIcon(c, kMicX + 34, 218, ui::ACCENT);
        const int rightStop = _langBtnShown    ? (kLangBtnX - 22)
                              : _radioBtnShown ? (kRadioBtnX - 22)
                                               : (kRight - 8);
        const int left = kMicX + 48;
        gUi.drawFitted(c, status.radio, left, 220, rightStop - left, gUi.thai20(), ui::DIM, textdatum_t::middle_left);
    }
    }  // the status row and the buttons (not on the 240x240 face)

    // T226: one at a time - while the fact box is up the subtitle steps aside, it comes back when the box has faded
    if (_subtitleVisible && _lineCount > 0 && !_facts.visible()) {
#if !defined(LCD_SQUARE_PANEL)
        c.fillRect(0, kSubtitleY - 4, ui::W, ui::H - kSubtitleY + 4, ui::BG);
#endif
        c.setFont(subtitleFont());
        c.setTextDatum(textdatum_t::top_center);
        const uint16_t textCol = _renderRole == 'u' ? ui::USER : (_renderRole == 'a' ? ui::TEXT : ui::DIM);
        char line[kTextCap];
        for (int i = 0; i < _lineCount; i++) {
            memcpy(line, _render + _lines[i].start, _lines[i].len);
            line[_lines[i].len] = '\0';
            const int ly = kSubtitleY + i * kSubLineH;
#if defined(LCD_SQUARE_PANEL)
            // T230: the text is a layer over the sound-wave circle - a see-through dark band behind each line and a
            // shadow under the letters instead of a black block
            const int tw = c.textWidth(line);
            dimBox(c, ui::W / 2 - tw / 2 - 10, ly - 1, tw + 20, kSubLineH, 70);
            c.setTextColor(ui::BG);
            c.drawString(line, ui::W / 2 + 1, ly + 1);
#endif
            c.setTextColor(textCol);
            c.drawString(line, ui::W / 2, ly);
        }
    }

    if (_facts.visible()) {  // T226: under the eyes (the subtitle is not drawn meanwhile)
        const FactBox::Style style{gUi.thai20(), 28, 18, 8, 14, kTextW - 16};
        _facts.draw(c, ui::W / 2, kFactsY, style, _now);
    }

    if (showHint) {
        c.setFont(gUi.thai20());
        const int w = c.textWidth(hint) + 24;
        const int x = (ui::W - w) / 2;
        c.fillSmoothRoundRect(x, 26, w, 26, 13, ui::PANEL_HI);
        c.setTextColor(ui::TEXT);
        c.setTextDatum(textdatum_t::middle_center);
        c.drawString(hint, ui::W / 2, 39);
    }
}
