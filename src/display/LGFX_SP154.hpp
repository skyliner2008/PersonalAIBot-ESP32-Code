/**
 * @file LGFX_SP154.hpp
 * @brief LovyanGFX configuration for the Spotpear ESP32-S3-LCD-1.54 "muma" (T244)
 * @see wiki/29-Spotpear-S3-LCD-1.54-muma.md
 *
 * Display: ST7789 240x240 1.54" IPS, 4-wire SPI without MISO. xiaozhi's board (spotpear/sp-esp32-s3-1.54-muma):
 * SPI mode 0, inverted colours, RGB element order, no offset, and after esp_lcd's init one register of its own:
 * VCOMS (BBh) = 38h. The controller's RAM is 240x320: memory_height 320 lets LovyanGFX shift the window for the
 * upside-down rotation ("rotation 3" in the settings, UiManager::setPanelTurn).
 *
 * The backlight is active LOW (xiaozhi DISPLAY_BACKLIGHT_OUTPUT_INVERT true).
 */

#pragma once

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "pins_config.h"

/**
 * As on the Waveshare 1.54 (LGFX_WS154.hpp): LovyanGFX's Panel_ST7789 init writes gamma / VCOM / power values of
 * another panel. Here only what xiaozhi's esp_lcd driver sends - sleep-out, normal mode, display on - plus its VCOMS
 * 38h; the panel's factory (OTP) gamma stays. Colour mode, MADCTL and INVON are sent by LGFX_Device as for every panel.
 */
class Panel_ST7789_Spotpear : public lgfx::Panel_ST7789 {
protected:
    const uint8_t* getInitCommands(uint8_t listno) const override {
        static constexpr uint8_t list0[] = {
            0x11, 0 + CMD_INIT_DELAY, 120,  // SLPOUT
            0xBB, 1, 0x38,                  // VCOMS 1.55 V (xiaozhi's board file)
            0x13, 0,                        // NORON
            0x29, 0,                        // DISPON
            0xFF, 0xFF,
        };
        return listno == 0 ? list0 : nullptr;
    }
};

class LGFX_SP154 : public lgfx::LGFX_Device {
    lgfx::Bus_SPI _bus;
    Panel_ST7789_Spotpear _panel;
    lgfx::Light_PWM _light;

public:
    LGFX_SP154() {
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
            cfg.pin_cs = LCD_CS;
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
            cfg.invert = false;    // IPS: black needs INVON - sent by the "invert" setting (on by default)
            cfg.rgb_order = true;  // MADCTL BGR bit = 0 = xiaozhi's LCD_RGB_ELEMENT_ORDER_RGB (as the Waveshare 1.54)
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            _panel.config(cfg);
        }
        {
            auto cfg = _light.config();
            cfg.pin_bl = LCD_BL;
            cfg.invert = true;  // active LOW
            cfg.freq = 5000;
            cfg.pwm_channel = 0;
            _light.config(cfg);
            _panel.setLight(&_light);
        }
        setPanel(&_panel);
    }
};
