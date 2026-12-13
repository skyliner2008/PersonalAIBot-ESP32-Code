/**
 * @file RadioWatch.cpp
 * @brief T231: the radio / MP3 player as a smartwatch app on the 240x240 panel (layout in RadioScreen.h)
 *
 * Two pages: the player (a big play button inside a ring - the song's progress, the sound's level as ticks around
 * it) and the list (one row per station / song). The colours are the face's: the person's cyan to the assistant's
 * magenta. The actions (pause, volume, play a row) are RadioScreen's, shared with the 320x240 layout.
 */

#include <math.h>

#include "../app/Settings.h"
#include "../audio/AudioManager.h"
#include "../audio/MusicLibrary.h"
#include "../audio/RadioPlayer.h"
#include "../audio/RadioStations.h"
#include "RadioScreen.h"

#if defined(LCD_SQUARE_PANEL)  // (set by the board header RadioScreen.h pulls in)

namespace {

// ---- player page ----
constexpr int kTopCY = 14, kTopH = 29;           // ‹ · time · ⏻
constexpr int kRow2CY = 42, kRow2B = 58;         // ☰ · [วิทยุ|MP3] · AI
constexpr int kSegW = 58, kSegX = 120 - kSegW;   // the source switch (two halves)
constexpr int kNameY = 73, kLine2Y = 98, kTitleB = 114;
constexpr int kCX = 120, kCY = 154;              // play button / ring centre
constexpr int kPlayR = 27, kRingR = 36;
constexpr int kSideDX = 78, kSideR = 21;         // previous / next
constexpr int kVolTop = 196, kVolTextY = 205, kVolY = 226;
constexpr int kVolX0 = 46, kVolW = 148, kVolBtnR = 14;
// ---- list page ----
constexpr int kListTop = 38, kRowH = 50, kRowGap = 6, kRowStep = kRowH + kRowGap;

enum Hit {
    kNone = -1,
    kBack = 1000,
    kClose,
    kList,
    kAi,
    kTabRadio,
    kTabMusic,
    kTitle,
    kPrev,
    kPlay,
    kNext,
    kMinus,
    kPlus,
    kVolBar
};

constexpr uint16_t c565(int r, int g, int b) {
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
constexpr uint16_t kTrack = c565(36, 36, 44);
constexpr uint16_t kRowCur = c565(46, 18, 92);  // the current row: dark violet
constexpr uint16_t kGlow = c565(40, 10, 70);

// the face's gradient: cyan (0) -> violet (0.5) -> magenta (1), scaled by k
uint16_t grad(float u, float k = 1.0f) {
    static const float kStops[5][3] = {{0, 1, 1}, {0, 0.72f, 1}, {0.5f, 0.22f, 1}, {1, 0.08f, 0.9f}, {1, 0, 0.6f}};
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    const float f = u * 4;
    int i = (int)f;
    if (i > 3) i = 3;
    const float t = f - i;
    float rgb[3];
    for (int j = 0; j < 3; j++) {
        float v = (kStops[i][j] + (kStops[i + 1][j] - kStops[i][j]) * t) * k;
        rgb[j] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
    return lgfx::color565((uint8_t)(rgb[0] * 255), (uint8_t)(rgb[1] * 255), (uint8_t)(rgb[2] * 255));
}

void chevronLeft(LGFX_Sprite& c, int x, int y, uint16_t col) {
    c.drawWideLine(x + 7, y - 7, x, y, 2.5f, col);
    c.drawWideLine(x, y, x + 7, y + 7, 2.5f, col);
}

void skipIcon(LGFX_Sprite& c, int cx, int cy, bool next, uint16_t col) {
    if (next) {
        c.fillTriangle(cx - 7, cy - 8, cx - 7, cy + 8, cx + 5, cy, col);
        c.fillRect(cx + 5, cy - 8, 3, 17, col);
    } else {
        c.fillTriangle(cx + 7, cy - 8, cx + 7, cy + 8, cx - 5, cy, col);
        c.fillRect(cx - 8, cy - 8, 3, 17, col);
    }
}

int volAt(int x) {
    const int v = (int)lroundf((x - kVolX0) * 100.0f / kVolW / 5.0f) * 5;  // steps of 5 %
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

int dist2(int v) { return v * v; }

}  // namespace

// ============================================================
// Touch
// ============================================================

int RadioScreen::listRowAt(int y) const {
    if (y < kListTop - 2) return kNone;
    const float pos = y - kListTop + _listScroll;
    if (pos < 0) return kNone;
    const int i = (int)(pos / kRowStep);
    if (pos - i * kRowStep > kRowH || i >= count()) return kNone;
    return i;
}

float RadioScreen::listMaxScroll() const {
    const float total = kListTop + count() * kRowStep - kRowGap + 8;
    return total > ui::H ? total - ui::H : 0;
}

void RadioScreen::listScrollTo(int index) {
    if (index < 0) return;
    float target = index * kRowStep - (ui::H - kListTop - kRowH) / 2.0f;  // the row in the middle
    if (target < 0) target = 0;
    if (target > listMaxScroll()) target = listMaxScroll();
    _listScroll = target;
    _listVel = 0;
}

void RadioScreen::openList(bool on) {
    _list = on;
    _pressed = kNone;
    _listVel = 0;
    if (on) listScrollTo(_current);
}

int RadioScreen::watchHit(int x, int y) const {
    if (_list) {
        if (y < kListTop - 2) {
            if (x < 52) return kBack;
            if (x >= kSegX - 4 && x < 120) return kTabRadio;
            if (x >= 120 && x < kSegX + 2 * kSegW + 4) return kTabMusic;
            return kNone;
        }
        return listRowAt(y);
    }
    if (y < kTopH) return x < 52 ? kBack : x >= 188 ? kClose : kNone;
    if (y < kRow2B) {
        if (x < 50) return kList;
        if (x >= 190) return kAi;
        if (x >= kSegX - 4 && x < 120) return kTabRadio;
        if (x >= 120 && x < kSegX + 2 * kSegW + 4) return kTabMusic;
        return kNone;
    }
    if (y < kTitleB) return kTitle;
    if (y < kVolTop) {
        if (dist2(x - kCX) + dist2(y - kCY) <= dist2(kRingR)) return kPlay;
        if (dist2(x - (kCX - kSideDX)) + dist2(y - kCY) <= dist2(kSideR + 10)) return kPrev;
        if (dist2(x - (kCX + kSideDX)) + dist2(y - kCY) <= dist2(kSideR + 10)) return kNext;
        return kNone;
    }
    if (x < kVolX0 - 4) return kMinus;
    if (x >= kVolX0 + kVolW + 4) return kPlus;
    return kVolBar;
}

void RadioScreen::watchTouch(const TouchEvent& e) {
    switch (e.type) {
        case TouchEvent::Down:
            if (gUi.host()) gUi.host()->uiActivity();
            _fingerDown = true;
            _dragging = _listDrag = false;
            _lastX = e.x;
            _lastY = e.y;
            _listVel = 0;
            _pressed = watchHit(e.x, e.y);
            _onVolBar = !_list && _pressed == kVolBar;
            if (_onVolBar) _dragVol = volAt(e.x);
            break;
        case TouchEvent::Move: {
            const int dx = e.x - e.startX, dy = e.y - e.startY;
            if (_onVolBar) {  // the volume follows the finger (saved on release: each save writes NVS)
                _dragVol = volAt(e.x);
            } else if (_list && e.startY >= kListTop - 2 && (_listDrag || (abs(dy) > 8 && abs(dy) >= abs(dx)))) {
                const float d = (float)(_lastY - e.y);
                _listDrag = _dragging = true;
                _pressed = kNone;
                _listScroll += d;
                _listVel = d;
                if (_listScroll < 0) _listScroll = 0;
                if (_listScroll > listMaxScroll()) _listScroll = listMaxScroll();
            } else if (abs(dx) > 10 || abs(dy) > 10) {
                _dragging = true;
                _pressed = kNone;
            }
            _lastX = e.x;
            _lastY = e.y;
            break;
        }
        case TouchEvent::Up: {
            _fingerDown = false;
            _pressed = kNone;
            if (_onVolBar) {
                if (_dragVol >= 0) setVolume(_dragVol);
                _dragVol = -1;
                _onVolBar = false;
                break;
            }
            if (!_listDrag) _listVel = 0;
            const int dx = _lastX - e.startX, dy = _lastY - e.startY;
            if (!_list && dy < -50 && abs(dx) < -dy) {
                openList(true);  // swipe up: the list
            } else if (dx > 60 && abs(dy) < dx / 2) {
                if (_list) openList(false);                 // swipe right: back to the player ...
                else if (e.startX < 70) gUi.pop();           // ... or from the left edge, back to the face
            }
            break;
        }
        case TouchEvent::Tap: {
            if (_dragging) break;
            const int hit = watchHit(e.x, e.y);
            switch (hit) {
                case kBack:
                    if (_list) openList(false);
                    else gUi.pop();
                    break;
                case kClose: closePlayer(); break;
                case kList: openList(true); break;
                case kAi:
                case kTitle:
                    if (gUi.host()) gUi.host()->uiTap();  // the assistant, exactly like tapping the face
                    break;
                case kTabRadio:
                case kTabMusic: setMusic(hit == kTabMusic); break;
                case kPrev:
                case kNext: playIndex((_current < 0 ? 0 : _current) + (hit == kNext ? 1 : -1)); break;
                case kPlay:
                    _tapGlow = 1;
                    togglePause();
                    break;
                case kMinus:
                case kPlus: setVolume(gSettings.get().volume + (hit == kPlus ? 10 : -10)); break;
                case kVolBar: break;  // (set on release)
                default:
                    if (_list && hit >= 0) {
                        playIndex(hit);
                        openList(false);
                    }
                    break;
            }
            break;
        }
        case TouchEvent::LongPress:
            if (!_list && watchHit(e.startX, e.startY) == kTitle && gUi.host()) gUi.host()->uiLongPress();
            break;
    }
}

// ============================================================
// Animation
// ============================================================

void RadioScreen::watchTick(float dt) {
    if (!_fingerDown && fabsf(_listVel) > 0.3f) {  // fling
        _listScroll += _listVel;
        _listVel *= 0.90f;
        if (_listScroll < 0) _listScroll = 0, _listVel = 0;
        if (_listScroll > listMaxScroll()) _listScroll = listMaxScroll(), _listVel = 0;
    }
    float level = 0;
    for (float b : _bars) level += b;
    level /= 6;
    const float k = dt > 0 ? fminf(1.0f, dt * 10.0f) : 1.0f;
    _ring += (level - _ring) * k;
    _spin += dt * (0.25f + 1.2f * _ring);
    if (_spin > 6283.0f) _spin -= 6283.0f;
    _tapGlow = fmaxf(0.0f, _tapGlow - dt * 3.0f);
    // ~0.6 s; dt capped: the frame after the flick waited for playIndex() (the stream / file opening)
    const float ds = fminf(dt, 0.05f) * 1.7f;
    _slide = _slide > 0 ? fmaxf(0.0f, _slide - ds) : fminf(0.0f, _slide + ds);
}

// ============================================================
// Drawing
// ============================================================

void RadioScreen::watchDraw(LGFX_Sprite& c) {
    if (_list) {
        watchDrawList(c);
        return;
    }
    c.fillScreen(ui::BG);
    const bool active = gRadio.active();
    const bool mine = active && gRadio.isFile() == _music;
    const bool playing = _music ? gMusic.playing() : active;

    // ---- top: ‹ · time · ⏻ ----
    chevronLeft(c, 12, kTopCY, _pressed == kBack ? ui::DIM : ui::TEXT);
    const time_t t = time(nullptr);
    if (t > 1700000000) {
        struct tm lt;
        localtime_r(&t, &lt);
        char hm[8];
        snprintf(hm, sizeof(hm), "%02d:%02d", lt.tm_hour, lt.tm_min);
        c.setFont(&fonts::Font2);
        c.setTextColor(ui::TEXT);
        c.setTextDatum(textdatum_t::middle_center);
        c.drawString(hm, kCX, kTopCY);
    }
    const uint16_t pw = _pressed == kClose ? ui::DIM : ui::ERR;
    c.fillArc(222, kTopCY + 1, 8, 6, 300, 600, pw);  // power: open ring + bar
    c.fillRect(221, kTopCY - 9, 3, 9, pw);

    // ---- row 2: ☰ · [วิทยุ|MP3] · AI ----
    c.fillCircle(22, kRow2CY, 14, _pressed == kList ? ui::PANEL_HI : ui::PANEL);
    for (int k = 0; k < 3; k++) c.fillRoundRect(15, kRow2CY - 6 + k * 5, 14, 2, 1, ui::TEXT);
    const int segY = kRow2CY - 11;
    c.fillRoundRect(kSegX, segY, 2 * kSegW, 22, 11, ui::PANEL);
    c.fillRoundRect(kSegX + (_music ? kSegW : 0), segY, kSegW, 22, 11, _music ? grad(0.85f) : grad(0.1f));
    gUi.drawFitted(c, "วิทยุ", kSegX + kSegW / 2, kRow2CY, kSegW - 6, gUi.thai20(), _music ? ui::DIM : ui::BG,
                   textdatum_t::middle_center);
    gUi.drawFitted(c, "MP3", kSegX + kSegW + kSegW / 2, kRow2CY, kSegW - 6, gUi.thai20(), _music ? ui::BG : ui::DIM,
                   textdatum_t::middle_center);
    const AvatarState as = gUi.host() ? gUi.host()->uiState() : AVATAR_SLEEP;
    uint16_t aiBg = _pressed == kAi ? ui::PANEL_HI : ui::PANEL, aiFg = ui::TEXT;
    const char* aiText = nullptr;
    uint16_t aiCol = ui::DIM;
    if (as == AVATAR_LISTENING) aiBg = grad(0.1f), aiFg = ui::BG, aiText = "AI กำลังฟัง...", aiCol = grad(0.1f);
    else if (as == AVATAR_THINKING) aiBg = ui::WARN, aiFg = ui::BG, aiText = "AI กำลังคิด...", aiCol = ui::WARN;
    else if (as == AVATAR_SPEAKING) aiBg = grad(0.9f), aiFg = ui::BG, aiText = "AI กำลังพูด...", aiCol = grad(0.9f);
    else if (as == AVATAR_CONNECTING) aiText = "กำลังเรียก AI...", aiCol = ui::WARN;
    c.fillCircle(218, kRow2CY, 14, aiBg);
    c.fillRoundRect(215, kRow2CY - 9, 7, 11, 3, aiFg);  // mic
    c.fillArc(218, kRow2CY - 2, 7, 6, 0, 180, aiFg);
    c.fillRect(217, kRow2CY + 5, 3, 4, aiFg);

    // ---- what plays (tap = the assistant) ----
    char nameBuf[128], line2[160];
    uint16_t line2Col;
    const char* name = nowPlaying(nameBuf, sizeof(nameBuf), line2, sizeof(line2), line2Col);
    const int sx = kCX + (int)lroundf(_slide * fabsf(_slide) * 90.0f);  // a flick: the new name slides in (ease out)
    c.setClipRect(0, kRow2B, ui::W, kTitleB - kRow2B);
    gUi.drawFitted(c, name, sx, kNameY, 222, gUi.thai26(), _pressed == kTitle ? ui::DIM : ui::TEXT,
                   textdatum_t::middle_center);
    if (aiText) gUi.drawFitted(c, aiText, sx, kLine2Y, 222, gUi.thai20(), aiCol, textdatum_t::middle_center);
    else if (line2[0]) gUi.drawFitted(c, line2, sx, kLine2Y, 222, gUi.thai20(), line2Col, textdatum_t::middle_center);
    c.clearClipRect();

    // ---- the ring: level ticks around, the song's progress inside ----
    const float spinDeg = fmodf(_spin * 57.2958f, 360.0f);
    const bool sounding = mine && gRadio.state() == RadioPlayer::State::Playing;
    for (int i = 0; i < 40; i++) {
        const float aa = i * 9.0f + (sounding ? spinDeg * 0.2f : 0.0f);  // (0 deg = 3 o'clock, clockwise)
        const float wob = 0.55f + 0.45f * sinf(i * 1.9f + _spin * 3.0f) * cosf(i * 0.7f - _spin * 2.0f);
        const float len = 2.0f + (sounding ? fminf(1.0f, _ring * 1.6f) * wob * 9.0f : 0.0f);
        const float u = 0.5f + 0.5f * cosf(aa * 0.0174533f);  // by where it is: left cyan, right magenta (the face)
        c.fillArc(kCX, kCY, kRingR + 3, kRingR + 3 + (int)len, aa, aa + 4.5f, grad(u, sounding ? 1.0f : 0.35f));
    }
    c.fillArc(kCX, kCY, kRingR - 3, kRingR, 0, 360, kTrack);
    const float prog = _music && gRadio.isFile() ? gRadio.fileProgress() : -1.0f;
    if (prog > 0.002f) {
        const float end = prog * 360.0f;
        for (float a = 0; a < end; a += 6.0f) {
            const float a1 = fminf(a + 6.5f, end);
            c.fillArc(kCX, kCY, kRingR - 3, kRingR, 270 + a, 270 + a1, grad(a / 360.0f));
        }
        const float er = (270 + end) * 0.0174533f;
        c.fillCircle(kCX + (int)lroundf(cosf(er) * (kRingR - 1.5f)), kCY + (int)lroundf(sinf(er) * (kRingR - 1.5f)), 4,
                     ui::TEXT);
    } else if (mine && gRadio.state() == RadioPlayer::State::Connecting) {  // a spinner while it connects
        c.fillArc(kCX, kCY, kRingR - 3, kRingR, spinDeg * 3, spinDeg * 3 + 80, grad(0.5f));
    }
    // play / pause
    const int pr = kPlayR + (int)(3 * _tapGlow) + (_pressed == kPlay ? 2 : 0);
    if (playing) c.fillCircle(kCX, kCY, pr + 3, kGlow);
    c.fillCircle(kCX, kCY, pr, _pressed == kPlay ? grad(0.5f, 1.25f) : grad(0.5f));
    if (playing) {
        c.fillRoundRect(kCX - 9, kCY - 10, 6, 20, 2, ui::TEXT);
        c.fillRoundRect(kCX + 3, kCY - 10, 6, 20, 2, ui::TEXT);
    } else {
        c.fillTriangle(kCX - 7, kCY - 12, kCX - 7, kCY + 12, kCX + 13, kCY, ui::TEXT);
    }
    // previous / next
    for (int s = 0; s < 2; s++) {
        const int x = kCX + (s ? kSideDX : -kSideDX);
        const bool flicked = s ? _slide > 0.25f : _slide < -0.25f;  // the button the flick stood for lights up
        c.fillCircle(x, kCY, kSideR,
                     flicked ? grad(s ? 0.9f : 0.1f) : _pressed == (s ? kNext : kPrev) ? ui::PANEL_HI : ui::PANEL);
        skipIcon(c, x, kCY, s == 1, ui::TEXT);
    }

    // ---- volume: − ━━━●━━━ + ----
    const int v = _dragVol >= 0 ? _dragVol : _volume;
    char vol[8];
    snprintf(vol, sizeof(vol), "%d%%", v);
    c.fillRect(101, kVolTextY - 3, 4, 6, ui::DIM);  // speaker
    c.fillTriangle(103, kVolTextY, 109, kVolTextY - 6, 109, kVolTextY + 6, ui::DIM);
    c.setFont(&fonts::Font2);
    c.setTextColor(_onVolBar ? ui::TEXT : ui::DIM);
    c.setTextDatum(textdatum_t::middle_left);
    c.drawString(vol, 114, kVolTextY);
    c.fillRoundRect(kVolX0, kVolY - 3, kVolW, 6, 3, kTrack);
    const int w = kVolW * v / 100;
    for (int x = 0; x < w; x += 4) c.fillRect(kVolX0 + x, kVolY - 3, (w - x) < 4 ? (w - x) : 4, 6, grad((float)x / kVolW));
    c.fillCircle(kVolX0 + w, kVolY, _onVolBar ? 9 : 7, ui::TEXT);
    for (int s = 0; s < 2; s++) {
        const int x = s ? ui::W - 22 : 22;
        c.fillCircle(x, kVolY, kVolBtnR, _pressed == (s ? kPlus : kMinus) ? ui::PANEL_HI : ui::PANEL);
        c.fillRect(x - 7, kVolY - 1, 14, 3, ui::TEXT);
        if (s) c.fillRect(x - 1, kVolY - 7, 3, 15, ui::TEXT);
    }
}

void RadioScreen::watchDrawList(LGFX_Sprite& c) {
    c.fillScreen(ui::BG);
    const int n = count();
    const bool mine = gRadio.active() && gRadio.isFile() == _music;
    const bool playing = _music ? gMusic.playing() : gRadio.active();

    c.setClipRect(0, kListTop - 4, ui::W, ui::H - (kListTop - 4));
    for (int i = 0; i < n; i++) {
        const int y = kListTop + i * kRowStep - (int)_listScroll;
        if (y > ui::H || y + kRowH < kListTop - 4) continue;
        RadioStation s;
        if (_music) {  // song name + its folder (else its number)
            if (!gMusic.get((size_t)i, s.name, sizeof(s.name), s.genre, sizeof(s.genre))) continue;
            if (!s.genre[0]) snprintf(s.genre, sizeof(s.genre), "เพลงที่ %d", i + 1);
        } else if (!gStations.get((size_t)i, s)) {
            continue;
        }
        const bool cur = i == _current;
        c.fillRoundRect(8, y, ui::W - 16, kRowH, 16, _pressed == i ? ui::PANEL_HI : cur ? kRowCur : ui::PANEL);
        if (cur) c.fillRoundRect(8, y + 10, 4, kRowH - 20, 2, _music ? grad(0.85f) : grad(0.1f));
        gUi.drawFitted(c, s.name, 22, y + 16, 176, gUi.thai20(), ui::TEXT);
        gUi.drawFitted(c, s.genre, 22, y + 36, 176, gUi.thai20(), cur ? grad(0.3f, 0.9f) : ui::DIM);
        if (cur && mine && playing) {  // three level bars
            for (int b = 0; b < 3; b++) {
                const int h = 6 + (int)(fminf(1.0f, _bars[b * 2] * 1.5f) * 16);
                c.fillRoundRect(206 + b * 7, y + kRowH / 2 + 10 - h, 4, h, 2, grad(0.2f + b * 0.3f));
            }
        } else if (cur) {
            c.fillTriangle(208, y + kRowH / 2 - 8, 208, y + kRowH / 2 + 8, 222, y + kRowH / 2, ui::DIM);
        }
    }
    c.clearClipRect();
    if (!n) {
        const char* empty = !_music ? "ยังไม่มีสถานี - เพิ่มได้ที่ Studio"
                            : gMusic.available() ? "ไม่มีไฟล์ .mp3 ใน /music"
                                                 : "ไม่มี SD card";
        gUi.drawFitted(c, empty, ui::W / 2, 130, ui::W - 20, gUi.thai20(), ui::DIM, textdatum_t::middle_center);
    }
    // scroll bar (right edge)
    const float maxS = listMaxScroll();
    if (maxS > 0) {
        const int trackH = ui::H - kListTop - 12;
        const float total = maxS + (ui::H - kListTop);
        int thumbH = (int)(trackH * (ui::H - kListTop) / total);
        if (thumbH < 18) thumbH = 18;
        const int ty = kListTop + 4 + (int)((trackH - thumbH) * (_listScroll / maxS));
        c.fillRoundRect(ui::W - 5, ty, 3, thumbH, 1, ui::DIM);
    }

    // header over the rows: ‹ · [วิทยุ|MP3] · how many
    c.fillRect(0, 0, ui::W, kListTop - 4, ui::BG);
    chevronLeft(c, 12, 17, _pressed == kBack ? ui::DIM : ui::TEXT);
    c.fillRoundRect(kSegX, 6, 2 * kSegW, 22, 11, ui::PANEL);
    c.fillRoundRect(kSegX + (_music ? kSegW : 0), 6, kSegW, 22, 11, _music ? grad(0.85f) : grad(0.1f));
    gUi.drawFitted(c, "วิทยุ", kSegX + kSegW / 2, 17, kSegW - 6, gUi.thai20(), _music ? ui::DIM : ui::BG,
                   textdatum_t::middle_center);
    gUi.drawFitted(c, "MP3", kSegX + kSegW + kSegW / 2, 17, kSegW - 6, gUi.thai20(), _music ? ui::BG : ui::DIM,
                   textdatum_t::middle_center);
    char num[8];
    snprintf(num, sizeof(num), "%d", n);
    c.setFont(&fonts::Font2);
    c.setTextColor(ui::DIM);
    c.setTextDatum(textdatum_t::middle_right);
    c.drawString(num, ui::W - 12, 17);
}

#endif  // LCD_SQUARE_PANEL
