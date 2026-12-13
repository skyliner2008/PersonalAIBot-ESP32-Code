/**
 * @file TouchAXS15231B.h
 * @brief Touch reader for the JC3248W535's AXS15231B built-in controller (I2C 0x3B, SDA 4 / SCL 8) (T221)
 * @see wiki/26-JC3248W535-3.5inch.md
 *
 * Protocol (Espressif's esp_lcd_touch_axs15231b, Apache-2.0; the same in the JC3248W535 Arduino drivers): write the
 * 11-byte read command B5 AB A5 5A 00 00 00 08 00 00 00, read 8 bytes:
 *   [0] gesture  [1] points  [2] bits 3-0 x high  [3] x low  [4] bits 3-0 y high  [5] y low
 * A finger is down while points is 1-..; coordinates are the panel's portrait axes, x 0-319, y 0-479 - the same
 * native frame as the ES3C35P's ST77922, so TouchST77922::toRaw() maps it through UiManager::present() for rotation 1
 * into the FT6336 raw range the rest of the UI expects (calibration, settings transform unchanged).
 */

#pragma once

#include <Arduino.h>

#include "../system/I2cBus.h"
#include "TouchST77922.h"

class TouchAXS15231B {
public:
    static constexpr uint8_t kAddress = 0x3B;
    static constexpr uint32_t kHoldMs = 80;

    bool begin(I2cBus* bus, int rstPin, int intPin) {
        _bus = bus;
        if (rstPin >= 0) {
            pinMode(rstPin, OUTPUT);
            digitalWrite(rstPin, LOW);
            delay(20);
            digitalWrite(rstPin, HIGH);
            delay(100);
        }
        if (intPin >= 0) pinMode(intPin, INPUT_PULLUP);
        _ok = false;
        const uint32_t t0 = millis();
        while (!_ok && millis() - t0 < 500) {  // the screen chip boots its touch side with the panel
            _ok = _bus && _bus->probe(kAddress);
            if (!_ok) delay(20);
        }
        Serial.printf("[Touch] AXS15231B (0x3B) %s\n", _ok ? "found" : "NOT found");
        return _ok;
    }

    /** Poll the controller. Returns true while a finger is on the panel (FT6336-style raw x 0-239, y 0-319). */
    bool read(int16_t& x, int16_t& y) {
        if (!_ok) return false;
        static constexpr uint8_t kRead[11] = {0xB5, 0xAB, 0xA5, 0x5A, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00};
        const uint32_t now = millis();
        uint8_t d[8];
        if (_bus->writeThenRead(kAddress, kRead, sizeof(kRead), d, sizeof(d)) && d[1] >= 1 && d[1] <= 5) {
            const int16_t tx = (int16_t)(((d[2] & 0x0F) << 8) | d[3]);
            const int16_t ty = (int16_t)(((d[4] & 0x0F) << 8) | d[5]);
            if (tx < 320 && ty < 480) {
                _tx = tx;
                _ty = ty;
                _down = true;
                _seen = now;
            }
        } else if (_down && now - _seen > kHoldMs) {
            _down = false;  // no point for a while: lifted
        }
        if (!_down) return false;
        TouchST77922::toRaw(_tx, _ty, x, y);
        return true;
    }

    bool ok() const { return _ok; }

private:
    I2cBus* _bus = nullptr;
    bool _ok = false;
    bool _down = false;
    int16_t _tx = 0, _ty = 0;
    uint32_t _seen = 0;
};
