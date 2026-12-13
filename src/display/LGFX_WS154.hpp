/**
 * @file LGFX_WS154.hpp
 * @brief LovyanGFX configuration for the Waveshare ESP32-S3-Touch-LCD-1.54 (T230)
 * @see wiki/27-Waveshare-S3-LCD-1.54.md
 *
 * Display: ST7789 240x240 1.54" IPS, 4-wire SPI without MISO (xiaozhi's board: SPI mode 3, 40 MHz, inverted
 * colours, no offset). The controller's RAM is 240x320: memory_height 320 lets LovyanGFX shift the window for the
 * upside-down rotations (the IMU turns the picture, UiManager::setPanelTurn).
 *
 * The CST816S touch is read through I2cBus (TouchCST816.h), like every board here: one I2C driver, one mutex.
 */

#pragma once

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#include "pins_config.h"

/**
 * T230: the ST7789 with the panel maker's own settings + gamma curve 2.5 (GAMSET, see list0). LovyanGFX's Panel_ST7789 init writes gamma / VCOM / power
 * values of another panel (a "JLX240"): on this one black came out grey and the dim glow of the sound-wave circle
 * (10 % cyan) as bright cyan (the user's photo). After the hardware reset only sleep-out, normal mode and display on,
 * like Espressif's esp_lcd ST7789 driver that XiaoZhi uses - the factory (OTP) gamma stays; colour mode, MADCTL and
 * INVON are sent by LGFX_Device as for every panel.
 */
class Panel_ST7789_Factory : public lgfx::Panel_ST7789 {
protected:
    const uint8_t* getInitCommands(uint8_t listno) const override {
        static constexpr uint8_t list0[] = {
            0x11, 0 + CMD_INIT_DELAY, 120,  // SLPOUT
            // GAMSET gamma 2.5 (the factory curve is 2.2): the user compared five register sets on the real panel
            // (console `lcd test`) - with 2.5 black is the blackest and red / green / blue the most vivid; with the
            // factory curve everything looked pale and too bright next to the screenshots
            0x26, 1, 0x04,
            0x13, 0,                        // NORON
            0x29, 0,                        // DISPON
            0xFF, 0xFF,
        };
        return listno == 0 ? list0 : nullptr;
    }
};

/**
 * T230: the panel register sets to compare on the real screen (console `lcd`, the test pattern `lcd test`) - the
 * user found the colours paler than the screenshots. Each set starts from a software reset (back to the factory OTP
 * values), so they can be switched back and forth while the board runs.
 *
 *   0 factory   - nothing written: the panel's OTP (what Waveshare's ESP-IDF examples and XiaoZhi use: esp_lcd's
 *                 ST7789 driver sends only SLPOUT / MADCTL / COLMOD / RAMCTRL)
 *   1 waveshare - the power / VCOM / gamma that Waveshare's Arduino examples for this board send (the Arduino_GFX
 *                 ST7789 init bundled in github.com/waveshareteam/ESP32-S3-Touch-LCD-1.54)
 *   2 lovyan    - LovyanGFX's own Panel_ST7789 values (a "JLX240" panel)
 * plus an optional GAMSET (26h) curve: 1 = 2.2, 2 = 1.8, 4 = 2.5, 8 = 1.0.
 */
namespace ws154panel {
struct Cmd {
    uint8_t cmd, n;
    uint8_t d[14];
};
constexpr Cmd kWaveshare[] = {
    {0xB0, 2, {0x00, 0xF0}},                    // RAMCTRL
    {0xB2, 5, {0x0C, 0x0C, 0x00, 0x33, 0x33}},  // PORCTRL
    {0xB7, 1, {0x35}},                          // GCTRL  VGH 13.26 / VGL -10.43
    {0xBB, 1, {0x19}},                          // VCOMS  0.725 V
    {0xC0, 1, {0x2C}},                          // LCMCTRL
    {0xC2, 1, {0x01}},                          // VDVVRHEN
    {0xC3, 1, {0x12}},                          // VRHS
    {0xC4, 1, {0x20}},                          // VDVS
    {0xC6, 1, {0x0F}},                          // FRCTRL2 60 Hz
    {0xD0, 2, {0xA4, 0xA1}},                    // PWCTRL1
    {0xE0, 14, {0xF0, 0x09, 0x13, 0x12, 0x12, 0x2B, 0x3C, 0x44, 0x4B, 0x1B, 0x18, 0x17, 0x1D, 0x21}},
    {0xE1, 14, {0xF0, 0x09, 0x13, 0x0C, 0x0D, 0x27, 0x3B, 0x44, 0x4D, 0x0B, 0x17, 0x17, 0x1D, 0x21}},
};
constexpr Cmd kLovyan[] = {
    {0xB7, 1, {0x35}},
    {0xBB, 1, {0x28}},
    {0xC0, 1, {0x0C}},
    {0xC2, 2, {0x01, 0xFF}},
    {0xC3, 1, {0x10}},
    {0xC4, 1, {0x20}},
    {0xD0, 2, {0xA4, 0xA1}},
    {0xB0, 2, {0x00, 0xC0}},
    {0xE0, 14, {0xD0, 0x00, 0x02, 0x07, 0x0A, 0x28, 0x32, 0x44, 0x42, 0x06, 0x0E, 0x12, 0x14, 0x17}},
    {0xE1, 14, {0xD0, 0x00, 0x02, 0x07, 0x0A, 0x28, 0x31, 0x54, 0x47, 0x0E, 0x1C, 0x17, 0x1B, 0x1E}},
};
constexpr uint8_t kPresetCount = 3;
inline const char* presetName(uint8_t p) {
    static const char* const k[] = {"factory", "waveshare", "lovyan"};
    return k[p < kPresetCount ? p : 0];
}

/** Re-initialise the panel with register set `preset` (+ GAMSET `gamset`, 0 = not sent) - call between frames. */
inline void apply(lgfx::LGFX_Device& lcd, uint8_t preset, uint8_t gamset, bool invert) {
    lcd.startWrite();
    lcd.writeCommand(0x01);  // SWRESET: every register back to its factory (OTP) value
    lcd.endWrite();
    delay(150);
    lcd.startWrite();
    lcd.writeCommand(0x11);  // SLPOUT
    lcd.endWrite();
    delay(120);
    lcd.startWrite();
    const Cmd* list = preset == 1 ? kWaveshare : (preset == 2 ? kLovyan : nullptr);
    const size_t n = preset == 1 ? sizeof(kWaveshare) / sizeof(Cmd) : (preset == 2 ? sizeof(kLovyan) / sizeof(Cmd) : 0);
    for (size_t i = 0; i < n; i++) {
        lcd.writeCommand(list[i].cmd);
        for (uint8_t k = 0; k < list[i].n; k++) lcd.writeData(list[i].d[k]);
    }
    if (gamset) {
        lcd.writeCommand(0x26);  // GAMSET
        lcd.writeData(gamset);
    }
    lcd.writeCommand(0x13);  // NORON
    lcd.endWrite();
    lcd.setRotation(lcd.getRotation());  // COLMOD + MADCTL again (and LovyanGFX forgets its cached window)
    lcd.invertDisplay(invert);
    lcd.startWrite();
    lcd.writeCommand(0x29);  // DISPON
    lcd.endWrite();
}
}  // namespace ws154panel

class LGFX_WS154 : public lgfx::LGFX_Device {
    lgfx::Bus_SPI _bus;
    Panel_ST7789_Factory _panel;
    lgfx::Light_PWM _light;

public:
    LGFX_WS154() {
        {
            auto cfg = _bus.config();
            cfg.spi_host = LCD_SPI_HOST;
            cfg.spi_mode = 3;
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
            cfg.invert = false;    // IPS: black needs INVON (xiaozhi DISPLAY_INVERT_COLOR) - sent by the "invert"
                                   // setting (on by default), as on the ES3C28P; the Flasher's 🌓 flips it
            cfg.rgb_order = true;  // T230: this panel is BGR - with RGB the red and blue swapped (the accent cyan came out
                                   // yellow, orange as blue; green the same) - the user compared the board with the Flasher
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            _panel.config(cfg);
        }
        {
            auto cfg = _light.config();
            cfg.pin_bl = LCD_BL;
            cfg.invert = false;
            cfg.freq = 5000;
            cfg.pwm_channel = 0;
            _light.config(cfg);
            _panel.setLight(&_light);
        }
        setPanel(&_panel);
    }
};
