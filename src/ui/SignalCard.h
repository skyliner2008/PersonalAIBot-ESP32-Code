/**
 * @file SignalCard.h
 * @brief T190: the pop-up card of a market_anticipation NOTIFY - the order, the confidence, entry / TP / SL and a
 *        one-line reason, nothing about the factors behind it.
 * @see wiki/11-Data-Tools-and-Cards.md
 *
 * The web task fills a SignalCardData (UiTypes.h) and calls show(); the UI task pushes the card over whatever is up
 * (not the keyboard). Untouched it closes itself after a minute; a tap on it keeps it up until its ✕ is tapped
 * (or BOOT, which goes back on every screen).
 */

#pragma once

#include "UiManager.h"

class SignalCardScreen : public Screen {
public:
    static constexpr uint32_t kHoldMs = 60000;  // the user: closes itself after one minute when nobody touches it

    void begin();

    // ---- any task ----
    void show(const SignalCardData& d);
    bool hasPending() const { return _pending; }

    // ---- UI task ----
    void activate();  // take the pending card (a newer signal replaces the one up, its minute starts again)
    bool expired(uint32_t now) const { return !_pinned && _closeAt && (int32_t)(now - _closeAt) > 0; }
    bool pinned() const { return _pinned; }

    void onTouch(const TouchEvent& e) override;
    void draw(LGFX_Sprite& c) override;

private:
    SemaphoreHandle_t _lock = nullptr;
    SignalCardData _next;
    SignalCardData _cur;
    volatile bool _pending = false;
    bool _pinned = false;
    uint32_t _shownAt = 0, _closeAt = 0;

    static bool hitClose(int16_t x, int16_t y);
    void drawBox(LGFX_Sprite& c, int x, int y, int w, int h, const char* label, const char* value, float pct, uint16_t col);
};

extern SignalCardScreen& gSignalCard;  // the object lives in PSRAM (like gCard)
