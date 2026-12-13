/**
 * @file TouchST77922.h
 * @brief Touch reader for the ES3C35P's ST77922 built-in controller (I2C 0x55) on the shared I2C bus (T205)
 * @see wiki/25-ES3C35P-3.5inch.md
 *
 * Registers (16-bit addresses), as xiaozhi-esp32's lcdwiki-es3c35p board reads them (running on real boards):
 *   0x0009 how many points it reports (1-5)   0x0010 touch info (bit 3 = a new report)
 *   0x0014 the points, 7 bytes each: [0] bit 7 valid, bits 5-0 x high | [1] x low | [2] bits 5-0 y high | [3] y low | [4] size
 * Native coordinates: x 0-319, y 0-479 (the panel's portrait axes).
 *
 * T263 (a customer's board: the screen worked, the touch did nothing - this reader had never run on a real ES3C35P):
 * now as xiaozhi does it - reset low 10 ms / high 100 ms, the point count from 0x0009, every point slot read in one
 * go and the first valid one taken (only slot 0 was read before), no wait for a "ready" status. A new report with no
 * valid point = lifted. Counters for the console's `touch` command (what the controller answers while you touch).
 *
 * read() hands UiManager the same raw range as the ES3C28P's FT6336 (x 0-239, y 0-319), already mapped through
 * UiManager::present()'s rotate + 4:3 scale for rotation 1 - so the uncalibrated touch fallback, the calibration
 * screen and the settings "touch" transform all work unchanged. The controller does not report a still finger
 * every scan: the last point is held for kHoldMs.
 */

#pragma once

#include <Arduino.h>

#include "../system/I2cBus.h"

class TouchST77922 {
public:
    static constexpr uint8_t kAddress = 0x55;
    static constexpr uint32_t kHoldMs = 80;
    static constexpr uint8_t kMaxPoints = 5;

    bool begin(I2cBus* bus, int rstPin, int intPin) {
        _bus = bus;
        if (rstPin >= 0) {  // xiaozhi's reset: low 10 ms, high, 100 ms for the controller to start
            pinMode(rstPin, OUTPUT);
            digitalWrite(rstPin, LOW);
            delay(10);
            digitalWrite(rstPin, HIGH);
            delay(100);
        }
        if (intPin >= 0) pinMode(intPin, INPUT_PULLUP);
        _ok = _bus && _bus->probe(kAddress);
        uint8_t n = 0;
        for (int i = 0; i < 10 && _ok; i++) {  // the point count (xiaozhi: 1-5, else 1)
            if (_bus->readRegs16(kAddress, 0x0009, &n, 1) && n >= 1 && n <= kMaxPoints) {
                _points = n;
                break;
            }
            delay(20);
        }
        Serial.printf("[Touch] ST77922 (0x55) %s, %u point(s)%s\n", _ok ? "found" : "NOT found", _points,
                      n >= 1 && n <= kMaxPoints ? "" : " (0x0009 unread: 1)");
        return _ok;
    }

    /** Poll the controller. Returns true while a finger is on the panel (FT6336-style raw x 0-239, y 0-319). */
    bool read(int16_t& x, int16_t& y) {
        if (!_ok) return false;
        const uint32_t now = millis();
        _reads++;
        uint8_t info = 0;
        if (!_bus->readRegs16(kAddress, 0x0010, &info, 1)) {
            _errors++;
        } else {
            _info = info;
            if (info & 0x08) {
                _reports++;
                uint8_t p[7 * kMaxPoints];
                if (_bus->readRegs16(kAddress, 0x0014, p, 7 * _points)) {
                    bool valid = false;
                    for (uint8_t i = 0; i < _points && !valid; i++) {
                        const uint8_t* q = p + 7 * i;
                        if (q[0] & 0x80) {
                            valid = true;
                            _tx = (int16_t)(((q[0] & 0x3F) << 8) | q[1]);
                            _ty = (int16_t)(((q[2] & 0x3F) << 8) | q[3]);
                            _slot = i;
                            _seen = now;
                            _valid++;
                        }
                    }
                    _down = valid;  // a new report without a valid point: lifted
                } else {
                    _errors++;
                }
            }
        }
        if (_down && now - _seen > kHoldMs) _down = false;  // no fresh report for a while: lifted
        if (!_down) return false;
        toRaw(_tx, _ty, x, y);
        return true;
    }

    bool ok() const { return _ok; }

    /** T263: for the console's `touch` - one line of what the controller answered since begin(). */
    void describe(char* out, size_t n) const {
        snprintf(out, n, "st77922 points %u info 0x%02X native (%d,%d) slot %u | reads %lu reports %lu valid %lu errors %lu",
                 _points, _info, _tx, _ty, _slot, (unsigned long)_reads, (unsigned long)_reports, (unsigned long)_valid,
                 (unsigned long)_errors);
    }

    /**
     * Native panel point -> the FT6336 raw range, through the inverse of UiManager::present() for rotation 1
     * (landscape x = ty, y = 319 - tx; the 320x240 UI fills x 26-453 of the 480x320 landscape at 4:3), then the
     * inverse of UiManager::mapTouch()'s ES3C28P fallback (x = 319 - rawY, y = rawX).
     */
    static void toRaw(int16_t tx, int16_t ty, int16_t& rawX, int16_t& rawY) {
        tx = constrain(tx, (int16_t)0, (int16_t)319);
        ty = constrain(ty, (int16_t)0, (int16_t)479);
        const int ux = constrain((ty - 26) * 320 / 428, 0, 319);
        const int uy = (319 - tx) * 240 / 320;
        rawX = (int16_t)uy;
        rawY = (int16_t)(319 - ux);
    }

private:
    I2cBus* _bus = nullptr;
    bool _ok = false;
    bool _down = false;
    uint8_t _points = 1;
    uint8_t _info = 0;
    uint8_t _slot = 0;
    int16_t _tx = 0, _ty = 0;
    uint32_t _seen = 0;
    uint32_t _reads = 0, _reports = 0, _valid = 0, _errors = 0;
};
