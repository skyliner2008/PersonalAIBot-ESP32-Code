/**
 * @file ES7210.cpp
 * @brief ES7210 initialisation (T230) - the register sequence of Espressif's esp_codec_dev es7210 device
 *        (Apache-2.0, (c) 2023 Espressif Systems) for slave mode, 4 inputs, 16-bit I2S, 1xFS TDM
 */

#include "ES7210.h"

#include <Arduino.h>

namespace {
constexpr uint8_t REG00_RESET = 0x00;
constexpr uint8_t REG01_CLOCK_OFF = 0x01;
constexpr uint8_t REG02_MAINCLK = 0x02;
constexpr uint8_t REG06_POWER_DOWN = 0x06;
constexpr uint8_t REG07_OSR = 0x07;
constexpr uint8_t REG08_MODE_CONFIG = 0x08;
constexpr uint8_t REG09_TIME_CONTROL0 = 0x09;
constexpr uint8_t REG0A_TIME_CONTROL1 = 0x0A;
constexpr uint8_t REG11_SDP_INTERFACE1 = 0x11;
constexpr uint8_t REG12_SDP_INTERFACE2 = 0x12;
constexpr uint8_t REG20_ADC34_HPF2 = 0x20;
constexpr uint8_t REG21_ADC34_HPF1 = 0x21;
constexpr uint8_t REG22_ADC12_HPF1 = 0x22;
constexpr uint8_t REG23_ADC12_HPF2 = 0x23;
constexpr uint8_t REG40_ANALOG = 0x40;
constexpr uint8_t REG41_MIC12_BIAS = 0x41;
constexpr uint8_t REG42_MIC34_BIAS = 0x42;
constexpr uint8_t REG43_MIC1_GAIN = 0x43;  // 0x44-0x46: MIC2-4
constexpr uint8_t REG47_MIC1_POWER = 0x47; // 0x48-0x4A: MIC2-4
constexpr uint8_t REG4B_MIC12_POWER = 0x4B;
constexpr uint8_t REG4C_MIC34_POWER = 0x4C;
}  // namespace

bool ES7210::write(uint8_t reg, uint8_t value) { return _bus && _bus->writeReg(kAddress, reg, value); }

uint8_t ES7210::read(uint8_t reg) {
    uint8_t v = 0;
    if (_bus) _bus->readReg(kAddress, reg, v);
    return v;
}

bool ES7210::update(uint8_t reg, uint8_t mask, uint8_t value) {
    uint8_t v = 0;
    if (!_bus || !_bus->readReg(kAddress, reg, v)) return false;
    return write(reg, (uint8_t)((v & ~mask) | (value & mask)));
}

uint8_t ES7210::gainCode(float db) {
    db += 0.5f;
    if (db < 33.0f) return db < 3.0f ? 0 : (uint8_t)(db / 3.0f);  // 0-11: 0-33 dB
    if (db < 34.5f) return 10;                                    // 30 dB (as Espressif's table)
    if (db < 36.0f) return 12;                                    // 34.5 dB
    if (db < 37.0f) return 13;                                    // 36 dB
    return 14;                                                    // 37.5 dB
}

bool ES7210::selectMics() {
    bool ok = true;
    for (uint8_t i = 0; i < 4; i++) ok &= update(REG43_MIC1_GAIN + i, 0x10, 0x00);
    ok &= write(REG4B_MIC12_POWER, 0xFF);
    ok &= write(REG4C_MIC34_POWER, 0xFF);
    for (uint8_t i = 0; i < 4; i++) {
        ok &= update(REG01_CLOCK_OFF, i < 2 ? 0x0B : 0x15, 0x00);
        ok &= write(i < 2 ? REG4B_MIC12_POWER : REG4C_MIC34_POWER, 0x00);
        ok &= update(REG43_MIC1_GAIN + i, 0x10, 0x10);
        ok &= update(REG43_MIC1_GAIN + i, 0x0F, gainCode(_gainDb[i]));
    }
    ok &= write(REG12_SDP_INTERFACE2, 0x02);  // 4 inputs = 1xFS TDM
    return ok;
}

bool ES7210::begin(I2cBus* bus, float gainDb) {
    _bus = bus;
    _ready = false;
    for (float& g : _gainDb) g = gainDb;
    if (!_bus || !_bus->probe(kAddress)) {
        Serial.printf("[ES7210] not found at 0x%02X\n", kAddress);
        return false;
    }
    bool ok = true;
    // open: reset, clocks off, power-up timing, high-pass filters, slave mode, analog + bias 2.87 V
    ok &= write(REG00_RESET, 0xFF);
    ok &= write(REG00_RESET, 0x41);
    ok &= write(REG01_CLOCK_OFF, 0x3F);
    ok &= write(REG09_TIME_CONTROL0, 0x30);
    ok &= write(REG0A_TIME_CONTROL1, 0x30);
    ok &= write(REG23_ADC12_HPF2, 0x2A);
    ok &= write(REG22_ADC12_HPF1, 0x0A);
    ok &= write(REG20_ADC34_HPF2, 0x0A);
    ok &= write(REG21_ADC34_HPF1, 0x2A);
    ok &= update(REG08_MODE_CONFIG, 0x01, 0x00);  // I2S slave
    ok &= write(REG40_ANALOG, 0x43);
    ok &= write(REG41_MIC12_BIAS, 0x70);
    ok &= write(REG42_MIC34_BIAS, 0x70);
    ok &= write(REG07_OSR, 0x20);
    ok &= write(REG02_MAINCLK, 0xC1);
    ok &= selectMics();
    const uint8_t clockOff = read(REG01_CLOCK_OFF);
    // format: 16-bit, standard I2S
    ok &= update(REG11_SDP_INTERFACE1, 0xE0, 0x60);
    ok &= update(REG11_SDP_INTERFACE1, 0x03, 0x00);
    // start
    ok &= write(REG01_CLOCK_OFF, clockOff);
    ok &= write(REG06_POWER_DOWN, 0x00);
    ok &= write(REG40_ANALOG, 0x43);
    for (uint8_t i = 0; i < 4; i++) ok &= write(REG47_MIC1_POWER + i, 0x08);
    ok &= selectMics();
    ok &= write(REG40_ANALOG, 0x43);
    ok &= write(REG00_RESET, 0x71);
    ok &= write(REG00_RESET, 0x41);
    _ready = ok;
    Serial.printf("[ES7210] %s: 4 inputs, TDM, %.1f dB\n", ok ? "ready" : "init FAILED", (double)gainDb);
    return ok;
}

bool ES7210::setGain(uint8_t mic, float db) {
    if (mic < 1 || mic > 4) return false;
    _gainDb[mic - 1] = db;
    return update(REG43_MIC1_GAIN + mic - 1, 0x0F, gainCode(db));
}

void ES7210::sleep() {
    if (!_bus || !_ready) return;
    write(REG4B_MIC12_POWER, 0xFF);
    write(REG4C_MIC34_POWER, 0xFF);
    write(REG06_POWER_DOWN, 0xFF);
    write(REG01_CLOCK_OFF, 0x3F);
    _ready = false;
}
