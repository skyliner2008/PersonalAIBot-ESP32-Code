/**
 * @file LangScreen.cpp
 * @brief T238: the language modes' screen (interpreter, lessons, meeting notes) - see LangScreen.h
 *        (one source for src/ and firmware-p4/src/: keep the two copies the same)
 */

#include "LangScreen.h"

#include <math.h>
#include <sdkconfig.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>

#include "../util/LiveLang.h"
#include "../util/TextWrap.h"

LangScreen gLangUi;

namespace {

enum : uint8_t {
    kBack = 1,
    kTileInterp,
    kTileLesson,
    kTileMeet,
    kMine,
    kOther,
    kSwapSetup,
    kStartInterp,
    kSwap,
    kStop,
    kLessonLang,
    kLessonStart,
    kLessonDrill,
    kLessonReview,
    kLessonEnd,
    kMeetStart,
    kMeetSummary,
    kMeetList,
    kPickPrev,
    kPickNext,
    kMeetSumOne,   // T241: the text page's buttons
    kMeetDel,
    kMeetDelYes,
    kMeetDelNo,
    kPick0 = 100,  // + the language's index in livelang::table()
    kMeetRow0 = 150,  // T241: + the row on the list of saved meetings (100 at most)
};
constexpr size_t kMeetRows = 100;
constexpr size_t kViewMax = 128 * 1024;  // T241: the text page reads this much of a meeting (3 hours: ~100 KB)

constexpr uint16_t kBox = 0x10A3;       // caption boxes / tiles
constexpr uint16_t kBoxLine = 0x2945;
constexpr uint16_t kGo = 0x0466;        // start (green)
constexpr uint16_t kStopCol = 0xA165;   // stop (soft red)
constexpr uint16_t kTileCol[3] = {0x14BF, 0xD460, 0x0576};  // interpreter blue, lessons amber, meetings teal

// the three geometries: the 240x240 watch (Waveshare 1.54), the 320x240 panels, the P4's 480x800 portrait
constexpr bool kTall = ui::H > ui::W;
constexpr bool kWide = !kTall && ui::W >= 300;
constexpr bool kHasHome = kWide;  // the tiles page: three tiles side by side fit 320x240 only - the others swipe
constexpr bool kNarrow = !kWide && !kTall;  // the 240x240 watch: shorter words on the buttons
constexpr float kS = kTall ? 1.7f : 1.0f;  // icons, rings, corners
constexpr int kPad = kTall ? 20 : 10;      // the buttons' side margin
constexpr int kGap = kTall ? 20 : 10;      // between two buttons
constexpr int kBtnH = kTall ? 92 : 40;     // the bottom row
constexpr int kBtnY = ui::H - kBtnH - (kTall ? 32 : 6);
constexpr int kLh = kTall ? 46 : 26;       // a line of the body font
constexpr int kLhBig = kTall ? 56 : 31;    // ... of the big one (the translation)
constexpr int kPickCols = kTall ? 3 : (kWide ? 4 : 3), kPickRows = kTall ? 6 : 3;

constexpr int S(float v) { return (int)(v * kS + 0.5f); }

#if defined(CONFIG_IDF_TARGET_ESP32P4)
const lgfx::IFont* fBody() { return gUi.thai34(); }  // (26 px read small on the 4.3" screen)
const lgfx::IFont* fButton() { return gUi.thai34(); }
const lgfx::IFont* fBig() { return gUi.thai44b(); }  // the languages, the translation
#else
const lgfx::IFont* fBody() { return gUi.thai20(); }
const lgfx::IFont* fButton() { return gUi.thai20(); }
const lgfx::IFont* fBig() { return gUi.thai26(); }
#endif

const char* fit(const char* words, const char* watch) { return kNarrow ? watch : words; }  // the watch's shorter ones

void mmss(char* out, size_t cap, uint32_t sec) {
    snprintf(out, cap, "%02lu:%02lu", (unsigned long)(sec / 60), (unsigned long)(sec % 60));
}

// the swipe's row: (the tiles,) ล่าม, สอนภาษา, ประชุม - the picker is no part of it
constexpr int kNone = -9;
int indexOf(LangScreen::Page p) {
    switch (p) {
        case LangScreen::Page::Home: return kHasHome ? -1 : kNone;
        case LangScreen::Page::Interpreter: return 0;
        case LangScreen::Page::Lesson: return 1;
        case LangScreen::Page::Meeting: return 2;
        default: return kNone;
    }
}
bool inRow(int i) { return i >= (kHasHome ? -1 : 0) && i <= 2; }
LangScreen::Page pageAt(int i) {
    return i < 0 ? LangScreen::Page::Home
                 : (i == 0 ? LangScreen::Page::Interpreter : (i == 1 ? LangScreen::Page::Lesson : LangScreen::Page::Meeting));
}

}  // namespace

// ============================================================ state + touch

void LangScreen::onEnter() {
    _pressed = -1;
    _slide = _slideTo = 0;
    _sliding = _hdrag = _vdrag = false;
    closeMeeting();  // T241: (its text is let go: PSRAM)
    _msg[0] = '\0';
    if (gUi.host()) gUi.host()->uiLiveState(_st);
    if (_openAt != Page::Home) {
        _page = _openAt;
    } else {  // the mode that is on, else the tiles (no tiles page: the mode page seen last)
        _page = _st.mode == UiLiveState::Interpreter ? Page::Interpreter
                : _st.mode == UiLiveState::Meeting   ? Page::Meeting
                : _st.mode == UiLiveState::Drill || _st.lessonLang[0] ? Page::Lesson
                : kHasHome                                            ? Page::Home
                                                                      : _lastMode;
    }
    _openAt = Page::Home;
    _lastLive = _st.mode;
    if (_st.mode == UiLiveState::Interpreter) {  // the languages it runs with now
        snprintf(_mine, sizeof(_mine), "%s", _st.from);
        snprintf(_other, sizeof(_other), "%s", _st.target);
    }
    if (!_lessonLang[0]) {
        snprintf(_lessonLang, sizeof(_lessonLang), "%s",
                 _st.lessonLang[0] ? _st.lessonLang : (_st.lastLesson[0] ? _st.lastLesson : "en"));
    }
}

void LangScreen::addHit(int x, int y, int w, int h, uint8_t id) {
    // T238: a button near an edge reaches the edge - two taps 3-4 px under "หยุดแปล" (y 237-238 of 240) did nothing
    if (x <= 10) {
        w += x;
        x = 0;
    }
    if (x + w >= ui::W - 10) w = ui::W - x;
    if (y + h >= ui::H - 10) h = ui::H - y;
    if (_hitCount < kMaxHits) _hits[_hitCount++] = Hit{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, id};
}

int LangScreen::hitAt(int x, int y) const {
    if (UiManager::hitBack(x, y)) return kBack;
    for (int i = _hitCount - 1; i >= 0; i--) {
        const Hit& h = _hits[i];
        if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) return h.id;
    }
    return -1;
}

void LangScreen::onTouch(const TouchEvent& e) {
    if (gUi.host()) gUi.host()->uiActivity();
    const int dx = e.x - e.startX, dy = e.y - e.startY;
    switch (e.type) {
        case TouchEvent::Down:
            _pressed = hitAt(e.x, e.y);
            _hdrag = _vdrag = false;
            _downAt = millis();
            _scrollAtDown = _scroll;
            break;
        case TouchEvent::Move:
            if (_page == Page::MeetList || _page == Page::MeetView) {  // T241: up / down scrolls (no swipe here)
                if (!_vdrag && abs(dy) > 8 && abs(dy) >= abs(dx)) {
                    _vdrag = true;
                    _pressed = -1;
                }
                if (_vdrag) {
                    _scroll = _scrollAtDown - dy;
                    if (_scroll > _scrollMax) _scroll = _scrollMax;
                    if (_scroll < 0) _scroll = 0;
                }
                break;
            }
            if (!_hdrag && abs(dx) > 12 && abs(dx) > abs(dy) * 3 / 2) {
                _hdrag = true;
                _pressed = -1;  // a swipe, not a press
            }
            if (_hdrag && indexOf(_page) != kNone) {  // the page follows the finger
                const bool open = inRow(indexOf(_page) + (dx < 0 ? 1 : -1));
                float s = open ? (float)dx : dx / 4.0f;  // nothing that way: it gives a little, then springs back
                if (s > ui::W) s = ui::W;
                if (s < -ui::W) s = -ui::W;
                _slide = s;
                _sliding = false;
            }
            break;
        case TouchEvent::Up:
            _pressed = -1;
            if (_page == Page::MeetList || _page == Page::MeetView) break;
            if (_hdrag || (abs(dx) > 30 && abs(dx) > abs(dy) * 3 / 2)) endSwipe(dx, dy);
            _hdrag = false;
            break;
        case TouchEvent::Tap: {
            // where the finger came down (the pressed look is drawn there too): the last point of a finger rolling off
            // the glass could be a row lower (the user: "จิ้มแถวแรก แต่โดนแถว 2")
            if (_sliding || _slide != 0 || _vdrag) break;
            const int id = hitAt(e.startX, e.startY);
            _pressed = -1;
            if (id > 0) act((uint8_t)id);
            break;
        }
        default:
            break;
    }
}

// a sideways swipe ended: the next / previous mode page slides in (far or fast enough), else this one springs back
void LangScreen::endSwipe(int dx, int dy) {
    (void)dy;
    const int dir = dx < 0 ? 1 : -1;  // to the left = the next page
    if (_page == Page::Picker) {
        if (abs(dx) > 40) _pickPage += dir;  // (drawPicker keeps it in range)
        if (_pickPage < 0) _pickPage = 0;
        return;
    }
    const int i = indexOf(_page);
    if (i == kNone) return;
    const bool flick = millis() - _downAt < 300 && abs(dx) > 30;
    const bool go = inRow(i + dir) && (abs(dx) > ui::W / 4 || flick);
    _slideTo = go ? (float)(-dir * ui::W) : 0.0f;
    _sliding = true;
}

void LangScreen::tick(uint32_t now, float dt) {
    _now = now;
    _pulse += dt * 4.0f;
    if (_pulse > 6.2832f) _pulse -= 6.2832f;
    if (_sliding) {
        const float k = dt * 16.0f > 1.0f ? 1.0f : dt * 16.0f;
        _slide += (_slideTo - _slide) * k;
        if (fabsf(_slideTo - _slide) < 3.0f) {
            if (_slideTo != 0) _page = pageAt(indexOf(_page) + (_slideTo < 0 ? 1 : -1));
            _slide = _slideTo = 0;
            _sliding = false;
        }
    }
    if (gUi.host()) gUi.host()->uiLiveState(_st);
    // a mode that starts (by voice, the PC app, a button) shows its page - once: ‹ / a swipe still go elsewhere
    if (_st.mode != _lastLive) {
        _lastLive = _st.mode;
        if (_page != Page::Picker && _st.mode != UiLiveState::None) {
            _page = _st.mode == UiLiveState::Interpreter ? Page::Interpreter
                    : _st.mode == UiLiveState::Meeting   ? Page::Meeting
                                                         : Page::Lesson;
            _slide = _slideTo = 0;
            _sliding = _hdrag = false;
        }
    }
}

void LangScreen::startPicker(uint8_t slot) {
    _pickSlot = slot;
    _pickBack = _page;
    _page = Page::Picker;
    // open on the page that has the language picked now
    const char* cur = slot == 0 ? _mine : slot == 1 ? _other : _lessonLang;
    size_t n;
    const livelang::Lang* t = livelang::table(n);
    const int per = kPickCols * kPickRows;
    _pickPage = 0;
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(cur, t[i].code)) _pickPage = (int)i / per;
    }
}

void LangScreen::ask(const char* what) {  // the lessons / the saved meetings are the assistant's: a typed request
    if (gUi.host() && gUi.host()->uiAsk(what)) {
        autoOpened = false;
        gUi.popToRoot();  // the conversation is on the face
    } else {
#if defined(CONFIG_IDF_TARGET_ESP32P4)
        Serial.println("[UI] language screen: the request did not go through");
#else
        gUi.setToast("ส่งคำขอไม่สำเร็จ ลองใหม่", 2000);
#endif
    }
}

void LangScreen::act(uint8_t id) {
    UiHost* host = gUi.host();
    UiLiveCmd cmd;
    char buf[120];
    if (id >= kMeetRow0) {  // T241: a saved meeting on the list
        openMeeting(id - kMeetRow0);
        return;
    }
    if (id >= kPick0) {
        size_t n;
        const livelang::Lang* t = livelang::table(n);
        const size_t i = id - kPick0;
        if (i < n) {
            char* slot = _pickSlot == 0 ? _mine : _pickSlot == 1 ? _other : _lessonLang;
            char* otherSlot = _pickSlot == 0 ? _other : _pickSlot == 1 ? _mine : nullptr;
            if (otherSlot && !strcmp(otherSlot, t[i].code)) {  // the language of the other side: they swap
                memcpy(otherSlot, slot, 12);
            }
            snprintf(slot, 12, "%s", t[i].code);
        }
        _page = _pickBack;
        return;
    }
    switch (id) {
        case kBack:
            if (_page == Page::Picker) _page = _pickBack;
            else if (_page == Page::MeetView) openMeetings();  // T241: back to the list (read again)
            else if (_page == Page::MeetList) _page = Page::Meeting;
            else if (kHasHome && _page != Page::Home) _page = Page::Home;
            else {
                autoOpened = false;
                gUi.pop();
            }
            break;
        case kPickPrev: _pickPage--; break;
        case kPickNext: _pickPage++; break;
        case kTileInterp: _page = Page::Interpreter; break;
        case kTileLesson: _page = Page::Lesson; break;
        case kTileMeet: _page = Page::Meeting; break;
        case kMine: startPicker(0); break;
        case kOther: startPicker(1); break;
        case kLessonLang: startPicker(2); break;
        case kSwapSetup: {
            char t[12];
            memcpy(t, _mine, sizeof(t));
            memcpy(_mine, _other, sizeof(t));
            memcpy(_other, t, sizeof(t));
            break;
        }
        case kStartInterp:
            if (!host || _st.pending || _st.mode != UiLiveState::None) break;
            cmd.op = UiLiveCmd::StartInterpreter;
            snprintf(cmd.from, sizeof(cmd.from), "%s", _mine);
            snprintf(cmd.target, sizeof(cmd.target), "%s", _other);
            host->uiLiveCommand(cmd);
            break;
        case kMeetStart:
            if (!host || _st.pending || _st.mode != UiLiveState::None) break;
            cmd.op = UiLiveCmd::StartMeeting;
            host->uiLiveCommand(cmd);
            break;
        case kSwap:
        case kStop:
            if (!host) break;
            cmd.op = id == kSwap ? UiLiveCmd::Swap : UiLiveCmd::Stop;
            host->uiLiveCommand(cmd);
            break;
        case kLessonStart:
            snprintf(buf, sizeof(buf), _st.lessonLang[0] ? "สอนภาษา%sต่อเลย" : "เริ่มสอนภาษา%sให้หน่อย",
                     livelang::label(_lessonLang));
            ask(buf);
            break;
        case kLessonDrill:
            snprintf(buf, sizeof(buf), "ฝึกออกเสียงภาษา%s", livelang::label(_lessonLang));
            ask(buf);
            break;
        case kLessonReview:
            snprintf(buf, sizeof(buf), "ทบทวนคำศัพท์ภาษา%s", livelang::label(_lessonLang));
            ask(buf);
            break;
        case kLessonEnd: ask("จบบทเรียนภาษาวันนี้แล้ว"); break;
        case kMeetSummary: ask("สรุปบันทึกประชุมครั้งล่าสุดให้ฟังหน่อย"); break;
        case kMeetList: openMeetings(); break;  // T241: the list on the screen (was a question to the assistant)
        case kMeetSumOne:
            snprintf(buf, sizeof(buf), "สรุปบันทึกประชุมเมื่อ %s ให้ฟังหน่อย", _view.when);
            ask(buf);
            break;
        case kMeetDel:
            if (!_view.recording) _delAsk = true;
            break;
        case kMeetDelNo: _delAsk = false; break;
        case kMeetDelYes: {
            _delAsk = false;
            const char* why = host ? host->uiDeleteMeeting(_view.name) : "ลบไม่ได้";
            if (why) {
                note(why);
            } else {
                openMeetings();
                note("ลบบันทึกแล้ว");
            }
            break;
        }
        default: break;
    }
}

// ============================================================ T241: the saved meetings

void LangScreen::note(const char* text) {
    snprintf(_msg, sizeof(_msg), "%s", text ? text : "");
    _msgUntil = millis() + 2500;
}

void LangScreen::openMeetings() {
    closeMeeting();
    if (gUi.host()) gUi.host()->uiMeetings(_meets);  // (the card is read here only: not every frame)
    if (_meets.size() > kMeetRows) _meets.resize(kMeetRows);
    _page = Page::MeetList;
    _scroll = _scrollMax = 0;
}

void LangScreen::closeMeeting() {
    std::string().swap(_viewText);  // the memory goes back (PSRAM)
    std::vector<textwrap::Line>().swap(_viewLines);
    _viewSize = 0;
    _delAsk = false;
}

void LangScreen::openMeeting(size_t i) {
    if (i >= _meets.size() || !gUi.host()) return;
    _view = _meets[i];
    _viewSize = gUi.host()->uiMeetingText(_view.name, _viewText, kViewMax);
    if (_viewSize < 0) {
        closeMeeting();
        note("เปิดบันทึกนี้ไม่ได้");
        return;
    }
    const lgfx::IFont* font = fBody();
    const int w = ui::W - 2 * kPad - S(6);  // (the scroll bar at the right)
    _viewLines = textwrap::wrap(_viewText.data(), _viewText.size(), w, [&](uint32_t cp) -> int {
        if (cp > 0xFFFF) return 10;
        lgfx::FontMetrics m;
        font->updateFontMetric(&m, (uint16_t)cp);
        return m.x_advance;
    });
    _page = Page::MeetView;
    _scroll = _scrollMax = 0;
    _delAsk = false;
}

void LangScreen::drawNote(LGFX_Sprite& c) {
    if (!_msg[0] || (int32_t)(millis() - _msgUntil) >= 0) return;
    const int h = kTall ? 70 : 34, w = ui::W - 2 * kPad, y = ui::H / 2 - h / 2;
    c.fillSmoothRoundRect(kPad, y, w, h, S(10), ui::PANEL_HI);
    gUi.drawFitted(c, _msg, ui::W / 2, y + h / 2, w - S(16), fBody(), ui::TEXT, textdatum_t::middle_center);
}

void LangScreen::drawMeetList(LGFX_Sprite& c) {
    const int top = ui::kTitleH + (kTall ? 12 : 4), bottom = ui::H - (kTall ? 24 : 2);
    const int rowH = kTall ? 104 : 46, gap = kTall ? 12 : 6;
    if (_meets.empty()) {
        wrapped(c, "ยังไม่มีบันทึกประชุมที่เก็บไว้ (เก็บในการ์ด SD)", kPad, top + (bottom - top) / 2 - kLh,
                ui::W - 2 * kPad, 2, fBody(), kLh, ui::DIM, nullptr, false);
        gUi.drawTitle(c, "บันทึกประชุม", true);
        return;
    }
    const int total = (int)_meets.size() * (rowH + gap) - gap;
    _scrollMax = total > bottom - top ? total - (bottom - top) : 0;
    if (_scroll > _scrollMax) _scroll = _scrollMax;
    c.setClipRect(0, top, ui::W, bottom - top);
    for (size_t i = 0; i < _meets.size(); i++) {
        const int y = top + (int)i * (rowH + gap) - _scroll;
        if (y + rowH <= top || y >= bottom) continue;
        const UiMeeting& m = _meets[i];
        const uint8_t id = (uint8_t)(kMeetRow0 + i);
        c.fillSmoothRoundRect(kPad, y, ui::W - 2 * kPad, rowH, S(10), _pressed == id ? ui::PANEL_HI : kBox);
        c.fillSmoothRoundRect(kPad, y, S(6), rowH, S(3), m.recording ? ui::ERR : kTileCol[2]);  // a teal edge
        char size[24];
        if (m.recording) snprintf(size, sizeof(size), "• กำลังจด");
        else if (m.bytes < 1024) snprintf(size, sizeof(size), "%lu B", (unsigned long)m.bytes);
        else snprintf(size, sizeof(size), "%.1f KB", m.bytes / 1024.0f);
        const int sw = kTall ? 150 : (kNarrow ? 64 : 84);
        gUi.drawFitted(c, m.when, kPad + S(16), y + rowH / 2, ui::W - 2 * kPad - sw - S(24), fBody(), ui::TEXT,
                       textdatum_t::middle_left);
        gUi.drawFitted(c, size, ui::W - kPad - S(10), y + rowH / 2, sw, fBody(), m.recording ? ui::ERR : ui::DIM,
                       textdatum_t::middle_right);
        // (a row half off the list is tapped only where it shows)
        const int hy = y < top ? top : y, hb = y + rowH > bottom ? bottom : y + rowH;
        if (!_vdrag && hb > hy) addHit(kPad, hy, ui::W - 2 * kPad, hb - hy, id);
    }
    c.clearClipRect();
    if (_scrollMax > 0) {  // where the list is
        const int track = bottom - top, th = std::max(S(16), track * (bottom - top) / total);
        const int ty = top + (track - th) * _scroll / _scrollMax;
        c.fillRoundRect(ui::W - S(4), ty, S(3), th, 1, ui::LINE);
    }
    char title[48];
    snprintf(title, sizeof(title), "บันทึกประชุม (%u)", (unsigned)_meets.size());
    gUi.drawTitle(c, title, true);
}

void LangScreen::drawMeetView(LGFX_Sprite& c) {
    const int top = ui::kTitleH + (kTall ? 12 : 4);
    const int barY = kBtnY, bottom = barY - (kTall ? 16 : 4);
    const int lh = kLh, x0 = kPad;
    const int total = (int)_viewLines.size() * lh;
    _scrollMax = total > bottom - top ? total - (bottom - top) : 0;
    if (_scroll > _scrollMax) _scroll = _scrollMax;
    c.setFont(fBody());
    c.setTextDatum(textdatum_t::top_left);
    c.setClipRect(0, top, ui::W, bottom - top);
    const size_t first = (size_t)(_scroll / lh);
    char line[256];
    for (size_t i = first; i < _viewLines.size(); i++) {
        const int y = top + (int)i * lh - _scroll;
        if (y >= bottom) break;
        const textwrap::Line& l = _viewLines[i];
        if (!l.len) continue;  // a blank line between paragraphs
        const size_t n = l.len < sizeof(line) - 1 ? l.len : sizeof(line) - 1;
        memcpy(line, _viewText.data() + l.start, n);
        line[n] = '\0';
        const bool lineStart = l.start == 0 || _viewText[l.start - 1] == '\n';
        int x = x0;
        if (lineStart && n >= 7 && line[0] == '[' && line[3] == ':' && line[6] == ']') {  // a paragraph's [HH:MM]
            const char keep = line[7];
            line[7] = '\0';
            c.setTextColor(ui::ACCENT);
            c.drawString(line, x, y);
            x += c.textWidth(line) + S(4);
            line[7] = keep;
            c.setTextColor(ui::TEXT);
            c.drawString(line + (keep == ' ' ? 8 : 7), x, y);
        } else {
            c.setTextColor(l.start == 0 ? ui::DIM : ui::TEXT);  // the header line ("บันทึกประชุม ...")
            c.drawString(line, x, y);
        }
    }
    c.clearClipRect();
    if (_scrollMax > 0) {
        const int track = bottom - top, th = std::max(S(16), track * (bottom - top) / total);
        const int ty = top + (track - th) * _scroll / _scrollMax;
        c.fillRoundRect(ui::W - S(4), ty, S(3), th, 1, ui::LINE);
    }
    if (_viewSize > (long)_viewText.size()) {  // (more than the page reads)
        gUi.drawFitted(c, "...ยาวเกินจอ แสดงเฉพาะช่วงแรก", ui::W / 2, bottom + (kTall ? 4 : 1), ui::W - 2 * kPad, fBody(),
                       ui::WARN, textdatum_t::bottom_center);
    }
    const int bw = (ui::W - 2 * kPad - kGap) / 2;
    if (_delAsk) {  // asks first: a deleted meeting is gone for good
        const int ah = kTall ? 2 * kLh + 24 : 30, ay = barY - ah - (kTall ? 12 : 2);
        c.fillSmoothRoundRect(kPad, ay, ui::W - 2 * kPad, ah, S(8), ui::PANEL);
        gUi.drawFitted(c, fit("ลบบันทึกนี้? กู้คืนไม่ได้", "ลบ? กู้คืนไม่ได้"), ui::W / 2, ay + ah / 2, ui::W - 2 * kPad - S(12),
                       fBody(), ui::WARN, textdatum_t::middle_center);
        button(c, kPad, barY, bw, kBtnH, "ยกเลิก", ui::PANEL_HI, kMeetDelNo);
        button(c, kPad + bw + kGap, barY, bw, kBtnH, "ลบเลย", kStopCol, kMeetDelYes, ui::TEXT, 7);
    } else {
        button(c, kPad, barY, bw, kBtnH, fit("สรุปให้ฟัง", "สรุป"), ui::PANEL_HI, kMeetSumOne);
        if (_view.recording) button(c, kPad + bw + kGap, barY, bw, kBtnH, "กำลังจด", ui::PANEL, 0, ui::DIM);
        else button(c, kPad + bw + kGap, barY, bw, kBtnH, "ลบ", kStopCol, kMeetDel, ui::TEXT, 7);
    }
    gUi.drawTitle(c, _view.when, true);
}

// ============================================================ drawing helpers

bool LangScreen::button(LGFX_Sprite& c, int x, int y, int w, int h, const char* label, uint16_t bg, uint8_t id,
                        uint16_t fg, uint8_t icon) {
    const bool down = id && _pressed == id;
    const int r = kTall ? 18 : 12;
    c.fillSmoothRoundRect(x, y, w, h, h / 2 < r ? h / 2 : r, down ? ui::PANEL_HI : bg);
    c.setFont(fButton());
    const int iw = icon ? S(22) : 0;  // the icon left of the words, the two centred together
    int tw = c.textWidth(label);
    if (tw > w - 12 - iw) tw = w - 12 - iw;
    const int left = x + (w - tw - iw) / 2, cy = y + h / 2;
    const int ix = left + S(8);
    switch (icon) {
        case 1:  // play
            c.fillTriangle(ix - S(5), cy - S(7), ix - S(5), cy + S(7), ix + S(7), cy, fg);
            break;
        case 2:  // stop
            c.fillRect(ix - S(6), cy - S(6), S(12), S(12), fg);
            break;
        case 3:  // swap: two arrows
            c.drawWideLine(ix - S(7), cy - S(4), ix + S(6), cy - S(4), 1.6f * kS, fg);
            c.fillTriangle(ix + S(8), cy - S(4), ix + S(3), cy - S(8), ix + S(3), cy, fg);
            c.drawWideLine(ix - S(6), cy + S(4), ix + S(7), cy + S(4), 1.6f * kS, fg);
            c.fillTriangle(ix - S(8), cy + S(4), ix - S(3), cy, ix - S(3), cy + S(8), fg);
            break;
        case 4:  // record
            c.fillSmoothCircle(ix, cy, S(6), ui::ERR);
            break;
        case 5:  // next
            c.fillTriangle(ix - S(7), cy - S(6), ix - S(7), cy + S(6), ix + S(2), cy, fg);
            c.fillRect(ix + S(3), cy - S(6), S(3), S(12), fg);
            break;
        case 6:  // mic
            c.fillSmoothRoundRect(ix - S(3), cy - S(8), S(7), S(11), S(3), fg);
            c.drawArc(ix, cy - S(1), S(7), S(6), 0, 180, fg);
            c.drawFastVLine(ix, cy + S(6), S(3), fg);
            break;
        case 7:  // T241: a bin (delete)
            c.fillRect(ix - S(7), cy - S(6), S(14), S(2), fg);  // the lid
            c.fillRect(ix - S(2), cy - S(8), S(4), S(2), fg);   // its handle
            c.fillRoundRect(ix - S(5), cy - S(3), S(10), S(11), S(2), fg);
            c.fillRect(ix - S(2), cy - S(1), S(1) > 0 ? S(1) : 1, S(7), bg);  // two slits
            c.fillRect(ix + S(1), cy - S(1), S(1) > 0 ? S(1) : 1, S(7), bg);
            break;
        default:
            break;
    }
    gUi.drawFitted(c, label, left + iw, cy, tw + 1, fButton(), fg, textdatum_t::middle_left);
    if (id) addHit(x, y, w, h, id);
    return down;
}

void LangScreen::chip(LGFX_Sprite& c, int x, int y, int w, int h, const char* label, uint8_t id) {
    const bool down = _pressed == id;
    c.fillSmoothRoundRect(x, y, w, h, S(10), down ? ui::PANEL_HI : kBox);
    c.drawRoundRect(x, y, w, h, S(10), ui::ACCENT);
    if (kTall) c.drawRoundRect(x + 1, y + 1, w - 2, h - 2, S(10) - 1, ui::ACCENT);
    gUi.drawFitted(c, label, x + w / 2 - S(6), y + h / 2, w - S(30), fBig(), ui::TEXT, textdatum_t::middle_center);
    // a small "v": tap to change
    const int ax = x + w - S(16), ay = y + h / 2 - S(2);
    c.fillTriangle(ax - S(5), ay - S(2), ax + S(5), ay - S(2), ax, ay + S(4), ui::ACCENT);
    addHit(x, y, w, h, id);
}

// the last `lines` lines of `text` wrapped to w (or `empty` dimmed when there is nothing)
void LangScreen::wrapped(LGFX_Sprite& c, const char* text, int x, int y, int w, int lines, const lgfx::IFont* font,
                         int lineH, uint16_t color, const char* empty, bool fromEnd) {
    c.setFont(font);
    c.setTextDatum(textdatum_t::top_left);
    if (!text || !*text) {
        if (empty) {
            c.setTextColor(ui::DIM);
            gUi.drawFitted(c, empty, x, y + lineH / 2, w, font, ui::DIM, textdatum_t::middle_left);
        }
        return;
    }
    const size_t len = strlen(text);
    std::vector<textwrap::Line> ls = textwrap::wrap(text, len, w, [&](uint32_t cp) -> int {
        if (cp > 0xFFFF) return 10;
        lgfx::FontMetrics m;
        font->updateFontMetric(&m, (uint16_t)cp);
        return m.x_advance;
    });
    const size_t first = fromEnd && ls.size() > (size_t)lines ? ls.size() - lines : 0;  // (else: the first lines)
    const size_t last = first + lines < ls.size() ? first + lines : ls.size();
    char line[256];
    c.setTextColor(color);
    for (size_t i = first; i < last; i++) {
        const size_t n = ls[i].len < sizeof(line) - 1 ? ls[i].len : sizeof(line) - 1;
        memcpy(line, text + ls[i].start, n);
        line[n] = '\0';
        c.drawString(line, x, y + (int)(i - first) * lineH);
    }
}

// the interpreter's "who is talking now" (a pulsing dot + words)
void LangScreen::drawStatusLine(LGFX_Sprite& c, int y) {
    const char* text = "";
    uint16_t col = ui::DIM;
    char buf[96];
    if (_st.pending) {
        text = "กำลังเริ่ม... (รอผู้ช่วยพูดจบก่อน)";
        col = ui::WARN;
    } else {
        switch (_st.voice) {
            case UiLiveState::Connecting:
                text = "กำลังเชื่อมต่อ...";
                col = ui::WARN;
                break;
            case UiLiveState::Listening:
                snprintf(buf, sizeof(buf), "พูดได้เลย (ภาษา%s)", livelang::label(_st.from));
                text = buf;
                col = ui::OK;
                break;
            case UiLiveState::UserTalking:
                text = "กำลังฟัง...";
                col = ui::USER;
                break;
            case UiLiveState::Waiting:
                text = "พูดจบแล้วจะพูดคำแปล";
                col = ui::USER;
                break;
            case UiLiveState::Speaking:
                text = "กำลังพูดคำแปล (ไมค์พักชั่วคราว)";
                col = ui::ACCENT;
                break;
        }
    }
    const float k = 0.6f + 0.4f * sinf(_pulse);
    c.fillSmoothCircle(kPad + S(4), y, (int)((4 + 2 * k) * kS), col);
    gUi.drawFitted(c, text, kPad + S(16), y, ui::W - kPad - S(22), fBody(), col, textdatum_t::middle_left);
}

// three bars under the title: which mode page this is - the lit one moves with the finger
void LangScreen::drawTabs(LGFX_Sprite& c) {
    const int i = indexOf(_page);
    if (i == kNone || (i < 0 && _slide >= 0)) return;  // (the tiles page has none: only while ล่าม slides in)
    float pos = i - _slide / ui::W;
    if (pos < 0) pos = 0;
    if (pos > 2) pos = 2;
    const int h = kTall ? 6 : 3, gap = S(6), y = ui::kTitleH + 1;
    const int total = ui::W / 2, x0 = (ui::W - total) / 2, w = (total - 2 * gap) / 3;
    for (int k = 0; k < 3; k++) c.fillRoundRect(x0 + k * (w + gap), y, w, h, h / 2, ui::LINE);
    c.fillRoundRect(x0 + (int)(pos * (w + gap) + 0.5f), y, w, h, h / 2, kTileCol[(int)(pos + 0.5f)]);
    // ‹ › at the edges where a swipe leads somewhere
    if (_slide == 0) {
        const int my = (ui::kTitleH + ui::H) / 2, a = S(4), b = S(9);
        if (inRow(i - 1)) c.fillTriangle(1 + a, my - b, 1 + a, my + b, 1, my, ui::LINE);
        if (inRow(i + 1)) c.fillTriangle(ui::W - 2 - a, my - b, ui::W - 2 - a, my + b, ui::W - 2, my, ui::LINE);
    }
}

// ============================================================ pages

bool LangScreen::ensurePeer() {
    if (_peer) return true;
    if (_peerFailed) return false;
    LGFX_Sprite* s = new LGFX_Sprite();
    s->setColorDepth(16);
    s->setPsram(true);
    if (!s->createSprite(ui::W, ui::H)) {  // no room: the page slides over black instead
        delete s;
        _peerFailed = true;
        return false;
    }
    _peer = s;
    return true;
}

void LangScreen::drawPage(LGFX_Sprite& c, Page p) {
    c.fillScreen(ui::BG);
    _hitCount = 0;
    switch (p) {
        case Page::Home: drawHome(c); break;
        case Page::Interpreter: drawInterpreter(c); break;
        case Page::Lesson: drawLesson(c); break;
        case Page::Meeting: drawMeeting(c); break;
        case Page::Picker: drawPicker(c); break;
        case Page::MeetList: drawMeetList(c); break;  // T241
        case Page::MeetView: drawMeetView(c); break;
    }
}

void LangScreen::draw(LGFX_Sprite& c) {
    drawPage(c, _page);
    if (indexOf(_page) >= 0) _lastMode = _page;
    const int off = (int)_slide;
    if (off != 0) {  // mid-swipe: this page moved aside, the one beside it fills the gap
        c.scroll(off, 0);
        const int j = indexOf(_page) + (off < 0 ? 1 : -1);
        if (indexOf(_page) != kNone && inRow(j) && ensurePeer()) {
            drawPage(*_peer, pageAt(j));
            _peer->pushSprite(&c, off < 0 ? off + ui::W : off - ui::W, 0);
        }
        _hitCount = 0;  // nothing to tap while the pages move
    }
    if (_page != Page::Picker && _page != Page::MeetList && _page != Page::MeetView) drawTabs(c);
    drawNote(c);  // T241
}

void LangScreen::drawTile(LGFX_Sprite& c, int x, int y, int w, int h, int kind, const char* name, bool on, uint8_t id) {
    const bool down = _pressed == id;
    const uint16_t col = kTileCol[kind];
    c.fillSmoothRoundRect(x, y, w, h, 14, down ? 0x1926 : kBox);
    c.drawRoundRect(x, y, w, h, 14, on ? ui::OK : (down ? col : kBoxLine));
    const int cx = x + w / 2, cy = y + (kWide ? 44 : 34), r = kWide ? 27 : 22;
    c.fillSmoothCircle(cx, cy, r, col);
    const uint16_t ink = ui::TEXT;
    if (kind == 0) {  // two speech bubbles
        c.fillSmoothRoundRect(cx - 15, cy - 12, 20, 14, 4, ink);
        c.fillTriangle(cx - 11, cy + 1, cx - 5, cy + 1, cx - 12, cy + 7, ink);
        c.fillSmoothRoundRect(cx - 3, cy - 3, 19, 14, 4, 0xC63F);
        c.fillTriangle(cx + 12, cy + 10, cx + 6, cy + 10, cx + 13, cy + 15, 0xC63F);
    } else if (kind == 1) {  // an open book
        c.fillTriangle(cx - 16, cy - 9, cx - 1, cy - 6, cx - 16, cy + 10, ink);
        c.fillTriangle(cx - 1, cy - 6, cx - 1, cy + 12, cx - 16, cy + 10, ink);
        c.fillTriangle(cx + 16, cy - 9, cx + 1, cy - 6, cx + 16, cy + 10, ink);
        c.fillTriangle(cx + 1, cy - 6, cx + 1, cy + 12, cx + 16, cy + 10, ink);
    } else {  // a notepad
        c.fillSmoothRoundRect(cx - 11, cy - 14, 22, 28, 3, ink);
        for (int i = 0; i < 4; i++) c.drawFastHLine(cx - 7, cy - 7 + i * 6, 14, col);
    }
    gUi.drawFitted(c, name, cx, y + h - (kWide ? 48 : 40), w - 8, fBody(), ui::TEXT, textdatum_t::middle_center);
    if (on) {
        gUi.drawFitted(c, "• ทำงานอยู่", cx, y + h - (kWide ? 20 : 16), w - 8, fBody(), ui::OK,
                       textdatum_t::middle_center);
    }
    addHit(x, y, w, h, id);
}

void LangScreen::drawHome(LGFX_Sprite& c) {  // (the 320x240 panels only)
    const int gap = 8;
    const int w = (ui::W - 2 * gap - 20) / 3;
    const int y = ui::kTitleH + 8, h = 150;
    int x = 10;
    drawTile(c, x, y, w, h, 0, "แปลภาษา", _st.mode == UiLiveState::Interpreter, kTileInterp);  // T258
    x += w + gap;
    drawTile(c, x, y, w, h, 1, "สอนภาษา", _st.mode == UiLiveState::Drill || _st.lessonLang[0], kTileLesson);
    x += w + gap;
    drawTile(c, x, y, w, h, 2, "จดประชุม", _st.mode == UiLiveState::Meeting, kTileMeet);
    const char* hint = "แตะเพื่อเริ่ม ปัดซ้าย-ขวาก็ได้ หรือสั่งด้วยเสียง";
    char buf[96];
    if (_st.pending) hint = "กำลังเริ่มโหมด...";
    else if (_st.lessonLang[0] && _st.mode == UiLiveState::None) {
        snprintf(buf, sizeof(buf), "กำลังเรียนภาษา%s • %u นาที", livelang::label(_st.lessonLang),
                 (unsigned)_st.lessonMinutes);
        hint = buf;
    }
    gUi.drawFitted(c, hint, ui::W / 2, y + h + (ui::H - y - h) / 2, ui::W - 16, fBody(), ui::DIM,
                   textdatum_t::middle_center);
    gUi.drawTitle(c, "โหมดภาษา", true);
}

void LangScreen::drawInterpreter(LGFX_Sprite& c) {
    char title[96];
    const bool on = _st.mode == UiLiveState::Interpreter && !_st.pending;
    const int bw = (ui::W - 2 * kPad - kGap) / 2;
    if (!on) {  // ---- setup: the two languages and start
        const int cw = kTall ? 194 : (kWide ? 124 : 96), ch = kTall ? 120 : 48, y = ui::kTitleH + (kTall ? 150 : 34);
        const int lx = kTall ? 18 : (kWide ? 14 : 6), rx = ui::W - cw - lx;
        const int ly = y - (kTall ? 36 : 16);
        gUi.drawFitted(c, "ภาษาของคุณ", lx + cw / 2, ly, cw, fBody(), ui::DIM, textdatum_t::middle_center);
        gUi.drawFitted(c, "ภาษาอีกฝ่าย", rx + cw / 2, ly, cw, fBody(), ui::DIM, textdatum_t::middle_center);
        chip(c, lx, y, cw, ch, livelang::label(_mine), kMine);
        chip(c, rx, y, cw, ch, livelang::label(_other), kOther);
        // ⇄ between them
        const int sx = ui::W / 2, sy = y + ch / 2;
        c.fillSmoothCircle(sx, sy, S(17), _pressed == kSwapSetup ? ui::PANEL_HI : ui::PANEL);
        c.drawWideLine(sx - S(8), sy - S(4), sx + S(8), sy - S(4), 2.0f * kS, ui::ACCENT);
        c.fillTriangle(sx + S(9), sy - S(4), sx + S(3), sy - S(9), sx + S(3), sy + S(1), ui::ACCENT);
        c.drawWideLine(sx - S(8), sy + S(5), sx + S(8), sy + S(5), 2.0f * kS, ui::ACCENT);
        c.fillTriangle(sx - S(9), sy + S(5), sx - S(3), sy, sx - S(3), sy + S(10), ui::ACCENT);
        addHit(sx - S(22), sy - S(22), S(44), S(44), kSwapSetup);
        wrapped(c,
                keyHints ? "กด BOOT = กลับหน้าหลัก • สั่งด้วยเสียง เช่น \"แปลเป็นภาษาญี่ปุ่น\""  // T247
                         : fit("พูดจบแล้วเครื่องจะพูดคำแปล • หยุด: กดปุ่ม พูดว่า \"หยุดแปล\" หรือเรียกชื่อผู้ช่วย",
                               "พูดจบแล้วเครื่องพูดคำแปล หยุด: กดปุ่ม หรือพูดว่า \"หยุดแปล\""),
                kPad, y + ch + (kTall ? 70 : 8), ui::W - 2 * kPad, kTall ? 4 : 2, fBody(), kTall ? kLh : 24, ui::DIM,
                nullptr, false);
        if (_st.pending && _st.mode == UiLiveState::Interpreter) {
            button(c, kPad, kBtnY, bw, kBtnH, "กำลังเริ่ม...", ui::PANEL, 0, ui::WARN);
            button(c, kPad + bw + kGap, kBtnY, bw, kBtnH, "ยกเลิก", ui::PANEL_HI, kStop, ui::TEXT, 2);
        } else if (_st.mode != UiLiveState::None) {
            button(c, kPad, kBtnY, ui::W - 2 * kPad, kBtnH, "มีโหมดอื่นทำงานอยู่", ui::PANEL, 0, ui::DIM);
        } else {
            button(c, kPad, kBtnY, ui::W - 2 * kPad, kBtnH, "เริ่มแปล", kGo, kStartInterp, ui::TEXT, 1);
        }
        gUi.drawTitle(c, "แปลภาษา", true);
        return;
    }
    // ---- on: the captions of both sides, who talks, swap / stop
    const int boxX = kTall ? 14 : 6, boxW = ui::W - 2 * boxX, inX = boxX + S(8), inW = boxW - S(16);
    const int hY = ui::kTitleH + (kTall ? 16 : 4), hH = kTall ? 4 * kLh + 24 : 58;
    c.fillSmoothRoundRect(boxX, hY, boxW, hH, S(8), kBox);
    wrapped(c, _st.heard, inX, hY + (kTall ? 12 : 3), inW, kTall ? 4 : 2, fBody(), kLh, ui::USER, "...");
    const int sY = hY + hH + (kTall ? 14 : 2), sH = kTall ? 5 * kLhBig + 24 : 66;
    c.fillSmoothRoundRect(boxX, sY, boxW, sH, S(8), kBox);
    wrapped(c, _st.said, inX, sY + (kTall ? 12 : 3), inW, kTall ? 5 : 2, fBig(), kLhBig, ui::TEXT, "คำแปลจะขึ้นตรงนี้");
    drawStatusLine(c, kTall ? sY + sH + 42 : ui::kTitleH + 143);
    // T247: no touch - the BOOT key does them (one press = swap, two = stop)
    button(c, kPad, kBtnY, bw, kBtnH, keyHints ? "กด1 สลับ" : "สลับทิศ", ui::PANEL_HI, kSwap, ui::TEXT, 3);
#if defined(BOARD_ZHENGCHEN)  // T259: BOOT held stops it there
    button(c, kPad + bw + kGap, kBtnY, bw, kBtnH, keyHints ? "ค้าง หยุด" : "หยุดแปล", kStopCol, kStop, ui::TEXT, 2);
#else
    button(c, kPad + bw + kGap, kBtnY, bw, kBtnH, keyHints ? "กด2 หยุด" : "หยุดแปล", kStopCol, kStop, ui::TEXT, 2);
#endif
    // (the P4's fonts have no "→": a box showed)
    snprintf(title, sizeof(title), kTall ? "%s > %s" : "%s → %s", livelang::label(_st.from),
             livelang::label(_st.target));
    gUi.drawTitle(c, title, true);
    char t[12];
    mmss(t, sizeof(t), _st.seconds);
    gUi.drawFitted(c, t, ui::W - S(8), ui::kTitleH / 2, S(60), fBody(), ui::DIM, textdatum_t::middle_right);
}

void LangScreen::drawLesson(LGFX_Sprite& c) {
    const int bw = (ui::W - 2 * kPad - kGap) / 2;
    if (_st.mode == UiLiveState::Drill && !_st.pending) {  // the pronunciation drill (a mode of its own)
        const int bx = kTall ? 14 : 6, by = ui::kTitleH + (kTall ? 16 : 4), bh = kTall ? 540 : 120;
        c.fillSmoothRoundRect(bx, by, ui::W - 2 * bx, bh, S(8), kBox);
        wrapped(c, "พูดประโยคบนการ์ดตามให้ชัดๆ — ผลจะขึ้นบนการ์ดหลังพูดจบ", bx + S(8), by + S(6),
                ui::W - 2 * bx - S(16), kTall ? 3 : 2, fBody(), kLh, ui::DIM, nullptr, false);
        wrapped(c, _st.heard, bx + S(8), by + (kTall ? 4 * kLh : 60), ui::W - 2 * bx - S(16), kTall ? 5 : 2,
                kTall ? fBig() : fBody(), kTall ? kLhBig : kLh, ui::USER, nullptr);
        button(c, kPad, kBtnY, bw, kBtnH, fit("ประโยคถัดไป", "ถัดไป"), ui::PANEL_HI, kSwap, ui::TEXT, 5);
        button(c, kPad + bw + kGap, kBtnY, bw, kBtnH, "จบการฝึก", kStopCol, kStop, ui::TEXT, 2);
        gUi.drawTitle(c, "ฝึกออกเสียง", true);
        return;
    }
    const int cw = kTall ? 280 : (kWide ? 170 : 150), ch = kTall ? 92 : 44, y = ui::kTitleH + (kTall ? 74 : 30);
    gUi.drawFitted(c, "ภาษาที่เรียน", kPad + 2, y - (kTall ? 28 : 14), S(140), fBody(), ui::DIM, textdatum_t::middle_left);
    chip(c, kPad, y, cw, ch, livelang::label(_lessonLang), kLessonLang);
    char info[96] = "";
    if (_st.lessonLang[0]) {
        snprintf(info, sizeof(info), "กำลังเรียน %u นาที", (unsigned)_st.lessonMinutes);
        gUi.drawFitted(c, info, ui::W - kPad, y + ch / 2, ui::W - cw - kPad - S(18), fBody(), ui::OK,
                       textdatum_t::middle_right);
    }
    // 2 x 2 actions (the assistant teaches: each is a request to it)
    const int bh = kTall ? 130 : 42, y1 = y + ch + (kTall ? 44 : 14), y2 = y1 + bh + (kTall ? 20 : 8);
    const bool on = _st.lessonLang[0] != 0;
    button(c, kPad, y1, bw, bh, on ? "เรียนต่อ" : fit("เริ่มบทเรียน", "เริ่มเรียน"), kGo, kLessonStart, ui::TEXT,
           kNarrow ? 0 : 1);
    button(c, kPad + bw + kGap, y1, bw, bh, fit("ฝึกออกเสียง", "ฝึกพูด"), ui::PANEL_HI, kLessonDrill, ui::TEXT,
           kNarrow ? 0 : 6);
    // (no lesson on: the review takes the whole row)
    button(c, kPad, y2, on ? bw : ui::W - 2 * kPad, bh, on ? fit("ทบทวนคำศัพท์", "ทบทวน") : "ทบทวนคำศัพท์", ui::PANEL_HI,
           kLessonReview);
    if (on) button(c, kPad + bw + kGap, y2, bw, bh, "จบบทเรียน", kStopCol, kLessonEnd, ui::TEXT, kNarrow ? 0 : 2);
    if (kTall) {  // the room below: how a lesson goes
        wrapped(c, "ผู้ช่วยเป็นครู: แตะปุ่มแล้วคุยต่อบนหน้าหลัก ฝึกออกเสียงจะมีการ์ดประโยคให้พูดตาม และให้คะแนนทุกประโยค",
                kPad, y2 + bh + 48, ui::W - 2 * kPad, 4, fBody(), kLh, ui::DIM, nullptr, false);
    }
    gUi.drawTitle(c, "สอนภาษา", true);
}

void LangScreen::drawMeeting(LGFX_Sprite& c) {
    const bool on = _st.mode == UiLiveState::Meeting && !_st.pending;
    const int bw = (ui::W - 2 * kPad - kGap) / 2;
    if (!on) {
        wrapped(c,
                fit("จดทุกคำที่ได้ยินเก็บลงเครื่อง (การ์ด SD) ข้อความขึ้นบนจอระหว่างประชุม จบแล้วให้ผู้ช่วยสรุปได้",
                    "จดทุกคำที่ได้ยินลงการ์ด SD จบแล้วให้ผู้ช่วยสรุปได้"),
                kPad, ui::kTitleH + (kTall ? 70 : 8), ui::W - 2 * kPad, kTall ? 4 : 3, fBody(), kLh,
                ui::DIM, nullptr, false);
        const int sy = ui::kTitleH + (kTall ? 300 : 92), sh = kTall ? 120 : 44;
        if (_st.pending && _st.mode == UiLiveState::Meeting) {
            button(c, kPad, sy, ui::W - 2 * kPad, sh, "กำลังเริ่ม...", ui::PANEL, 0, ui::WARN);
        } else if (_st.mode != UiLiveState::None) {
            button(c, kPad, sy, ui::W - 2 * kPad, sh, "มีโหมดอื่นทำงานอยู่", ui::PANEL, 0, ui::DIM);
        } else {
            button(c, kPad, sy, ui::W - 2 * kPad, sh, "เริ่มจดบันทึก", kGo, kMeetStart, ui::TEXT, 4);
        }
        const int ly = kTall ? kBtnY : ui::H - 50, lh = kTall ? kBtnH : 42;
        button(c, kPad, ly, bw, lh, "สรุปครั้งล่าสุด", ui::PANEL_HI, kMeetSummary);
        button(c, kPad + bw + kGap, ly, bw, lh, fit("รายการประชุม", "รายการ"), ui::PANEL_HI, kMeetList);
        gUi.drawTitle(c, "จดบันทึกประชุม", true);
        return;
    }
    const int bx = kTall ? 14 : 6, by = ui::kTitleH + (kTall ? 16 : 4), bh = kTall ? 10 * kLh + 24 : 124;
    c.fillSmoothRoundRect(bx, by, ui::W - 2 * bx, bh, S(8), kBox);
    wrapped(c, _st.heard, bx + S(8), by + (kTall ? 12 : 4), ui::W - 2 * bx - S(16), kTall ? 10 : 4, fBody(), kLh,
            ui::TEXT, "เริ่มพูดได้เลย...");
    char line[96];
    snprintf(line, sizeof(line), "จดแล้ว %lu ตัวอักษร", (unsigned long)_st.chars);
    const float k = 0.6f + 0.4f * sinf(_pulse);
    const int ry = kTall ? by + bh + 42 : ui::kTitleH + 143;
    c.fillSmoothCircle(kPad + S(4), ry, (int)((4 + 2 * k) * kS), ui::ERR);  // "recording"
    gUi.drawFitted(c, line, kPad + S(16), ry, ui::W - kPad - S(22), fBody(), ui::DIM, textdatum_t::middle_left);
    button(c, kPad, kBtnY, ui::W - 2 * kPad, kBtnH, "หยุดจด", kStopCol, kStop, ui::TEXT, 2);
    gUi.drawTitle(c, "กำลังจดบันทึก", true);
    char t[12];
    mmss(t, sizeof(t), _st.seconds);
    gUi.drawFitted(c, t, ui::W - S(8), ui::kTitleH / 2, S(60), fBody(), ui::ERR, textdatum_t::middle_right);
}

void LangScreen::drawPicker(LGFX_Sprite& c) {
    size_t n;
    const livelang::Lang* t = livelang::table(n);
    const char* cur = _pickSlot == 0 ? _mine : _pickSlot == 1 ? _other : _lessonLang;
    // big cells (the user hit the row under the one tapped with 31 px rows), ◀ ▶ or a swipe between the pages
    const int cols = kPickCols, rows = kPickRows, per = cols * rows;
    const int pages = (int)((n + per - 1) / per);
    if (_pickPage >= pages) _pickPage = pages - 1;
    const int cw = (ui::W - 2 * S(4)) / cols, chh = kTall ? 92 : 56, y0 = ui::kTitleH + (kTall ? 12 : 6);
    for (int k = 0; k < per; k++) {
        const size_t i = (size_t)(_pickPage * per + k);
        if (i >= n) break;
        const int x = S(4) + (k % cols) * cw, y = y0 + (k / cols) * chh;
        const bool sel = !strcmp(cur, t[i].code);
        const uint8_t id = (uint8_t)(kPick0 + i);
        c.fillSmoothRoundRect(x + S(3), y + S(3), cw - S(6), chh - S(6), S(10),
                              _pressed == id ? ui::PANEL_HI : (sel ? 0x0A32 : kBox));
        if (sel) c.drawRoundRect(x + S(3), y + S(3), cw - S(6), chh - S(6), S(10), ui::ACCENT);
        gUi.drawFitted(c, t[i].th, x + cw / 2, y + chh / 2, cw - S(10), fBody(), sel ? ui::ACCENT : ui::TEXT,
                       textdatum_t::middle_center);
        addHit(x, y, cw, chh, id);
    }
    // the pages: ◀  2 / 3  ▶ (drawn triangles: the fonts have no arrows)
    int ny = y0 + rows * chh + 4, nh = ui::H - ny - 2;
    if (kTall && nh > 96) {
        ny += (nh - 96) / 2;
        nh = 96;
    }
    const int ncy = ny + nh / 2, bw = S(80), m = S(6), a = S(8);
    const bool canPrev = _pickPage > 0, canNext = _pickPage < pages - 1;
    c.fillSmoothRoundRect(m, ny, bw, nh, S(10), _pressed == kPickPrev ? ui::PANEL_HI : (canPrev ? ui::PANEL : ui::BG));
    if (canPrev) c.fillTriangle(m + bw / 2 + a - 1, ncy - a - 1, m + bw / 2 + a - 1, ncy + a + 1, m + bw / 2 - a, ncy, ui::ACCENT);
    c.fillSmoothRoundRect(ui::W - m - bw, ny, bw, nh, S(10),
                          _pressed == kPickNext ? ui::PANEL_HI : (canNext ? ui::PANEL : ui::BG));
    if (canNext) {
        const int nx = ui::W - m - bw / 2;
        c.fillTriangle(nx - a + 1, ncy - a - 1, nx - a + 1, ncy + a + 1, nx + a, ncy, ui::ACCENT);
    }
    char pg[16];
    snprintf(pg, sizeof(pg), "%d / %d", _pickPage + 1, pages);
    gUi.drawFitted(c, pg, ui::W / 2, ncy, ui::W - 2 * bw - S(24), fBody(), ui::DIM, textdatum_t::middle_center);
    if (canPrev) addHit(0, ny - 2, bw + S(12), nh + 4, kPickPrev);
    if (canNext) addHit(ui::W - bw - S(12), ny - 2, bw + S(12), nh + 4, kPickNext);
    gUi.drawTitle(c, _pickSlot == 0 ? "ภาษาของคุณ" : _pickSlot == 1 ? "ภาษาอีกฝ่าย" : "ภาษาที่เรียน", true);
}
