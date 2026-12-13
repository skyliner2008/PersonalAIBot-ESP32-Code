/**
 * @file UiManager.h
 * @brief Screen stack, touch gestures, fonts and drawing helpers for the 320x240 landscape UI
 * @see wiki/06-Avatar-and-Thai-UI.md
 *
 * Runs entirely in the UI task: poll touch -> gestures -> top screen -> render
 * into a PSRAM sprite -> push to the LCD.
 */

#pragma once

#include <LovyanGFX.hpp>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <functional>

#include "MultiFont.h"
#include "UiTypes.h"
#include "pins_config.h"

struct TouchEvent {
    enum Type : uint8_t { Down, Move, Up, Tap, LongPress } type;
    int16_t x, y;            // current position
    int16_t startX, startY;  // where the gesture began
    int16_t rawX, rawY;      // controller coordinates (for calibration)
};

/** 2-point-per-axis linear touch calibration (handles swapped / mirrored / offset axes). */
struct TouchCalibration {
    bool valid = false;
    uint8_t xAxis = 1, yAxis = 0;  // which raw axis drives screen X / Y (0 = raw x, 1 = raw y)
    float xScale = 1, xOffset = 0, yScale = 1, yOffset = 0;
    uint8_t rotation = 1;          // rotation the calibration was made in
};

class Screen {
public:
    virtual ~Screen() = default;
    virtual void onEnter() {}
    virtual void onTouch(const TouchEvent& e) { (void)e; }
    virtual void tick(uint32_t now, float dt) { (void)now; (void)dt; }
    virtual void draw(LGFX_Sprite& c) = 0;
};

namespace ui {
#if defined(LCD_SQUARE_PANEL)
constexpr int W = 240;  // T230: the 240x240 panel draws its own size (smartwatch layouts), not the 320x240 UI scaled
constexpr int H = 240;
#else
constexpr int W = 320;
constexpr int H = 240;
#endif
constexpr int kTitleH = 34;

// Palette (RGB565)
constexpr uint16_t BG = 0x0000;
constexpr uint16_t PANEL = 0x18E3;     // dark gray
constexpr uint16_t PANEL_HI = 0x3186;  // pressed / selected
constexpr uint16_t LINE = 0x2945;
constexpr uint16_t TEXT = 0xFFFF;
constexpr uint16_t DIM = 0x9CD3;
constexpr uint16_t ACCENT = 0x2EDF;    // cyan-blue
constexpr uint16_t OK = 0x3DEE;      // comfortable sage/mint green (non-glaring)
constexpr uint16_t WARN = 0xFE60;
constexpr uint16_t ERR = 0xE30C;     // comfortable soft coral red (non-glaring)
constexpr uint16_t USER = 0x9F3F;      // user speech
}  // namespace ui

class UiManager {
public:
    bool begin(LGFX_Device* lcd, uint8_t rotation, UiHost* host);
    void setRotation(uint8_t rotation);
    void setBrightness(uint8_t percent);
    /** Put the LCD panel into SLPIN (backlight 0 + display sleep) or wake it up. Call from the UI task only. */
    void setPanelSleep(bool sleep);
    bool panelSleeping() const { return _panelSleeping; }
    bool toastActive(uint32_t now) const { return _toast[0] && (int32_t)(_toastUntil - now) > 0; }
    /** Panel colour inversion (INVON). The ES3C28P IPS panel needs it for a black background. */
    void setInvert(bool on);
    /** Raw touch correction: bit0 swap X/Y, bit1 mirror X, bit2 mirror Y (panel coordinates). */
    void setTouchTransform(uint8_t t) { _touchTransform = t & 7; }
    void setCalibration(const TouchCalibration& c) { _cal = c; }
    /** T230 (240x240 panel): quarter turns of the picture (0-3, the IMU's auto-rotate; touch follows). */
    void setTurn(uint8_t quarterTurns) { _turn = quarterTurns & 3; }
    uint8_t turn() const { return _turn; }
    /** Global floating pill hint shown over ANY screen (e.g. hardware VOL± / PWR hold on Waveshare 1.54). */
    void setToast(const char* text, uint32_t durationMs = 1500);
    /** T230: true on the native 240x240 square panel (Waveshare 1.54). */
    static constexpr bool kSquarePanel =
#if defined(LCD_SQUARE_PANEL)
        true;
#else
        false;
#endif
    const TouchCalibration& calibration() const { return _cal; }

    // Screen stack
    void push(Screen* s);
    void pop();
    void popToRoot();
    Screen* top() const { return _depth ? _stack[_depth - 1] : nullptr; }
    bool atRoot() const { return _depth <= 1; }

    /** Feed one raw FT6336 sample (portrait panel coordinates). */
    void handleRawTouch(bool down, int16_t rawX, int16_t rawY, uint32_t now);
    /** Console helpers: synthesize gestures in screen coordinates. */
    void injectTap(int16_t x, int16_t y);
    void injectLongPress(int16_t x, int16_t y);
    void injectDrag(int16_t x0, int16_t y0, int16_t x1, int16_t y1);

    /** Tick + draw the top screen and push it to the LCD. */
    void frame(uint32_t now);

    LGFX_Sprite& canvas() { return *_canvas; }
    /** Frame cost (us, averaged / max since the last call) and frames drawn - console "uistat". */
    void frameStats(uint32_t& drawUs, uint32_t& presentUs, uint32_t& drawMax, uint32_t& presentMax, uint32_t& frames) {
        drawUs = _drawUs, presentUs = _presentUs, drawMax = _drawMaxUs, presentMax = _presentMaxUs, frames = _frames;
        _drawMaxUs = _presentMaxUs = 0;
    }
    // The two text fonts. Each is a MultiFont (T213): Thai + ASCII from the VLW font, and the glyphs of the other
    // scripts (Latin extended, Cyrillic, Japanese, Chinese, Korean) from the fonts that have them.
    // T215: the names are historical - "26" is now TH SarabunPSK Bold 28 px (line 31), "20" is Bold 24 px (line 26):
    // the 2.8" panel needed larger, heavier text (the 20 px font had a 7 px x-height).
    const lgfx::IFont* thai26() const { return _thai26Ok ? &_multi26 : (const lgfx::IFont*)&fonts::Font2; }
    const lgfx::IFont* thai20() const { return _thai20Ok ? &_multi20 : (const lgfx::IFont*)&fonts::Font2; }
    UiHost* host() const { return _host; }
    const uint8_t* frameBuffer(size_t& len) const;
    /** The screenshot's size: the canvas (320x240), or on the 240x240 panel the picture it shows (T230). */
    int frameWidth() const { return ui::W; }
    int frameHeight() const { return ui::H; }

    // ---- Drawing helpers ----
    /** Title bar with an optional back arrow; returns true if (x,y) hits the back area. */
    void drawTitle(LGFX_Sprite& c, const char* title, bool back);
    static bool hitBack(int16_t x, int16_t y) { return x < 60 && y < ui::kTitleH; }
    void drawButton(LGFX_Sprite& c, int x, int y, int w, int h, const char* label, uint16_t bg,
                    uint16_t fg = ui::TEXT, const lgfx::IFont* font = nullptr);
    /** Draw `text` clipped to maxWidth, adding "..." when it does not fit. */
    void drawFitted(LGFX_Sprite& c, const char* text, int x, int y, int maxWidth, const lgfx::IFont* font,
                    uint16_t color, textdatum_t datum = textdatum_t::middle_left);

private:
    LGFX_Device* _lcd = nullptr;
    LGFX_Sprite* _canvas = nullptr;
    /** The canvas to the LCD: pushSprite, or on the ES3C35P rotated + scaled 4:3 into its portrait panel (T205). */
    void present();
    UiHost* _host = nullptr;
    uint8_t _rotation = 1;
    uint8_t _turn = 0;          // T230: square panel - quarter turns applied in present() / mapTouch()
    volatile uint8_t _brightness = 80;
    volatile bool _panelSleeping = false;
    char _toast[64] = "";
    uint32_t _toastUntil = 0;
    uint8_t _touchTransform = 0;
    TouchCalibration _cal;
    int16_t _rawX = 0, _rawY = 0;

    lgfx::VLWfont _thai26, _thai20;
    lgfx::PointerWrapper _thai26Data, _thai20Data;
    bool _thai26Ok = false, _thai20Ok = false;
    lgfx::VLWfont _ext16, _ext13;  // Latin extended / Cyrillic (Noto Sans Bold 18 / 15) at the Thai fonts' x-height
    lgfx::PointerWrapper _ext16Data, _ext13Data;
    MultiFont _multi26, _multi20;

    static constexpr int kMaxDepth = 8;
    Screen* _stack[kMaxDepth] = {};
    int _depth = 0;
    uint32_t _lastFrame = 0;
    uint32_t _drawUs = 0, _presentUs = 0, _drawMaxUs = 0, _presentMaxUs = 0, _frames = 0;

    // Gesture state
    bool _down = false, _dragging = false, _longFired = false;
    int16_t _sx = 0, _sy = 0, _lx = 0, _ly = 0;
    uint32_t _downAt = 0;
    uint32_t _activityAt = 0;  // T190: last uiActivity() sent for a touch

    void mapTouch(int16_t rawX, int16_t rawY, int16_t& x, int16_t& y) const;
    void send(TouchEvent::Type t, int16_t x, int16_t y);
};

extern UiManager gUi;
