/**
 * @file Tca9555.h
 * @brief TCA9555 16-bit I/O expander of the SenseCAP Watcher (T233, wiki 28): every power rail, the knob's button,
 *        the charger status, the SD card detect
 *
 * Pin map and power-up order from xiaozhi-esp32 board "sensecap-watcher" (config.h / InitializeExpander):
 *   P0.0 CHRG_DET (charging, LOW)   P0.1 STDBY_DET   P0.2 VBUS_IN_DET   P0.3 knob button (LOW = pressed)
 *   P0.4 SD card detect   P0.5 touch INT   P0.6 Himax SYNC   P0.7 Himax RESET           (port 0: inputs)
 *   P1.0 SD power  P1.1 LCD power  P1.2 SYSTEM power  P1.3 Himax power  P1.4 speaker amplifier  P1.5 BAT_DET (input)
 *   P1.6 Grove power  P1.7 battery divider                                             (port 1: outputs but P1.5)
 * Registers: 0 / 1 input, 2 / 3 output, 4 / 5 polarity, 6 / 7 direction (1 = input).
 * xiaozhi first drives every output LOW (SYSTEM too) and then raises SYSTEM; here SYSTEM is set in the output
 * register before the pins become outputs, so the system rail never drops (on battery it holds the board on).
 */

#pragma once

#include <Arduino.h>

#include "I2cBus.h"

class Tca9555 {
public:
    // port 1 (outputs)
    static constexpr uint8_t kSdPower = 0x01, kLcdPower = 0x02, kSystem = 0x04, kAiChip = 0x08, kCodecPa = 0x10,
                             kBatDet = 0x20, kGrove = 0x40, kBatAdc = 0x80;
    static constexpr uint8_t kStartUp = kSdPower | kLcdPower | kSystem | kAiChip | kCodecPa | kGrove | kBatAdc;
    // port 0 (inputs)
    static constexpr uint8_t kCharging = 0x01, kStandby = 0x02, kVbus = 0x04, kKnobButton = 0x08, kSdDetect = 0x10,
                             kTouchInt = 0x20;

    /** Find the chip, switch the rails on in xiaozhi's order (SYSTEM, 100 ms, the rest, 50 ms). */
    bool begin(I2cBus* bus, uint8_t addr) {
        _bus = bus;
        _addr = addr;
        _ok = _bus && _bus->probe(_addr);
        if (!_ok) {
            Serial.printf("[Expander] TCA9555 not found at 0x%02X - screen, sound and SD stay unpowered\n", _addr);
            return false;
        }
        _out = kSystem;
        _ok = _bus->writeReg(_addr, 0x03, _out) && _bus->writeReg(_addr, 0x02, 0x00) &&
              _bus->writeReg(_addr, 0x06, 0xFF) && _bus->writeReg(_addr, 0x07, kBatDet);
        delay(100);
        _ok = _ok && setOutputs(kStartUp);
        delay(50);
        readInputs();
        Serial.printf("[Expander] TCA9555 0x%02X %s: rails 0x%02X, inputs 0x%02X%02X\n", _addr, _ok ? "ok" : "FAILED",
                      _out, _in1, _in0);
        return _ok;
    }

    bool setOutputs(uint8_t value) {
        _out = value;
        return _ok && _bus->writeReg(_addr, 0x03, _out);
    }
    bool set(uint8_t mask, bool on) { return setOutputs(on ? (_out | mask) : (_out & ~mask)); }
    uint8_t outputs() const { return _out; }

    /** Both input ports (also clears the INT line). Call from one task only (the UI task). */
    bool readInputs() {
        uint8_t b[2];
        if (!_ok || !_bus->readRegs(_addr, 0x00, b, 2)) return false;
        _in0 = b[0];
        _in1 = b[1];
        return true;
    }
    uint8_t in0() const { return _in0; }
    uint8_t in1() const { return _in1; }

    bool knobPressed() const { return _ok && !(_in0 & kKnobButton); }
    bool charging() const { return _ok && !(_in0 & kCharging); }
    // T235: VBUS_IN_DET is LOW with USB in - a customer's board read 0xD9 on port 0 over USB (xiaozhi: "charging" =
    // VBUS_IN_DET == 0); CHRG / STDBY are the charger's open-drain LOW outputs (there 1 / 0 = full, standing by)
    bool usbPower() const { return _ok && !(_in0 & kVbus); }
    bool ok() const { return _ok; }

private:
    I2cBus* _bus = nullptr;
    uint8_t _addr = 0x21;
    bool _ok = false;
    uint8_t _out = 0, _in0 = 0xFF, _in1 = 0xFF;
};
