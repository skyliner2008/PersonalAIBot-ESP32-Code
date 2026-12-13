/**
 * @file ES7210.h
 * @brief ES7210 4-channel microphone ADC (I2C control, I2S slave, TDM) - Waveshare ESP32-S3-Touch-LCD-1.54 (T230)
 * @see wiki/27-Waveshare-S3-LCD-1.54.md
 *
 * Register sequence after Espressif's esp_codec_dev "es7210" device (Apache-2.0, (c) 2023 Espressif Systems), as
 * xiaozhi's BoxAudioCodec runs it on this board: slave mode, all four inputs on, 16-bit I2S with 1xFS TDM
 * (slot order MIC1, MIC3, MIC2, MIC4). MIC1 is the microphone, MIC3 the speaker loopback (the echo reference).
 * MCLK = 256 fs from the ESP32 (MAINCLK 0xC1: the chip's DLL / doubler make its own ADC clock).
 */

#pragma once

#include <stdint.h>

#include "../system/I2cBus.h"
#include "pins_config.h"

#ifndef ES7210_I2C_ADDR
#define ES7210_I2C_ADDR 0x40  // AD0 / AD1 low (T259: the Zhengchen camera board's is at 0x41)
#endif

class ES7210 {
public:
    static constexpr uint8_t kAddress = ES7210_I2C_ADDR;

    /** Reset and start all four ADCs (I2S clocks must already run). gainDb applies to every input. */
    bool begin(I2cBus* bus, float gainDb = 30.0f);

    /** PGA gain of one input (1-4) in dB: 0-33 in 3 dB steps, then 34.5 / 36 / 37.5. */
    bool setGain(uint8_t mic, float db);
    /** The microphone (MIC1) gain from the ES8311-style step 0-7 (x6 dB, capped at 37.5 dB). */
    bool setMicGainStep(uint8_t step) { return setGain(1, step * 6.0f); }

    /** Power down all four ADCs and clocks (before deep sleep / power off). */
    void sleep();

    bool ready() const { return _ready; }

    bool write(uint8_t reg, uint8_t value);
    uint8_t read(uint8_t reg);

private:
    I2cBus* _bus = nullptr;
    bool _ready = false;
    float _gainDb[4] = {30, 30, 30, 30};

    bool update(uint8_t reg, uint8_t mask, uint8_t value);
    bool selectMics();
    static uint8_t gainCode(float db);
};
