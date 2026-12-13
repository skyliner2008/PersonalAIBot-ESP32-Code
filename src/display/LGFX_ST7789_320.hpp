/**
 * @file LGFX_ST7789_320.hpp
 * @brief LovyanGFX configuration for the 320x240 ST7789 SPI boards (T259 / T260)
 * @see wiki/30-Zhengchen-Camera-and-CHD-Box.md
 *
 * Zhengchen AI camera (T259) and CHD ESP32-S3-BOX 2.8" (T260): an ST7789 240x320 controller on 4-wire SPI without
 * MISO, run by xiaozhi-esp32 in landscape with swap_xy + mirror_x - LovyanGFX's rotation 1 (MV | MX), the ES3C28P's
 * default (settings "rotation" 1, 3 = upside down). Pins, backlight polarity and the panel's own invert come from
 * pins_config.h (LCD_BL_INVERT, LCD_PANEL_INVERT).
 *
 * Init: only what xiaozhi's esp_lcd ST7789 driver sends (sleep-out, normal mode, display on - as LGFX_SP154.hpp);
 * the panel's factory (OTP) gamma / VCOM stay. Colour mode, MADCTL and INVON are sent by LGFX_Device.
 */

#pragma once

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "pins_config.h"

class Panel_ST7789_Otp : public lgfx::Panel_ST7789 {
protected:
    const uint8_t* getInitCommands(uint8_t listno) const override {
        static constexpr uint8_t list0[] = {
            0x11, 0 + CMD_INIT_DELAY, 120,  // SLPOUT
            0x13, 0,                        // NORON
            0x29, 0,                        // DISPON
            0xFF, 0xFF,
        };
        return listno == 0 ? list0 : nullptr;
    }
};

class LGFX_ST7789_320 : public lgfx::LGFX_Device {
    lgfx::Bus_SPI _bus;
    Panel_ST7789_Otp _panel;
    lgfx::Light_PWM _light;

public:
    LGFX_ST7789_320() {
        {
            auto cfg = _bus.config();
            cfg.spi_host = LCD_SPI_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = LCD_SPI_FREQ;
            cfg.freq_read = LCD_SPI_READ_FREQ;
            cfg.spi_3wire = false;
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = LCD_SCK;
            cfg.pin_mosi = LCD_MOSI;
            cfg.pin_miso = LCD_MISO;
            cfg.pin_dc = LCD_DC;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }
        {
            auto cfg = _panel.config();
            cfg.pin_cs = LCD_CS;  // -1 on the Zhengchen board: its CS is the PCA9557's P0, held low
            cfg.pin_rst = LCD_RST;
            cfg.pin_busy = -1;
            cfg.memory_width = 240;
            cfg.memory_height = 320;
            cfg.panel_width = LCD_WIDTH;
            cfg.panel_height = LCD_HEIGHT;
            cfg.offset_x = 0;
            cfg.offset_y = 0;
            cfg.offset_rotation = 0;
            cfg.readable = false;  // no MISO
            cfg.invert = LCD_PANEL_INVERT;
            cfg.rgb_order = true;  // MADCTL BGR bit = 0 = xiaozhi's LCD_RGB_ELEMENT_ORDER_RGB (as LGFX_SP154 / WS154)
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            _panel.config(cfg);
        }
        {
            auto cfg = _light.config();
            cfg.pin_bl = LCD_BL;
            cfg.invert = LCD_BL_INVERT;
            cfg.freq = 5000;
            cfg.pwm_channel = 0;
            _light.config(cfg);
            _panel.setLight(&_light);
        }
        setPanel(&_panel);
    }
};
