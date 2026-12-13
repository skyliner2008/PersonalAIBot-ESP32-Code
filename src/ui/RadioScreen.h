/**
 * @file RadioScreen.h
 * @brief Touch radio + MP3 player: now-playing panel (tap = talk to the assistant), stations / songs, volume
 * @see wiki/12-Internet-Radio.md
 *
 *   ┌ ‹ [วิทยุ|MP3]                    12:30   ⏹ ┐  header: back / source (T122) / stop or play
 *   │ ▮▮▮  COOL Fahrenheit 93 | song name        │  now playing — TAP = talk to the AI (like the face)
 *   │      Song - Artist | artist · เพลง 3/42      │
 *   │      แตะตรงนี้เพื่อคุยกับ AI                 │
 *   │ [ลูกทุ่ง 90] [มิติข่าว] [Smooth] [94 ...] → │  station / song chips (drag sideways, tap to play)
 *   └ [⏮]   [ − ]    70%    [ + ]   [⏭]         ┘  previous / volume / next
 *
 * T231: the 240x240 panel (LCD_SQUARE_PANEL) draws a smartwatch player instead (RadioWatch.cpp):
 *
 *   ┌ ‹            12:30             ⏻ ┐  back · time · radio off
 *   │ ☰       [ วิทยุ | MP3 ]        🎤 │  the list page · source · talk to the AI
 *   │        ลูกทุ่ง รักไทย 90            │  name + artist / status - tap = the AI (like the face)
 *   │          ศิลปิน · เพลง 3/42          │
 *   │   (⏮)      ((  ▶  ))      (⏭)    │  play / pause inside a ring: the song's progress, or the radio's level
 *   │           🔊  70 %                 │
 *   └ (−)  ━━━━━━━━━━━━━━━━━━━━━━━━  (+) ┘  volume: tap or drag along the bar
 *
 *   Swipe up (or ☰) = the list page: one row per station / song, drag to scroll, tap to play; ‹ or a swipe right = back.
 */

#pragma once

#include "UiManager.h"

class AudioManager;

class RadioScreen : public Screen {
public:
    void begin(AudioManager* audio);

    void onEnter() override;
    void onTouch(const TouchEvent& e) override;
    void tick(uint32_t now, float dt) override;
    void draw(LGFX_Sprite& c) override;
    /** "ปิดวิทยุ" by voice (stop_radio): leave this screen too, like the ⏻ button. Any task. */
    void requestClose() { _closeRequested = true; }
    /** T231: the board flicked sideways (IMU): +1 = the next station / song, -1 = the previous one. Any task. */
    void requestStep(int dir) { _stepRequest = (int8_t)(dir > 0 ? 1 : -1); }

private:
    volatile bool _closeRequested = false;
    volatile int8_t _stepRequest = 0;
    AudioManager* _audio = nullptr;
    float _scroll = 0, _velocity = 0;
    int16_t _lastX = 0;
    bool _dragging = false, _fingerDown = false, _inChips = false;
    int _pressed = -1;  // hit id while the finger is down (for the pressed look)
    float _bars[6] = {0};
    uint32_t _now = 0, _nextSettings = 0;
    int _volume = 70;
    int _current = -1;  // station / song playing (index in the list), else the last one
    bool _music = false;  // T122: the MP3 tab (songs on the SD card) instead of the stations

    int count() const;
    void setMusic(bool on);
    int hitTest(int x, int y) const;
    int chipAt(int x) const;
    float maxScroll() const;
    void scrollTo(int index);
    void playIndex(int index);
    // the buttons' actions (both layouts)
    void togglePause();
    void closePlayer();
    void setVolume(int v);
    const char* nowPlaying(char* name, size_t nameCap, char* line2, size_t line2Cap, uint16_t& line2Col) const;

#if defined(LCD_SQUARE_PANEL)
    // T231: the smartwatch layout (RadioWatch.cpp)
    bool _list = false;              // the list page (else the player)
    float _listScroll = 0, _listVel = 0;
    int16_t _lastY = 0;
    int _dragVol = -1;               // the volume shown while a finger drags along the bar (saved on release)
    bool _onVolBar = false, _listDrag = false;
    float _spin = 0, _ring = 0;      // ring animation: rotation, smoothed level
    float _tapGlow = 0;              // the play button's flash after a tap
    float _slide = 0;                // T231: a flick changed the song: the name slides in from that side (+-1 -> 0)
    void watchTouch(const TouchEvent& e);
    void watchTick(float dt);
    void watchDraw(LGFX_Sprite& c);
    void watchDrawList(LGFX_Sprite& c);
    int watchHit(int x, int y) const;
    int listRowAt(int y) const;
    float listMaxScroll() const;
    void listScrollTo(int index);
    void openList(bool on);
#endif
};

extern RadioScreen gRadioUi;
