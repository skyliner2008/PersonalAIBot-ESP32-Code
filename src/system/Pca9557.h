/**
 * @file Pca9557.h
 * @brief PCA9557 8-bit I/O expander - the Zhengchen AI camera board's (T259)
 * @see wiki/30-Zhengchen-Camera-and-CHD-Box.md
 *
 * xiaozhi-esp32's zhengchen-cam board file: P0 = the screen's CS (low = selected), P1 = the speaker amplifier
 * (high = on), P2 = the camera's power-down (low = camera on). P3-P7 stay inputs (configuration 0xF8).
 * Registers: 0x01 output port, 0x03 configuration (1 = input).
 */

#pragma once

#include <Arduino.h>

#include "I2cBus.h"

class Pca9557 {
public:
    static constexpr uint8_t kLcdCs = 0x01;     // low = the screen listens
    static constexpr uint8_t kAmp = 0x02;       // high = speaker amplifier on
    static constexpr uint8_t kCamOff = 0x04;    // high = camera powered down

    /** Outputs first (no glitch on the lines), then P0-P2 as outputs. False = no answer at addr. */
    bool begin(I2cBus* bus, uint8_t addr, uint8_t outputs) {
        _bus = bus;
        _addr = addr;
        _out = outputs;
        _ok = _bus && _bus->writeReg(_addr, 0x01, _out) && _bus->writeReg(_addr, 0x03, 0xF8);
        Serial.printf("[Expander] PCA9557 at 0x%02X %s (outputs 0x%02X)\n", _addr, _ok ? "ok" : "NOT found", _out);
        return _ok;
    }

    bool set(uint8_t mask, bool high) {
        _out = high ? (uint8_t)(_out | mask) : (uint8_t)(_out & ~mask);
        return _ok && _bus->writeReg(_addr, 0x01, _out);
    }

    bool ok() const { return _ok; }
    uint8_t outputs() const { return _out; }

private:
    I2cBus* _bus = nullptr;
    uint8_t _addr = 0;
    uint8_t _out = 0;
    bool _ok = false;
};
