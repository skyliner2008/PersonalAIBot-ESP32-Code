/**
 * @file ES7243E.h
 * @brief ES7243E stereo microphone ADC (I2C 0x14, I2S slave) - Seeed SenseCAP Watcher (T233, wiki 28)
 *
 * Register sequences of Espressif's esp_codec_dev "es7243e" device (Apache-2.0, (c) 2022-2023 Espressif Systems):
 * open (slave mode, MCLK = 256 fs from the ESP32, 16-bit I2S, PGA +30 dB), enable, disable. xiaozhi's watcher runs
 * it at +27 dB and reads the microphone from the RIGHT slot of a 16-bit stereo I2S frame.
 */

#pragma once

#include <stdint.h>

#include "../system/I2cBus.h"

class ES7243E {
public:
    static constexpr uint8_t kAddress = 0x14;

    /** Open + enable (I2S clocks must already run). */
    bool begin(I2cBus* bus, float gainDb = 27.0f);

    /** PGA gain in dB: 0-33 in 3 dB steps, then 34.5 / 36 / 37.5 (both inputs). */
    bool setGain(float db);
    /** From the ES8311-style step 0-7 (x6 dB, capped at 37.5 dB). */
    bool setMicGainStep(uint8_t step) { return setGain(step * 6.0f); }

    /** The disable sequence (before deep sleep / power off). */
    void sleep();

    bool ready() const { return _ready; }

    bool write(uint8_t reg, uint8_t value);
    uint8_t read(uint8_t reg);

private:
    I2cBus* _bus = nullptr;
    bool _ready = false;

    bool writeList(const uint8_t (*list)[2], size_t n);
};
