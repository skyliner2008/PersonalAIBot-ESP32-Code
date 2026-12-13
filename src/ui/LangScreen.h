/**
 * @file LangScreen.h
 * @brief T238: the language modes' own screen - the interpreter, language lessons and meeting notes, each with its
 *        buttons (start, swap, stop) and its captions, so they are not run by voice alone
 * @see wiki/11-Data-Tools-and-Cards.md (live_translate, meeting_notes, language_lesson) · agent/AgentLiveModes.cpp
 *
 *   home      ┌ ‹ โหมดภาษา ─────────────────────────┐  (the 320x240 panels only)
 *             │ [ 💬 ล่าม ] [ 📖 สอนภาษา ] [ 📝 ประชุม ] │  a tile per mode ("● ทำงานอยู่" on the one that is on)
 *             └ the mode that is on, if any ─────────┘
 *   ล่าม      ┌ ‹ ล่าม ไทย → อังกฤษ            02:15 ┐  off: the two languages (tap = pick), ⇄, [▶ เริ่มแปล]
 *             │ what was heard (the speaker)          │  on: the captions of both sides, who is talking now,
 *             │ the translation                       │      [⇄ สลับ] [■ หยุดแปล]
 *             └ [⇄ สลับ]            [■ หยุดแปล]      ┘
 *   สอนภาษา   the language (tap = pick) + start / pronunciation / review / end - asked of the assistant, which
 *             teaches (the drill, a mode of its own, shows its captions + skip / stop here)
 *   ประชุม    off: [● เริ่มจด], summary (asked of the assistant), the list of the saved ones; on: the notes as they
 *             are written (a line per paragraph), the time and characters, [■ หยุดจด]
 *   รายการ    T241: the saved meetings (date, size; drag to scroll) - tap one: its text as written (drag to scroll,
 *             the times in colour), [สรุปให้ฟัง] (asked of the assistant) and [ลบ] (asks first; not the one being written)
 *
 * Swipe left / right (the user, for the Waveshare 1.54 and the P4): ล่าม ⇄ สอนภาษา ⇄ ประชุม - the page follows the
 * finger and the next one slides in beside it; three bars under the title show which mode this is. The 240x240 watch
 * and the 480x800 P4 have no tiles page (‹ leaves the screen); the 320x240 panels keep it left of ล่าม. A swipe on the
 * language picker turns its pages.
 *
 * One source for both trees (src/ and firmware-p4/src/): the layout follows ui::W / ui::H (240x240, 320x240, 480x800).
 *
 * The state comes from the agent (UiHost::uiLiveState, published every 250 ms), the buttons go back to it
 * (uiLiveCommand / uiAsk). Opens by itself over the face when a mode starts by voice (main.cpp) and closes with it.
 */

#pragma once

#include <string>
#include <vector>

#include "../util/TextWrap.h"
#include "UiManager.h"

class LangScreen : public Screen {
public:
    enum class Page : uint8_t { Home, Interpreter, Lesson, Meeting, Picker, MeetList, MeetView };

    void onEnter() override;
    void onTouch(const TouchEvent& e) override;
    void tick(uint32_t now, float dt) override;
    void draw(LGFX_Sprite& c) override;
    /** Open on this page (console `ui open interpreter`, the launcher); Home = whatever is on now. */
    void openAt(Page p) { _openAt = p; }
    /** main.cpp: opened by itself for a mode that started by voice (then it closes when the mode ends). */
    bool autoOpened = false;
    /** T247: no touch panel (a Spotpear 1.54 without one) - the interpreter's buttons name the BOOT presses. */
    bool keyHints = false;

private:
    struct Hit {
        int16_t x, y, w, h;
        uint8_t id;
    };
    static constexpr int kMaxHits = 40;
    Hit _hits[kMaxHits];
    int _hitCount = 0;
    int _pressed = -1;
    Page _page = Page::Home;
    Page _openAt = Page::Home;
    Page _pickBack = Page::Home;      // the page the picker returns to
    Page _lastMode = Page::Interpreter;  // the mode page seen last (opened again there without the tiles page)
    int _pickPage = 0;                // the picker's page
    uint8_t _pickSlot = 0;            // 0 my language, 1 the other side, 2 the lesson's
    char _mine[12] = "th";
    char _other[12] = "en";
    char _lessonLang[12] = "";
    UiLiveState _st;
    UiLiveState::Mode _lastLive = UiLiveState::None;  // a mode that starts brings its page up (once)
    uint32_t _now = 0;
    float _pulse = 0;
    // the swipe: the page's offset (+ = moved right, the previous page shows on the left), where it goes
    float _slide = 0, _slideTo = 0;
    bool _sliding = false;   // animating to _slideTo
    bool _hdrag = false;     // a sideways drag is on
    uint32_t _downAt = 0;
    LGFX_Sprite* _peer = nullptr;  // the page beside, drawn here while the two show (PSRAM, made once)
    bool _peerFailed = false;
    // T241: the saved meetings (read from the card when the list opens) and the one shown as text
    std::vector<UiMeeting> _meets;
    UiMeeting _view;
    std::string _viewText;                  // the file (PSRAM), at most 128 KB of it
    std::vector<textwrap::Line> _viewLines;  // wrapped once, when it opens
    long _viewSize = 0;
    int _scroll = 0, _scrollMax = 0, _scrollAtDown = 0;  // the list / the text, in pixels
    bool _vdrag = false;                     // an up / down drag is on
    bool _delAsk = false;                    // the text page asks "delete?"
    char _msg[96] = "";                      // a short line over the page (deleted, could not...)
    uint32_t _msgUntil = 0;

    void addHit(int x, int y, int w, int h, uint8_t id);
    int hitAt(int x, int y) const;
    void act(uint8_t id);
    void ask(const char* what);
    void startPicker(uint8_t slot);
    void endSwipe(int dx, int dy);
    bool ensurePeer();
    void drawPage(LGFX_Sprite& c, Page p);
    void drawTabs(LGFX_Sprite& c);
    bool button(LGFX_Sprite& c, int x, int y, int w, int h, const char* label, uint16_t bg, uint8_t id,
                uint16_t fg = ui::TEXT, uint8_t icon = 0);
    void chip(LGFX_Sprite& c, int x, int y, int w, int h, const char* label, uint8_t id);
    void wrapped(LGFX_Sprite& c, const char* text, int x, int y, int w, int lines, const lgfx::IFont* font, int lineH,
                 uint16_t color, const char* empty, bool fromEnd = true);  // fromEnd: the last lines (captions)
    void drawHome(LGFX_Sprite& c);
    void drawInterpreter(LGFX_Sprite& c);
    void drawLesson(LGFX_Sprite& c);
    void drawMeeting(LGFX_Sprite& c);
    void drawPicker(LGFX_Sprite& c);
    void openMeetings();                 // T241
    void openMeeting(size_t i);
    void closeMeeting();
    void note(const char* text);
    void drawMeetList(LGFX_Sprite& c);
    void drawMeetView(LGFX_Sprite& c);
    void drawNote(LGFX_Sprite& c);
    void drawTile(LGFX_Sprite& c, int x, int y, int w, int h, int kind, const char* name, bool on, uint8_t id);
    void drawStatusLine(LGFX_Sprite& c, int y);
};

extern LangScreen gLangUi;
