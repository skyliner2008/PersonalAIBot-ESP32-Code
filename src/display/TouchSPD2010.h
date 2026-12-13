/**
 * @file TouchSPD2010.h
 * @brief The SPD2010's built-in touch controller (I2C 0x53) - Seeed SenseCAP Watcher (T233, wiki 28)
 *
 * Protocol after Espressif's esp_lcd_touch_spd2010 (Apache-2.0, (c) 2023 Espressif Systems): raw writes, no register
 * byte; 16-bit values little-endian; 200 us between transfers.
 *   status   write 20 00, read 4: s0 bit0 point, bit1 gesture, bit3 aux; s1 bit6 in BIOS, bit5 in CPU, bit3 CPU run;
 *            s2 | s3 << 8 = length of the report
 *   report   write 00 03, read <length>: from byte 4, 6 bytes a point (id, x lo, y lo, x hi << 4 | y hi, weight, -)
 *   HDP      write FC 02, read 8: byte 5 = 0x82 done (clear INT) / 0x00 more data (read <b2 | b3 << 8> at 00 03)
 *   commands 02 00 01 00 clear INT · 04 00 01 00 CPU start · 50 00 00 00 point mode · 46 00 00 00 start
 * In BIOS: clear INT + CPU start; in CPU (not yet scanning): point mode + start + clear INT.
 *
 * xiaozhi's watcher firmware never starts the touch (it drives 38 / 39 low): this driver is untried on the board.
 * When nothing answers at 0x53 read() just says "no finger" - the knob still works everything.
 * read() returns panel pixels (0-411 both ways); UiManager::mapTouch() maps them to the 240x240 canvas.
 */

#pragma once

#include <Arduino.h>

#include "../system/I2cBus.h"

class TouchSPD2010 {
public:
    static constexpr uint8_t kAddress = 0x53;

    bool begin(I2cBus* bus, int rstPin, int intPin) {
        (void)rstPin;
        (void)intPin;
        _bus = bus;
        uint8_t id[18] = {0};
        const bool found = _bus && rd(0x2600, id, sizeof(id));  // firmware / chip name ("SPD" "2010")
        _ok = _bus != nullptr;  // still poll: a controller that boots late answers later
        Serial.printf("[Touch] SPD2010 (0x53) %s", found ? "found" : "not answering");
        if (found) Serial.printf(" - %c%c%c%c%c%c%c fw %u", id[17], id[16], id[15], id[13], id[12], id[11], id[10],
                                 (unsigned)(id[5] << 8 | id[4]));
        Serial.println();
        return found;
    }

    /** Poll the controller. Returns true while a finger is on the panel (panel coordinates 0-411). */
    bool read(int16_t& x, int16_t& y) {
        if (!_ok) return false;
        const uint32_t now = millis();
        if (_quietUntil && (int32_t)(now - _quietUntil) < 0) return false;  // nothing answered: try again in 1 s
        uint8_t s[4];
        if (!rd(0x2000, s, 4)) {
            _quietUntil = now + 1000;
            return false;
        }
        _quietUntil = 0;
        const bool point = s[0] & 0x01, gesture = s[0] & 0x02, aux = s[0] & 0x08;
        const bool inBios = s[1] & 0x40, inCpu = s[1] & 0x20, cpuRun = s[1] & 0x08;
        const uint16_t len = (uint16_t)(s[2] | s[3] << 8);
        if (inBios) {
            cmd(0x02, 0x00, 0x01, 0x00);
            cmd(0x04, 0x00, 0x01, 0x00);
            return false;
        }
        if (inCpu) {
            cmd(0x50, 0x00, 0x00, 0x00);
            cmd(0x46, 0x00, 0x00, 0x00);
            cmd(0x02, 0x00, 0x01, 0x00);
            return false;
        }
        if (cpuRun && len == 0) {
            cmd(0x02, 0x00, 0x01, 0x00);
            if (_down && now - _lastAt < 60) {  // between two reports of a finger that stays: still down
                x = _x;
                y = _y;
                return true;
            }
            _down = false;
            return false;
        }
        if (point || gesture) {
            uint8_t b[64];
            bool got = false;
            if (len >= 5 && len <= 64 && rd(0x0003, b, len) && point && b[4] <= 0x0A && (len - 4) % 6 == 0) {
                const uint8_t weight = b[8];
                _x = (int16_t)(((b[7] & 0xF0) << 4) | b[5]);
                _y = (int16_t)(((b[7] & 0x0F) << 8) | b[6]);
                _down = weight != 0;
                _lastAt = now;
                got = true;
            }
            // HDP done check: 0x82 = clear INT, 0x00 = read the rest, then check again
            for (int i = 0; i < 4; i++) {
                uint8_t h[8];
                if (!rd(0xFC02, h, 8)) break;
                if (h[5] == 0x82) {
                    cmd(0x02, 0x00, 0x01, 0x00);
                    break;
                }
                if (h[5] != 0x00) break;
                const uint16_t more = (uint16_t)(h[2] | h[3] << 8);
                if (more < 1 || more > 64 || !rd(0x0003, b, more)) break;
            }
            if (got) {
                x = (int16_t)constrain((int)_x, 0, 411);
                y = (int16_t)constrain((int)_y, 0, 411);
                return _down;
            }
            return false;
        }
        if (cpuRun && aux) cmd(0x02, 0x00, 0x01, 0x00);
        _down = false;
        return false;
    }

    bool ok() const { return _ok; }

private:
    I2cBus* _bus = nullptr;
    bool _ok = false;
    bool _down = false;
    int16_t _x = 0, _y = 0;
    uint32_t _lastAt = 0, _quietUntil = 0;

    bool rd(uint16_t reg, uint8_t* buf, size_t len) {
        const uint8_t a[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF)};
        if (!_bus->writeBytes(kAddress, a, 2)) return false;
        delayMicroseconds(200);  // as Espressif's driver: the address, 200 us, then the read
        const bool ok = _bus->readBytes(kAddress, buf, len);
        delayMicroseconds(200);
        return ok;
    }
    void cmd(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
        const uint8_t w[4] = {a, b, c, d};
        _bus->writeBytes(kAddress, w, 4);
        delayMicroseconds(200);
    }
};
