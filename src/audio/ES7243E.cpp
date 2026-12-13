/**
 * @file ES7243E.cpp
 * @brief ES7243E initialisation (T233) - the register sequences of Espressif's esp_codec_dev es7243e device
 *        (SPDX-License-Identifier: Apache-2.0, (c) 2022-2023 Espressif Systems (Shanghai) CO LTD)
 */

#include "ES7243E.h"

#include <Arduino.h>

namespace {
// es7243e_open(): slave mode, SCLK = MCLK / 4, LRCK = MCLK / 256, PGA +30 dB
constexpr uint8_t kOpen[][2] = {
    {0x01, 0x3A}, {0x00, 0x80}, {0xF9, 0x00}, {0x04, 0x02}, {0x04, 0x01}, {0xF9, 0x01}, {0x00, 0x1E}, {0x01, 0x00},
    {0x02, 0x00}, {0x03, 0x20}, {0x04, 0x01}, {0x0D, 0x00}, {0x05, 0x00}, {0x06, 0x03}, {0x07, 0x00}, {0x08, 0xFF},
    {0x09, 0xCA}, {0x0A, 0x85}, {0x0B, 0x00}, {0x0E, 0xBF}, {0x0F, 0x80}, {0x14, 0x0C}, {0x15, 0x0C}, {0x17, 0x02},
    {0x18, 0x26}, {0x19, 0x77}, {0x1A, 0xF4}, {0x1B, 0x66}, {0x1C, 0x44}, {0x1E, 0x00}, {0x1F, 0x0C}, {0x20, 0x1A},
    {0x21, 0x1A}, {0x00, 0x80}, {0x01, 0x3A}, {0x16, 0x3F}, {0x16, 0x00},
};
// es7243e_adc_enable(true)
constexpr uint8_t kEnable[][2] = {
    {0xF9, 0x00}, {0x04, 0x01}, {0x17, 0x01}, {0x20, 0x10}, {0x21, 0x10}, {0x00, 0x80}, {0x01, 0x3A}, {0x16, 0x3F},
    {0x16, 0x00},
};
// es7243e_adc_enable(false)
constexpr uint8_t kDisable[][2] = {
    {0x04, 0x02}, {0x04, 0x01}, {0xF7, 0x30}, {0xF9, 0x01}, {0x16, 0xFF}, {0x17, 0x00}, {0x01, 0x38},
    {0x20, 0x00}, {0x21, 0x00}, {0x00, 0x00}, {0x00, 0x1E}, {0x01, 0x30}, {0x01, 0x00},
};

uint8_t gainCode(float db) {  // get_db_reg()
    db += 0.5f;
    if (db <= 33.0f) return (uint8_t)((uint8_t)db / 3);
    if (db < 36.0f) return 12;
    if (db < 37.0f) return 13;
    return 14;
}
}  // namespace

bool ES7243E::write(uint8_t reg, uint8_t value) { return _bus && _bus->writeReg(kAddress, reg, value); }

uint8_t ES7243E::read(uint8_t reg) {
    uint8_t v = 0;
    if (_bus) _bus->readReg(kAddress, reg, v);
    return v;
}

bool ES7243E::writeList(const uint8_t (*list)[2], size_t n) {
    bool ok = true;
    for (size_t i = 0; i < n; i++) ok &= write(list[i][0], list[i][1]);
    return ok;
}

bool ES7243E::begin(I2cBus* bus, float gainDb) {
    _bus = bus;
    _ready = false;
    if (!_bus || !_bus->probe(kAddress)) {
        Serial.printf("[ES7243E] not found at 0x%02X\n", kAddress);
        return false;
    }
    const bool ok = writeList(kOpen, sizeof(kOpen) / 2) && writeList(kEnable, sizeof(kEnable) / 2) && setGain(gainDb);
    _ready = ok;
    Serial.printf("[ES7243E] %s (gain %.1f dB)\n", ok ? "ready" : "init FAILED", gainDb);
    return ok;
}

bool ES7243E::setGain(float db) {
    const uint8_t v = (uint8_t)(0x10 | gainCode(db));
    return write(0x20, v) && write(0x21, v);
}

void ES7243E::sleep() {
    if (_bus) writeList(kDisable, sizeof(kDisable) / 2);
    _ready = false;
}
