/**
 * @file Qmi8658.h
 * @brief QMI8658 6-axis IMU (accelerometer + gyroscope) on the shared I2C bus - Waveshare 1.54 (T230)
 * @see wiki/27-Waveshare-S3-LCD-1.54.md
 *
 * Registers (QST QMI8658 datasheet): 0x00 WHO_AM_I = 0x05, 0x02 CTRL1 (bit 6 address auto-increment, bit 5 big
 * endian), 0x03 CTRL2 accel [6:4] range [3:0] ODR, 0x04 CTRL3 gyro, 0x06 CTRL5 low-pass, 0x08 CTRL7 bit 0 accel on,
 * bit 1 gyro on; 0x33 temperature, 0x35-0x40 AX..GZ (little endian); 0x60 RESET (0xB0 = soft reset).
 * Accelerometer +-4 g (8192 LSB/g), gyroscope +-512 dps (64 LSB/dps), both at ~112 Hz (polled at ~50 Hz).
 */

#pragma once

#include <Arduino.h>

#include "I2cBus.h"

class Qmi8658 {
public:
    static constexpr uint8_t kWhoAmI = 0x05;

    bool begin(I2cBus* bus, uint8_t addr) {
        _bus = bus;
        _addr = addr;
        _ok = false;
        uint8_t id = 0;
        if (!_bus || !_bus->readReg(_addr, 0x00, id) || id != kWhoAmI) {
            Serial.printf("[IMU] QMI8658 not found at 0x%02X (id 0x%02X)\n", _addr, id);
            return false;
        }
        _bus->writeReg(_addr, 0x60, 0xB0);  // soft reset
        delay(15);
        bool ok = _bus->writeReg(_addr, 0x02, 0x40);  // auto-increment, little endian
        ok &= _bus->writeReg(_addr, 0x03, 0x16);      // accel +-4 g, ~112 Hz
        ok &= _bus->writeReg(_addr, 0x04, 0x56);      // gyro +-512 dps, ~112 Hz
        ok &= _bus->writeReg(_addr, 0x06, 0x11);      // low-pass on both (2.66 % of ODR)
        ok &= _bus->writeReg(_addr, 0x08, 0x03);      // accel + gyro on
        _ok = ok;
        Serial.printf("[IMU] QMI8658 (0x%02X) %s\n", _addr, ok ? "ready" : "config FAILED");
        return ok;
    }

    /** Accelerometer in g, gyroscope in degrees / s (sensor axes). */
    bool read(float& ax, float& ay, float& az, float& gx, float& gy, float& gz) {
        if (!_ok) return false;
        uint8_t d[12];
        if (!_bus->readRegs(_addr, 0x35, d, sizeof(d))) return false;
        auto v = [&](int i) { return (int16_t)(d[2 * i] | (d[2 * i + 1] << 8)); };
        ax = v(0) / 8192.0f;
        ay = v(1) / 8192.0f;
        az = v(2) / 8192.0f;
        gx = v(3) / 64.0f;
        gy = v(4) / 64.0f;
        gz = v(5) / 64.0f;
        return true;
    }

    float temperature() {
        uint8_t d[2];
        if (!_ok || !_bus->readRegs(_addr, 0x33, d, 2)) return NAN;
        return (int16_t)(d[0] | (d[1] << 8)) / 256.0f;
    }

    bool ok() const { return _ok; }

    /** Disable accelerometer and gyroscope (low-power standby before deep sleep / power off). */
    void sleep() {
        if (!_ok || !_bus) return;
        _bus->writeReg(_addr, 0x08, 0x00);  // CTRL7: accel + gyro off
        _ok = false;
    }

private:
    I2cBus* _bus = nullptr;
    uint8_t _addr = 0x6B;
    bool _ok = false;
};
