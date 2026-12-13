/**
 * @file LGFX_ES3C35P.hpp
 * @brief LovyanGFX configuration for the LCDWIKI ES3C35P board (T205, wiki 25)
 *
 * Display: ST77922 3.5" 320x480 IPS over QSPI (CS 10, SCK 12, D0-D3 11/13/14/9, backlight 41, reset = EN).
 *
 * The ST77922 speaks the same QSPI framing as LovyanGFX's Panel_ST77916 (commands on one line as
 * 0x02 00 <cmd> 00, pixels as 0x32 00 2C 00 + four lines), so Panel_ST77922 is that panel with this glass's
 * vendor init table and size. Two things it does differently:
 *   - init(): Panel_ST77916::getInitCommands() is not virtual in LovyanGFX 1.2.33, so init() is replaced;
 *   - setInvert(): this IPS glass needs INVON for normal colours; Panel_ST77916 sends INVON / INVOFF as asked,
 *     so the user's "invert" setting is applied on top of cfg.invert here.
 * The panel cannot swap X/Y (no MADCTL MV - xiaozhi-esp32 asserts this too): it stays at rotation 0 (portrait)
 * and UiManager::present() rotates + scales the 320x240 UI itself. Write windows must start at an even column
 * with an even width (columns are written in pairs); present() always writes whole 320-pixel rows.
 *
 * Vendor init table: from "ES3C35P" LovyanGFX port, Copyright (c) 2026 Jason Bolbach, MIT License
 * (github.com/JasonBolbach/ES3C35P), which took it from the LCDWIKI example; SWRESET added in front because
 * a software restart of the ESP32 does not reset the panel (its reset is the EN pin).
 *
 * Touch (ST77922 built-in controller, I2C 0x55) is read through I2cBus like the ES3C28P's FT6336 - see
 * TouchST77922.h - so the touch and the ES8311 share one I2C driver and one mutex.
 *
 * ---- License notice for the vendor init table (kInit) ----
 * MIT License
 * Copyright (c) 2026 Jason Bolbach
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
 * documentation files (the "Software"), to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and
 * to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of
 * the Software.
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO
 * THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#pragma once

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "pins_config.h"

namespace lgfx {
inline namespace v1 {

struct Panel_ST77922 : public Panel_ST77916 {
    Panel_ST77922() {
        _cfg.panel_width = _cfg.memory_width = 320;
        _cfg.panel_height = _cfg.memory_height = 480;
        _cfg.dummy_read_pixel = 8;
    }

    bool init(bool use_reset) override {
        if (!Panel_Device::init(use_reset)) return false;
        command_list(kInit);
        update_madctl();
        setColorDepth(rgb565_2Byte);  // COLMOD 0x55
        // LGFXBase::init_impl() then calls invertDisplay(getInvert()): "not inverted" for the user = INVON here
        _invert = false;
        return true;
    }

    void setInvert(bool invert) override {
        Panel_ST77916::setInvert(invert != _cfg.invert);
        _invert = invert;
    }

private:
    static constexpr uint8_t D = CMD_INIT_DELAY;
    // {cmd, n (| D), n data bytes, (delay ms if D)} ... 0xFF 0xFF
    static constexpr uint8_t kInit[] = {
        0x01, 0 | D, 120,  // SWRESET (the panel keeps its state across an ESP32 software restart)
        0xF1, 1, 0x00,
        0x60, 3, 0x00, 0x00, 0x00,
        0x65, 1, 0x80,
        0x79, 1, 0x06,
        0x7B, 3, 0x00, 0x08, 0x08,
        0x80, 11, 0x55, 0x62, 0x2F, 0x17, 0xF0, 0x52, 0x70, 0xD2, 0x52, 0x62, 0xEA,
        0x81, 4, 0x26, 0x52, 0x72, 0x27,
        0x84, 2, 0x92, 0x25,
        0x87, 6, 0x10, 0x10, 0x58, 0x00, 0x02, 0x3A,
        0x88, 15, 0x00, 0x00, 0x2C, 0x10, 0x04, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x06,
        0x89, 3, 0x00, 0x00, 0x00,
        0x8A, 11, 0x13, 0x00, 0x2C, 0x00, 0x00, 0x2C, 0x10, 0x10, 0x00, 0x3E, 0x19,
        0x8B, 9, 0x15, 0xB1, 0xB1, 0x44, 0x96, 0x2C, 0x10, 0x97, 0x8E,
        0x8C, 13, 0x1D, 0xB1, 0xB1, 0x44, 0x96, 0x2C, 0x10, 0x50, 0x0F, 0x01, 0xC5, 0x12, 0x09,
        0x8D, 1, 0x0C,
        0x8E, 6, 0x33, 0x01, 0x0C, 0x13, 0x01, 0x01,
        0xB3, 2, 0x00, 0x30,
        0xF1, 1, 0x00,
        0x71, 1, 0xD0,
        0x66, 2, 0x02, 0x3F,
        0xBE, 3, 0x26, 0x00, 0x9D,
        0x70, 12, 0x01, 0xA0, 0x11, 0x40, 0xE0, 0x00, 0x11, 0x69, 0x11, 0x00, 0x00, 0x1A,
        0x90, 9, 0x04, 0x04, 0x55, 0x74, 0x00, 0x40, 0x43, 0x27, 0x27,
        0x91, 9, 0x04, 0x04, 0x55, 0x75, 0x00, 0x40, 0x42, 0x27, 0x27,
        0x92, 10, 0x04, 0x44, 0x55, 0xC0, 0x06, 0x00, 0x07, 0x05, 0x90, 0x27,
        0x93, 10, 0x04, 0x43, 0x11, 0x00, 0x00, 0x00, 0x00, 0x05, 0x90, 0x27,
        0x94, 6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x95, 5, 0x96, 0x16, 0x00, 0x00, 0xFF,
        0x96, 12, 0x44, 0x53, 0x03, 0x12, 0x23, 0x24, 0x06, 0x05, 0x94, 0x27, 0x00, 0x44,
        0x97, 12, 0x44, 0x53, 0x47, 0x56, 0x20, 0x20, 0x02, 0x01, 0x94, 0x27, 0x00, 0x44,
        0xBA, 5, 0x55, 0x94, 0x2D, 0x94, 0x27,
        0x9A, 7, 0x40, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00,
        0x9B, 7, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00,
        0x9C, 13, 0x5C, 0x12, 0x00, 0x00, 0x10, 0x12, 0x00, 0x00, 0x10, 0x02, 0x00, 0x00, 0x00,
        0x9D, 8, 0x8A, 0x51, 0x00, 0x00, 0x00, 0x80, 0x1E, 0x01,
        0x9E, 7, 0x51, 0x00, 0x00, 0x00, 0x80, 0x1E, 0x01,
        0xB4, 12, 0x1D, 0x1C, 0x1E, 0x0B, 0x14, 0x02, 0x13, 0x09, 0x1E, 0x00, 0x1E, 0x10,
        0xB5, 12, 0x1D, 0x1C, 0x1E, 0x0A, 0x15, 0x03, 0x11, 0x08, 0x1E, 0x01, 0x1E, 0x12,
        0xB6, 7, 0x77, 0x77, 0x00, 0x0A, 0xFF, 0x0A, 0xFF,
        0x86, 14, 0xCD, 0x04, 0xB1, 0x02, 0x58, 0x12, 0x58, 0x0C, 0x13, 0x01, 0xA5, 0x00, 0xA5, 0xA5,
        0xB7, 16, 0x07, 0x0A, 0x0E, 0x06, 0x05, 0x03, 0x2B, 0x03, 0x03, 0x42, 0x07, 0x10, 0x10, 0x2E, 0x3F, 0x0D,
        0xB8, 16, 0x07, 0x0A, 0x0D, 0x05, 0x05, 0x02, 0x2B, 0x02, 0x03, 0x42, 0x06, 0x10, 0x0F, 0x2E, 0x3F, 0x0D,
        0xB9, 2, 0x23, 0x23,
        0xBF, 6, 0x10, 0x14, 0x14, 0x0B, 0x0B, 0x0B,
        0xF2, 1, 0x00,
        0x73, 5, 0x04, 0xDA, 0x12, 0x54, 0x47,
        0x77, 5, 0x6B, 0x5B, 0xFD, 0xC3, 0xC5,
        0x7A, 2, 0x15, 0x27,
        0x7B, 2, 0x04, 0x57,
        0x7E, 2, 0x01, 0x0E,
        0xBF, 1, 0x36,
        0xE3, 2, 0x40, 0x40,
        0xF0, 1, 0x00,
        0xD0, 1, 0x00,
        0x2A, 4, 0x00, 0x00, 0x01, 0x3F,  // columns 0-319
        0x2B, 4, 0x00, 0x00, 0x01, 0xDF,  // rows 0-479
        0x11, 0 | D, 120,                 // SLPOUT
        0x29, 0 | D, 20,                  // DISPON
        0x35, 1, 0x01,                    // TE on
        0xFF, 0xFF,
    };
};

}  // namespace v1
}  // namespace lgfx

class LGFX_ES3C35P : public lgfx::LGFX_Device {
    lgfx::Bus_SPI _bus_instance;
    lgfx::Panel_ST77922 _panel_instance;
    lgfx::Light_PWM _light_instance;

public:
    LGFX_ES3C35P(void) {
        {
            auto cfg = _bus_instance.config();
            cfg.spi_host = LCD_SPI_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = LCD_SPI_FREQ;  // 60 MHz
            cfg.freq_read = 16000000;
            cfg.spi_3wire = true;  // no DC line on QSPI
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = LCD_SCK;
            cfg.pin_io0 = LCD_D0;
            cfg.pin_io1 = LCD_D1;
            cfg.pin_io2 = LCD_D2;
            cfg.pin_io3 = LCD_D3;
            cfg.pin_dc = -1;
            _bus_instance.config(cfg);
            _panel_instance.setBus(&_bus_instance);
        }
        {
            auto cfg = _panel_instance.config();
            cfg.pin_cs = LCD_CS;
            cfg.pin_rst = LCD_RST;
            cfg.pin_busy = -1;
            cfg.panel_width = LCD_WIDTH;
            cfg.panel_height = LCD_HEIGHT;
            cfg.offset_x = 0;
            cfg.offset_y = 0;
            cfg.offset_rotation = 0;
            cfg.readable = false;
            cfg.invert = true;     // this IPS glass: INVON = normal colours
            cfg.rgb_order = true;  // clears the MADCTL BGR bit (as in the working port)
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            _panel_instance.config(cfg);
        }
        {
            auto cfg = _light_instance.config();
            cfg.pin_bl = LCD_BL;  // GPIO 41, active HIGH
            cfg.invert = false;
            cfg.freq = 5000;
            cfg.pwm_channel = 0;
            _light_instance.config(cfg);
            _panel_instance.setLight(&_light_instance);
        }
        setPanel(&_panel_instance);
    }
};
