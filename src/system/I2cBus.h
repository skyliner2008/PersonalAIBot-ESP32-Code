/**
 * @file I2cBus.h
 * @brief Mutex-protected access to the shared I2C bus (SDA=16, SCL=15)
 * @see wiki/01-Hardware-ES3C28P-Pinout.md
 *
 * FT6336G touch (0x38) and ES8311 codec (0x18) share one bus and are used
 * from different FreeRTOS tasks. Everything goes through Arduino `Wire`
 * (a single driver owns the peripheral) and this mutex.
 */

#pragma once

#include <Arduino.h>
#include <Wire.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

class I2cBus {
public:
    /** T233 (SenseCAP Watcher): a second bus (the touch on I2C1) passes &Wire1; every other board uses Wire. */
    bool begin(int sda, int scl, uint32_t freq, TwoWire* wire = &Wire) {
        _w = wire;
        _mutex = xSemaphoreCreateMutex();
        return _mutex && _w->begin(sda, scl, freq);
    }

    bool probe(uint8_t addr) {
        Lock lock(_mutex);
        if (!lock.ok) return false;
        _w->beginTransmission(addr);
        return _w->endTransmission() == 0;
    }

    bool writeReg(uint8_t addr, uint8_t reg, uint8_t value) {
        Lock lock(_mutex);
        if (!lock.ok) return false;
        _w->beginTransmission(addr);
        _w->write(reg);
        _w->write(value);
        return _w->endTransmission() == 0;
    }

    bool readRegs(uint8_t addr, uint8_t reg, uint8_t* buf, size_t len) {
        Lock lock(_mutex);
        if (!lock.ok) return false;
        _w->beginTransmission(addr);
        _w->write(reg);
        if (_w->endTransmission(false) != 0) return false;
        if (_w->requestFrom(addr, (uint8_t)len) != len) return false;
        for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)_w->read();
        return true;
    }

    bool readReg(uint8_t addr, uint8_t reg, uint8_t& value) { return readRegs(addr, reg, &value, 1); }

    /** 16-bit register address, high byte first (T205: the ES3C35P's ST77922 touch controller). */
    bool readRegs16(uint8_t addr, uint16_t reg, uint8_t* buf, size_t len) {
        Lock lock(_mutex);
        if (!lock.ok) return false;
        _w->beginTransmission(addr);
        _w->write((uint8_t)(reg >> 8));
        _w->write((uint8_t)(reg & 0xFF));
        if (_w->endTransmission(false) != 0) return false;
        if (_w->requestFrom(addr, (uint8_t)len) != len) return false;
        for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)_w->read();
        return true;
    }

    /**
     * T221: a command (any length) then a read, with a STOP between - the AXS15231B touch controller (JC3248W535)
     * takes an 11-byte read command and answers 8 bytes (as Espressif's esp_lcd_touch_axs15231b / Arduino drivers).
     */
    bool writeThenRead(uint8_t addr, const uint8_t* cmd, size_t cmdLen, uint8_t* buf, size_t len) {
        Lock lock(_mutex);
        if (!lock.ok) return false;
        _w->beginTransmission(addr);
        _w->write(cmd, cmdLen);
        if (_w->endTransmission() != 0) return false;
        if (_w->requestFrom(addr, (uint8_t)len) != len) return false;
        for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)_w->read();
        return true;
    }

    /** T233: a write of any length (the SPD2010 touch takes raw 4-byte commands, no register byte). */
    bool writeBytes(uint8_t addr, const uint8_t* data, size_t len) {
        Lock lock(_mutex);
        if (!lock.ok) return false;
        _w->beginTransmission(addr);
        _w->write(data, len);
        return _w->endTransmission() == 0;
    }

    /** T233: a plain read (after a separate address write). */
    bool readBytes(uint8_t addr, uint8_t* buf, size_t len) {
        Lock lock(_mutex);
        if (!lock.ok) return false;
        if (_w->requestFrom(addr, (uint8_t)len) != len) return false;
        for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)_w->read();
        return true;
    }

private:
    TwoWire* _w = &Wire;
    SemaphoreHandle_t _mutex = nullptr;

    struct Lock {
        SemaphoreHandle_t m;
        bool ok;
        explicit Lock(SemaphoreHandle_t mutex)
            : m(mutex), ok(mutex && xSemaphoreTake(mutex, pdMS_TO_TICKS(100)) == pdTRUE) {}
        ~Lock() {
            if (ok) xSemaphoreGive(m);
        }
    };
};
