/**
 * @file TouchCST816.h
 * @brief CST816S capacitive touch (I2C 0x15) on the shared I2C bus - Waveshare ESP32-S3-Touch-LCD-1.54 (T230)
 * @see wiki/27-Waveshare-S3-LCD-1.54.md
 *
 * Registers (Hynitron CST816S, as the vendor examples read them): 0x02 finger count, 0x03 [7:6] event, [3:0] x high,
 * 0x04 x low, 0x05 [3:0] y high, 0x06 y low; 0xA7 chip id; 0xFE non-zero = no auto sleep.
 *
 * The controller sleeps a few seconds after the last touch and then does not answer on I2C until a finger wakes it
 * (the Flasher's board scan saw it missing) - auto sleep is turned off right after its reset, and a read that gets
 * no answer is simply "no finger".
 *
 * read() returns the panel's own coordinates (0-239 both ways, rotation 0); UiManager::mapTouch() turns them into
 * UI coordinates for the way the picture is shown (the face 1:1, the other screens at 3:4, the IMU's quarter turns).
 */

#pragma once

#include <Arduino.h>

#include "../system/I2cBus.h"

class TouchCST816 {
public:
    static constexpr uint8_t kAddress = 0x15;

    /** @param pollIfSilent false = no answer after the reset means no touch panel (T244: the Spotpear 1.54 comes with
     *  and without one) - read() then never touches the bus */
    bool begin(I2cBus* bus, int rstPin, int intPin, bool pollIfSilent = true) {
        _bus = bus;
        if (rstPin >= 0) {
            pinMode(rstPin, OUTPUT);
            digitalWrite(rstPin, LOW);
            delay(10);
            digitalWrite(rstPin, HIGH);
            delay(60);  // the controller's boot
        }
        if (intPin >= 0) pinMode(intPin, INPUT_PULLUP);
        uint8_t id = 0;
        bool answered = false;
        for (int i = 0; _bus && i < (pollIfSilent ? 1 : 2) && !answered; i++) {  // a slow boot: one more try
            if (i) delay(50);
            answered = _bus->readRegs(kAddress, 0xA7, &id, 1);
        }
        if (answered) _bus->writeReg(kAddress, 0xFE, 0x01);  // stay awake
        _found = answered;
        // asleep already (no ACK): still poll - a touch wakes it, and read() takes a missing answer as no finger
        _ok = _bus != nullptr && (answered || pollIfSilent);
        Serial.printf("[Touch] CST816 (0x15) id 0x%02X %s\n", id,
                      answered ? "found" : (pollIfSilent ? "not answering yet (asleep?)" : "not fitted - no touch"));
        return _ok;
    }

    /** It answered after its reset (a panel without touch never does). */
    bool found() const { return _found; }

    /** Poll the controller. Returns true while a finger is on the panel (panel coordinates 0-239). */
    bool read(int16_t& x, int16_t& y) {
        if (!_ok) return false;
        uint8_t d[5];
        if (!_bus->readRegs(kAddress, 0x02, d, sizeof(d))) return false;
        const uint8_t points = d[0] & 0x0F;
        if (points == 0 || points > 2) return false;
        x = (int16_t)constrain((int)(((d[1] & 0x0F) << 8) | d[2]), 0, 239);
        y = (int16_t)constrain((int)(((d[3] & 0x0F) << 8) | d[4]), 0, 239);
        return true;
    }

    bool ok() const { return _ok; }

    /** Re-enable auto-sleep and put the touch controller into deep sleep (before power off / USB deep sleep). */
    void sleep() {
        if (!_ok || !_bus) return;
        _bus->writeReg(kAddress, 0xFE, 0x00);  // auto-sleep back on
        _bus->writeReg(kAddress, 0xE5, 0x03);  // deep sleep mode (wakes on RST at next boot)
    }

private:
    I2cBus* _bus = nullptr;
    bool _ok = false;
    bool _found = false;
};
