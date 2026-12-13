/**
 * @file UiManager.cpp
 * @brief Screen stack, gesture recognition, fonts and shared drawing helpers
 */

#include "UiManager.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <string.h>

#if UI_LANG_FONTS
#include "../display/fonts/LangExt15.h"
#include "../display/fonts/LangExt18.h"
#endif
#include "../display/fonts/ThaiFont20.h"
#include "../display/fonts/ThaiFont26.h"
#include "../util/Utf8.h"

UiManager gUi;

namespace {
constexpr uint32_t kLongPressMs = 1500;
constexpr int kDragThreshold = 10;
}  // namespace

bool UiManager::begin(LGFX_Device* lcd, uint8_t rotation, UiHost* host) {
    _lcd = lcd;
    _host = host;
    setRotation(rotation);

    _canvas = new LGFX_Sprite(lcd);
    _canvas->setColorDepth(16);
    _canvas->setPsram(true);
    if (!_canvas->createSprite(ui::W, ui::H)) {
        Serial.println("[UI] ERROR: sprite allocation failed");
        return false;
    }
    _thai26Data.set(ThaiFont26, ThaiFont26_size);
    _thai26Ok = _thai26.loadFont(&_thai26Data);
    _thai20Data.set(ThaiFont20, ThaiFont20_size);
    _thai20Ok = _thai20.loadFont(&_thai20Data);
    // T213: the other scripts. Latin extended / Cyrillic are VLW like the Thai fonts (their tables: 3.7 KB each,
    // in PSRAM); the Japanese / Chinese / Korean bitmap fonts live in flash and need nothing loaded.
    bool ext16 = false, ext13 = false;
#if UI_LANG_FONTS
    _ext16Data.set(LangExt18, LangExt18_size);
    ext16 = _ext16.loadFont(&_ext16Data);
    _ext13Data.set(LangExt15, LangExt15_size);
    ext13 = _ext13.loadFont(&_ext13Data);
#endif
    _multi26.begin(&_thai26, ext16 ? &_ext16 : nullptr);
    _multi20.begin(&_thai20, ext13 ? &_ext13 : nullptr);
    Serial.printf("[UI] %dx%d %s (rotation %u), Thai fonts %s/%s (line %d/%d px), other scripts %s\n", ui::W, ui::H,
                  UiManager::kSquarePanel ? "square" : "landscape", rotation, _thai26Ok ? "28" : "-",
                  _thai20Ok ? "24" : "-", (int)_thai26.yAdvance, (int)_thai20.yAdvance,
                  !UI_LANG_FONTS ? "off" : (ext16 && ext13 ? "on" : "CJK only"));
    return true;
}

void UiManager::setRotation(uint8_t rotation) {
    _rotation = (rotation == 3) ? 3 : 1;
#if defined(LCD_SQUARE_PANEL)
    // T230: the panel stays at rotation 0, present() turns the picture (the IMU, or "rotation 3" = upside down)
    if (_lcd) _lcd->setRotation(0);
    _turn = _rotation == 3 ? 2 : 0;
#elif defined(BOARD_ES3C35P) || defined(BOARD_JC3248W535)  // T205 / T221: 320x480 portrait panel
    // the ST77922 cannot swap X/Y: the panel stays portrait (rotation 0), present() turns the picture
    if (_lcd) _lcd->setRotation(0);
#else
    if (_lcd) _lcd->setRotation(_rotation);
#endif
}

void UiManager::present() {
#if defined(LCD_ROUND_PANEL)
    // T233 (SenseCAP Watcher): the 240x240 canvas at 1.35x (324 px) in the middle of the 412x412 round panel - the
    // circle (radius 206) then shows the canvas out to 152 px from its centre, so the corner icons of the 240x240
    // layouts stay inside it. The black ring around the band is drawn once (main.cpp: fillScreen). The band starts at
    // x 44 and is 324 wide: the SPD2010 wants windows on x = 4n .. 4n+3 (xiaozhi's watcher rounds every area so).
    // Nearest pixel; _turn quarter turns as the 240x240 panel (rotation 3 = upside down); mapTouch() is the inverse.
    static constexpr int kS = 240, kB = 324, kX0 = (LCD_WIDTH - kB) / 2, kY0 = (LCD_HEIGHT - kB) / 2, kRows = 8;
    static_assert(ui::W == kS && ui::H == kS, "the round panel draws a 240x240 canvas");
    static_assert(kX0 % 4 == 0 && kB % 4 == 0, "SPD2010 windows start and end on 4-pixel columns");
    static uint8_t srcOf[kB];  // band pixel -> canvas pixel
    static bool built = false;
    if (!built) {
        built = true;
        for (int i = 0; i < kB; i++) srcOf[i] = (uint8_t)(i * kS / kB);
    }
    static uint16_t* strip = nullptr;   // two DMA-capable strips (2 x 5.2 KB internal RAM)
    static uint16_t* strip2 = nullptr;
    if (!strip) strip = (uint16_t*)heap_caps_malloc(kB * kRows * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!strip2) strip2 = (uint16_t*)heap_caps_malloc(kB * kRows * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!strip || !strip2) {
        _canvas->pushSprite(kX0 + (kB - kS) / 2, kY0 + (kB - kS) / 2);  // 1:1 in the middle, better than nothing
        return;
    }
    const uint16_t* pic = (const uint16_t*)_canvas->getBuffer();
    uint16_t* const strips[2] = {strip, strip2};
    _lcd->startWrite();
    for (int by0 = 0, n = 0; by0 < kB; by0 += kRows, n++) {
        uint16_t* const out = strips[n & 1];
        // T273 (found while porting this to the S31 knob): the last strip may be short - the Watcher's 324 = 40.5
        // strips of 8: it read srcOf[324..327], past the table, and drew 4 rows under the band
        const int rows = kB - by0 < kRows ? kB - by0 : kRows;
        for (int k = 0; k < rows; k++) {
            const int py = srcOf[by0 + k];
            uint16_t* d = out + k * kB;
            switch (_turn) {
                case 0: {
                    const uint16_t* row = pic + py * kS;
                    for (int bx = 0; bx < kB; bx++) d[bx] = row[srcOf[bx]];
                    break;
                }
                case 1: for (int bx = 0; bx < kB; bx++) d[bx] = pic[(kS - 1 - srcOf[bx]) * kS + py]; break;
                case 2: {
                    const uint16_t* row = pic + (kS - 1 - py) * kS;
                    for (int bx = 0; bx < kB; bx++) d[bx] = row[kS - 1 - srcOf[bx]];
                    break;
                }
                default: for (int bx = 0; bx < kB; bx++) d[bx] = pic[srcOf[bx] * kS + kS - 1 - py]; break;
            }
        }
        _lcd->setAddrWindow(kX0, kY0 + by0, kB, rows);
        _lcd->writePixelsDMA((const lgfx::swap565_t*)out, kB * rows);
    }
    _lcd->endWrite();
#elif defined(LCD_SQUARE_PANEL)
    // T230: a 240x240 panel and a 240x240 canvas (ui::W / ui::H): every screen 1:1 at full size (the user: the menus
    // were the 320x240 UI at 3:4 - black bars above and below, the text too small to read). The picture is turned by
    // _turn quarter turns (the IMU) into the panel in strips; mapTouch() is the inverse of the same mapping.
    static constexpr int kS = 240, kRows = 12;
    static_assert(ui::W == kS && ui::H == kS, "the square panel draws a 240x240 canvas");
    static uint16_t* strip = nullptr;   // two DMA-capable strips (2 x 5.6 KB internal RAM)
    static uint16_t* strip2 = nullptr;
    if (!strip) strip = (uint16_t*)heap_caps_malloc(kS * kRows * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!strip2) strip2 = (uint16_t*)heap_caps_malloc(kS * kRows * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!strip || !strip2) {
        _canvas->pushSprite(0, 0);
        return;
    }
    const uint16_t* pic = (const uint16_t*)_canvas->getBuffer();
    const int stride = kS;
    // Two strips in turn over DMA: the next one is filled while the last one goes out (setAddrWindow waits for it)
    uint16_t* const strips[2] = {strip, strip2};
    _lcd->startWrite();
    for (int py0 = 0, n = 0; py0 < kS; py0 += kRows, n++) {
        uint16_t* const out = strips[n & 1];
        for (int k = 0; k < kRows; k++) {
            const int py = py0 + k;
            uint16_t* d = out + k * kS;
            switch (_turn) {
                case 0: memcpy(d, pic + py * stride, kS * 2); break;
                case 1: for (int px = 0; px < kS; px++) d[px] = pic[(kS - 1 - px) * stride + py]; break;  // (py, 239-px)
                case 2: for (int px = 0; px < kS; px++) d[px] = pic[(kS - 1 - py) * stride + kS - 1 - px]; break;
                default: for (int px = 0; px < kS; px++) d[px] = pic[px * stride + kS - 1 - py]; break;  // (239-py, px)
            }
        }
        _lcd->setAddrWindow(0, py0, kS, kRows);
        _lcd->writePixelsDMA((const lgfx::swap565_t*)out, kS * kRows);
    }
    _lcd->endWrite();
#elif defined(BOARD_ES3C35P) || defined(BOARD_JC3248W535)  // T205 / T221: 320x480 portrait panel
    // T205: the 320x240 UI on a 320x480 portrait panel. Landscape 480x320 = the panel turned (rotation 1:
    // landscape x = py, y = 319 - px; rotation 3: x = 479 - py, y = px); the UI fills landscape x 26-453 at 4:3
    // (320 -> 428, 240 -> 320), black bars at the sides. Whole 320-pixel rows only: the ST77922 writes columns in
    // pairs (an odd start or width garbles). Nearest pixel; TouchST77922::toRaw() is the inverse for rotation 1.
    static constexpr int kPw = 320, kPh = 480, kBandX = 26, kBandW = 428, kRows = 8;
    static int16_t colOf[kPh];   // panel row -> canvas column (-1 = side bar)
    static uint32_t rowOf[kPw];  // panel column -> canvas row offset (pixels)
    static uint8_t builtFor = 0;
    static uint16_t* buf = nullptr;
    if (!buf) buf = (uint16_t*)heap_caps_malloc(kPw * kRows * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) {  // 5 KB of internal RAM: without it nothing can be shown
        _canvas->pushSprite(0, 0);
        return;
    }
    if (builtFor != _rotation) {
        builtFor = _rotation;
        for (int py = 0; py < kPh; py++) {
            const int lx = _rotation == 3 ? kPh - 1 - py : py;
            colOf[py] = (lx >= kBandX && lx < kBandX + kBandW) ? (int16_t)((lx - kBandX) * ui::W / kBandW) : -1;
        }
        for (int px = 0; px < kPw; px++) {
            const int ly = _rotation == 3 ? px : kPw - 1 - px;
            rowOf[px] = (uint32_t)(ly * ui::H / kPw) * ui::W;
        }
    }
    const uint16_t* src = (const uint16_t*)_canvas->getBuffer();  // already in the panel's byte order
    _lcd->startWrite();
    for (int py0 = 0; py0 < kPh; py0 += kRows) {
        for (int k = 0; k < kRows; k++) {
            uint16_t* d = buf + k * kPw;
            const int c = colOf[py0 + k];
            if (c < 0) {
                memset(d, 0, kPw * 2);
                continue;
            }
            const uint16_t* s = src + c;
            for (int px = 0; px < kPw; px++) d[px] = s[rowOf[px]];
        }
        _lcd->setAddrWindow(0, py0, kPw, kRows);
        _lcd->writePixels((const lgfx::swap565_t*)buf, kPw * kRows);
    }
    _lcd->endWrite();
#else
    _canvas->pushSprite(0, 0);
#endif
}

void UiManager::setBrightness(uint8_t percent) {
    _brightness = percent;
    if (_lcd && !_panelSleeping) _lcd->setBrightness((uint8_t)(percent * 255 / 100));
}

void UiManager::setPanelSleep(bool sleep) {
    if (!_lcd || sleep == _panelSleeping) return;
    if (sleep) {
        _panelSleeping = true;
        _lcd->setBrightness(0);
        _lcd->sleep();
    } else {
        _lcd->wakeup();
        _panelSleeping = false;
        // Backlight is restored on the next frame (or right away by the caller) to avoid flashing a stale frame
    }
}

void UiManager::setInvert(bool on) {
    if (_lcd) _lcd->invertDisplay(on);
}

const uint8_t* UiManager::frameBuffer(size_t& len) const {
    len = _canvas ? (size_t)ui::W * ui::H * 2 : 0;
    return _canvas ? (const uint8_t*)_canvas->getBuffer() : nullptr;
}

// ============================================================
// Screen stack
// ============================================================

void UiManager::push(Screen* s) {
    if (!s || _depth >= kMaxDepth) return;
    _stack[_depth++] = s;
    s->onEnter();
}

void UiManager::pop() {
    if (_depth <= 1) return;
    _depth--;
    if (top()) top()->onEnter();
}

void UiManager::popToRoot() {
    if (_depth <= 1) return;
    _depth = 1;
    top()->onEnter();
}

// ============================================================
// Touch
// ============================================================

// Same transform LovyanGFX applies for its own touch drivers (Panel_Device::convertRawXY),
// assuming the FT6336 reports portrait coordinates aligned with the panel (0..239, 0..319).
void UiManager::mapTouch(int16_t rx, int16_t ry, int16_t& x, int16_t& y) const {
#if defined(LCD_SQUARE_PANEL)
    // T230: the CST816 reports the panel's own pixels; the inverse of present(): the panel point -> the logical
    // picture (quarter turns) -> the canvas (1:1 centre square, or 3:4 with the bars)
    {
#if defined(LCD_ROUND_PANEL)
        // T233: the 412x412 panel point -> the 324-pixel band in its middle -> the 240x240 canvas (touches on the
        // black ring land on the canvas edge)
        constexpr int kB = 324, kX0 = (LCD_WIDTH - kB) / 2, kY0 = (LCD_HEIGHT - kB) / 2;
        rx = (int16_t)(((int)rx - kX0) * 240 / kB);
        ry = (int16_t)(((int)ry - kY0) * 240 / kB);
#endif
        int px = constrain((int)rx, 0, 239), py = constrain((int)ry, 0, 239), lx = px, ly = py;
        switch (_turn) {
            case 1: lx = py; ly = 239 - px; break;
            case 2: lx = 239 - px; ly = 239 - py; break;
            case 3: lx = 239 - py; ly = px; break;
            default: break;
        }
        x = (int16_t)lx;  // the canvas is the panel's size
        y = (int16_t)ly;
        return;
    }
#endif
    if (_cal.valid) {
        float fx = (_cal.xAxis ? ry : rx) * _cal.xScale + _cal.xOffset;
        float fy = (_cal.yAxis ? ry : rx) * _cal.yScale + _cal.yOffset;
        if (_cal.rotation != _rotation) {  // calibrated in the other landscape orientation
            fx = ui::W - 1 - fx;
            fy = ui::H - 1 - fy;
        }
        x = (int16_t)constrain((int)lroundf(fx), 0, ui::W - 1);
        y = (int16_t)constrain((int)lroundf(fy), 0, ui::H - 1);
        return;
    }
    // board-specific correction of the controller's axes (see settings "touch")
    if (_touchTransform & 1) std::swap(rx, ry);
    if (_touchTransform & 2) rx = (int16_t)(ui::H - 1 - rx);
    if (_touchTransform & 4) ry = (int16_t)(ui::W - 1 - ry);
    int32_t tx = rx, ty = ry;
    // Measured on the ES3C28P (3-point calibration, 2026-10-14): the FT6336 is mounted
    // rotated 180° relative to the LCD, so use the opposite landscape rotation.
    const uint8_t r = _rotation ^ 2;
    const bool vflip = (1 << r) & 0b10010110;
    if (r & 1) std::swap(tx, ty);
    if (r & 2) tx = (ui::W - 1) - tx;
    if (vflip) ty = (ui::H - 1) - ty;
    x = (int16_t)tx;
    y = (int16_t)ty;
}

void UiManager::send(TouchEvent::Type t, int16_t x, int16_t y) {
    if (!top()) return;
    TouchEvent e{t, x, y, _sx, _sy, _rawX, _rawY};
    top()->onTouch(e);
}

void UiManager::handleRawTouch(bool down, int16_t rawX, int16_t rawY, uint32_t now) {
    int16_t x = _lx, y = _ly;
    if (down) {
        mapTouch(rawX, rawY, x, y);
        _rawX = rawX;
        _rawY = rawY;
        // T190: any touch on any screen is activity - asleep, a list being read must not dim to the clock face
        if (_host && (!_down || now - _activityAt >= 1000)) {
            _activityAt = now;
            _host->uiActivity();
        }
    }

    if (down && !_down) {
        Serial.printf("[Touch] raw %d,%d -> screen %d,%d\n", rawX, rawY, x, y);
        _down = true;
        _dragging = false;
        _longFired = false;
        _sx = _lx = x;
        _sy = _ly = y;
        _downAt = now;
        send(TouchEvent::Down, x, y);
        return;
    }
    if (down && _down) {
        if (!_dragging && (abs(x - _sx) > kDragThreshold || abs(y - _sy) > kDragThreshold)) _dragging = true;
        if (_dragging && (x != _lx || y != _ly)) send(TouchEvent::Move, x, y);
        _lx = x;
        _ly = y;
        if (!_dragging && !_longFired && now - _downAt >= kLongPressMs) {
            _longFired = true;
            send(TouchEvent::LongPress, x, y);
        }
        return;
    }
    if (!down && _down) {
        _down = false;
        send(TouchEvent::Up, _lx, _ly);
        if (!_dragging && !_longFired) send(TouchEvent::Tap, _lx, _ly);
    }
}

void UiManager::injectTap(int16_t x, int16_t y) {
    _sx = _lx = x;
    _sy = _ly = y;
    send(TouchEvent::Down, x, y);
    send(TouchEvent::Up, x, y);
    send(TouchEvent::Tap, x, y);
}

void UiManager::injectLongPress(int16_t x, int16_t y) {
    _sx = _lx = x;
    _sy = _ly = y;
    send(TouchEvent::Down, x, y);
    send(TouchEvent::LongPress, x, y);
    send(TouchEvent::Up, x, y);
}

void UiManager::injectDrag(int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
    _sx = x0;
    _sy = y0;
    send(TouchEvent::Down, x0, y0);
    for (int i = 1; i <= 8; i++) {
        send(TouchEvent::Move, (int16_t)(x0 + (x1 - x0) * i / 8), (int16_t)(y0 + (y1 - y0) * i / 8));
    }
    send(TouchEvent::Up, x1, y1);
}

// ============================================================
// Frame
// ============================================================

void UiManager::setToast(const char* text, uint32_t durationMs) {
    if (!text || !*text || durationMs == 0) {
        _toast[0] = '\0';
        _toastUntil = 0;
        return;
    }
    const size_t n = utf8::clampToBoundary(text, strlen(text), sizeof(_toast) - 1);
    memcpy(_toast, text, n);
    _toast[n] = '\0';
    _toastUntil = millis() + durationMs;
}

void UiManager::frame(uint32_t now) {
    if (!_canvas || !top()) return;
    const float dt = _lastFrame ? (now - _lastFrame) / 1000.0f : 0.033f;
    _lastFrame = now;
    Screen* s = top();
    const uint32_t t0 = micros();
    s->tick(now, dt);
    _canvas->setTextSize(1);
    s->draw(*_canvas);
    if (_toast[0] && (int32_t)(_toastUntil - now) > 0) {
        _canvas->setFont(thai20());
        int w = _canvas->textWidth(_toast) + 24;
        if (w > ui::W - 12) w = ui::W - 12;
        const int x = (ui::W - w) / 2;
        _canvas->fillSmoothRoundRect(x, 26, w, 26, 13, ui::PANEL_HI);
        _canvas->drawRoundRect(x, 26, w, 26, 13, ui::ACCENT);
        drawFitted(*_canvas, _toast, ui::W / 2, 39, w - 12, thai20(), ui::TEXT, textdatum_t::middle_center);
    } else if (_toast[0]) {
        _toast[0] = '\0';
    }
    const uint32_t t1 = micros();
    present();
    const uint32_t t2 = micros();
    _drawUs = (_drawUs * 15 + (t1 - t0)) / 16;  // frame cost (console "uistat")
    _presentUs = (_presentUs * 15 + (t2 - t1)) / 16;
    if (t1 - t0 > _drawMaxUs) _drawMaxUs = t1 - t0;
    if (t2 - t1 > _presentMaxUs) _presentMaxUs = t2 - t1;
    _frames++;
}

// ============================================================
// Drawing helpers
// ============================================================

void UiManager::drawTitle(LGFX_Sprite& c, const char* title, bool back) {
    c.fillRect(0, 0, ui::W, ui::kTitleH, ui::PANEL);
    c.drawFastHLine(0, ui::kTitleH - 1, ui::W, ui::LINE);
    if (back) {  // chevron "<"
        for (int t = 0; t < 3; t++) {
            c.drawLine(22 + t, 8, 12 + t, 17, ui::TEXT);
            c.drawLine(12 + t, 17, 22 + t, 26, ui::TEXT);
        }
    }
#if defined(LCD_SQUARE_PANEL)
    // T230: smartwatch title - centred, clear of the back chevron on both sides
    drawFitted(c, title, ui::W / 2, ui::kTitleH / 2, ui::W - 80, thai26(), ui::TEXT, textdatum_t::middle_center);
#else
    drawFitted(c, title, back ? 40 : 12, ui::kTitleH / 2, ui::W - (back ? 52 : 24), thai26(), ui::TEXT);
#endif
}

void UiManager::drawButton(LGFX_Sprite& c, int x, int y, int w, int h, const char* label, uint16_t bg,
                           uint16_t fg, const lgfx::IFont* font) {
    c.fillSmoothRoundRect(x, y, w, h, 8, bg);
    c.setFont(font ? font : thai20());
    c.setTextColor(fg);
    c.setTextDatum(textdatum_t::middle_center);
    c.drawString(label, x + w / 2, y + h / 2);
}

void UiManager::drawFitted(LGFX_Sprite& c, const char* text, int x, int y, int maxWidth,
                           const lgfx::IFont* font, uint16_t color, textdatum_t datum) {
    c.setFont(font);
    c.setTextColor(color);
    c.setTextDatum(datum);
    if (c.textWidth(text) <= maxWidth) {
        c.drawString(text, x, y);
        return;
    }
    // Trim code points from the end until "<prefix>..." fits
    char buf[160];
    memcpy(buf, "...", 4);
    size_t len = utf8::clampToBoundary(text, strlen(text), sizeof(buf) - 4);
    while (len > 0) {
        len = utf8::clampToBoundary(text, len, len - 1);
        memcpy(buf, text, len);
        memcpy(buf + len, "...", 4);
        if (c.textWidth(buf) <= maxWidth) break;
    }
    c.drawString(buf, x, y);
}
