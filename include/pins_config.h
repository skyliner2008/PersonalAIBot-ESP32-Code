/**
 * @file pins_config.h
 * @brief GPIO Pin Definitions for ES3C28P Board (ESP32-S3-N16R8)
 * @see wiki/01-Hardware-ES3C28P-Pinout.md
 *
 * IMPORTANT: Always reference the wiki pinout document when modifying
 * these definitions. Incorrect pin assignments can damage hardware.
 */

#pragma once

#if defined(BOARD_WATCHER)
// ############################################################
// Seeed Studio SenseCAP Watcher (W1-A) — ESP32-S3 + 32 MB flash + 8 MB octal PSRAM, 1.45" 412x412 round SPD2010
// (QSPI) with its own touch controller, ES8311 speaker + ES7243E microphone ADC, a TCA9555 I/O expander that switches
// every power rail, a rotary knob with a push button, a Himax WiseEye2 camera chip (not used here). (T233, wiki 28)
// Build: pio run -e watcher. Pins from xiaozhi-esp32 board "sensecap-watcher" (config.h / sensecap_watcher.cc) -
// NOT the pins in the user's note (LCD 40/45/46/42/41/39, LED 40, knob 41 collide there); not yet run on a board.
// ############################################################
#define LCD_SQUARE_PANEL 1      // the 240x240 smartwatch UI (as the Waveshare 1.54) ...
#define LCD_ROUND_PANEL  1      // ... scaled up into the 412x412 round panel (UiManager::present)

// LCD — SPD2010, QSPI on SPI3 (SPI2 is the SD card + Himax bus). No reset pin: its rail is switched by the expander.
#define LCD_SPI_HOST    SPI3_HOST
#define LCD_CS          45      // strapping pin (fine after boot)
#define LCD_SCK         7
#define LCD_D0          9
#define LCD_D1          1
#define LCD_D2          14
#define LCD_D3          13
#define LCD_RST         -1
#define LCD_BL          8       // backlight PWM, active HIGH
#define LCD_WIDTH       412
#define LCD_HEIGHT      412
#define LCD_SPI_FREQ    40000000    // xiaozhi: 40 MHz, SPI mode 3

// Touch — the SPD2010's own controller, I2C 0x53 on its own bus (I2C1: 39 / 38); INT on expander P0.5 (not used:
// polled). xiaozhi does not start it at all - TouchSPD2010 runs without it if it does not answer
#define TOUCH_I2C_ADDR  0x53
#define TOUCH_SDA       39
#define TOUCH_SCL       38
#define TOUCH_INT       -1
#define TOUCH_RST       -1
#define TOUCH_I2C_FREQ  400000

// General I2C bus (I2C0): ES8311, ES7243E, the TCA9555 expander
#define BUS_SDA         47
#define BUS_SCL         48
#define BUS_I2C_FREQ    400000

// Audio — ES8311 (0x18) plays, ES7243E (0x14) records; one I2S port, standard 16-bit stereo: the mic on the right
// slot (xiaozhi: RX slot RIGHT). Neither chip loops the speaker back: the echo reference is what the speaker was sent
#define ES8311_I2C_ADDR 0x18
#define ES8311_SDA      BUS_SDA
#define ES8311_SCL      BUS_SCL
#define ES7243E_I2C_ADDR 0x14
#define I2S_MCLK        10
#define I2S_BCLK        11
#define I2S_LRCK        12
#define I2S_DOUT        16      // MCU -> ES8311 (playback)
#define I2S_DIN         15      // ES7243E -> MCU (microphone)
#define PA_ENABLE       -1      // the amplifier's enable is expander P1.4 (Tca9555::kCodecPa)
#define PA_ACTIVE_LEVEL HIGH

// I/O expander — TCA9555 (0x21) on the general bus, INT (active LOW) on GPIO 2
#define EXPANDER_I2C_ADDR 0x21
#define EXPANDER_INT    2

// Rotary knob — A / B on 41 / 42 (no resistor on the board - a customer's scan, T235: the chip's own pull-ups), its
// push button on expander P0.3 (active LOW). USB: Type-C -> CH342 -> UART0 (43 / 44) = the console (platformio.ini)
#define KNOB_A          41
#define KNOB_B          42

#define RGB_LED_PIN     40      // WS2813-mini
#define RGB_LED_COUNT   1

// Battery — ADC1_CH2 through 62k / 20k (x4.1), the divider powered by expander P1.7; charging on expander P0.0
#define VBAT_ADC_PIN    3
#define VBAT_DIVIDER    4.1f
#define BAT_CHARGE_EXPANDER 1

#define BOOT_BUTTON     0

// MicroSD — wired for SPI on SPI2 (CLK 4, MOSI 5, MISO 6, CS 46) = SD bus CLK, CMD, D0, D3: SDMMC 1-bit on the same
// lines with D3 / CS held high (Storage::mountSd), as the JC3248W535. The Himax chip shares 4 / 5 / 6 (its CS 21 high)
#define SD_1BIT_ONLY    1
#define SD_CLK          4
#define SD_CMD          5
#define SD_D0           6
#define SD_D3_CS        46
#define HIMAX_CS        21

// The Grove port (I2C0 47 / 48 or UART 17 / 18 - also the Himax flasher UART): no free GPIO is offered (DeviceConfig)
#define EXP_GPIO_1      17
#define EXP_GPIO_2      18

#elif defined(BOARD_WS154)
// ############################################################
// Waveshare ESP32-S3-Touch-LCD-1.54 — ESP32-S3R8 + 16 MB flash, 1.54" 240x240 ST7789 + CST816S touch, ES8311 speaker
// + ES7210 microphone ADC, QMI8658 6-axis IMU, battery with a power latch (T227-T230, wiki 27). Build: pio run -e ws154
// Pins from Waveshare's own examples (github.com/waveshareteam/ESP32-S3-Touch-LCD-1.54, Arduino-3.2.0) and the
// xiaozhi-esp32 board "waveshare/esp32-s3-touch-lcd-1.54" (config.h); the I2C chips confirmed by the Flasher's board
// scan of a real board (0x15 0x18 0x40 0x6B on 42 / 41).
// ############################################################
#define LCD_SQUARE_PANEL 1      // 240x240: native smartwatch UI on the 240x240 canvas

// LCD — ST7789, 4-wire SPI (no MISO)
#define LCD_SPI_HOST    SPI2_HOST
#define LCD_MOSI        39
#define LCD_MISO        -1
#define LCD_SCK         38
#define LCD_CS          21
#define LCD_DC          45      // strapping pin (fine after boot)
#define LCD_RST         40
#define LCD_BL          46      // backlight PWM, active HIGH
#define LCD_WIDTH       240
#define LCD_HEIGHT      240
#define LCD_SPI_FREQ    40000000    // xiaozhi s 40 MHz (SPI mode 3). T230: 80 MHz garbled the colours on the panel
                                    // (dark shades came out grey / olive, specks on the lines - the user s photos)
#define LCD_SPI_READ_FREQ 16000000

// Touch — CST816S, I2C 0x15 on the shared bus. It sleeps between touches (no ACK until a finger wakes it)
#define TOUCH_I2C_ADDR  0x15
#define TOUCH_SDA       42
#define TOUCH_SCL       41
#define TOUCH_INT       48
#define TOUCH_RST       47
#define TOUCH_I2C_FREQ  400000

// Audio — ES8311 (0x18) plays, ES7210 (0x40) records: one I2S port, the ES7210 in TDM (slot 0 = MIC1, the
// microphone; slot 1 = MIC3, the speaker loopback = the echo reference), as xiaozhi's BoxAudioCodec on this board
#define ES8311_I2C_ADDR 0x18
#define ES8311_SDA      42
#define ES8311_SCL      41
#define ES7210_I2C_ADDR 0x40
#define I2S_MCLK        8
#define I2S_BCLK        9
#define I2S_LRCK        10
#define I2S_DOUT        12      // MCU -> ES8311 (playback)
#define I2S_DIN         11      // ES7210 -> MCU (microphone + reference)

// Speaker amplifier — enable HIGH (xiaozhi: es8311 PA pin, not inverted)
#define PA_ENABLE       7
#define PA_ACTIVE_LEVEL HIGH

// IMU — QMI8658 6-axis, I2C 0x6B (SA0 high) on the shared bus
#define IMU_I2C_ADDR    0x6B

#define RGB_LED_PIN     -1      // none on this board
#define RGB_LED_COUNT   1

// Battery — ADC1_CH0 through a 1:3 divider; the charger pulls GPIO 3 low while charging; GPIO 2 holds the power
// latch: the PWR key turns the board on, the firmware must drive 2 HIGH before the key is let go (on battery)
#define VBAT_ADC_PIN    1
#define VBAT_DIVIDER    3.0f
#define BAT_CHARGE_PIN  3
#define BAT_LATCH_PIN   2

// Keys (active LOW): BOOT = VOL-, IO4 = VOL+, IO5 = PWR
#define BOOT_BUTTON     0
#define KEY_VOL_UP      4
#define KEY_POWER       5

// MicroSD — 4-bit SDIO
#define SD_CLK          16
#define SD_CMD          15
#define SD_D0           17
#define SD_D1           18
#define SD_D2           13
#define SD_D3           14

// No expansion header with free GPIOs (DeviceConfig): 43 / 44 = UART0 only
#define EXP_GPIO_1      43
#define EXP_GPIO_2      44

#elif defined(BOARD_SP154)
// ############################################################
// Spotpear ESP32-S3-LCD-1.54 "muma" (the little wooden horse, xiaozhi SKU sp-esp32-s3-1.54-muma-a) — ESP32-S3R8 +
// 16 MB flash, 1.54" 240x240 ST7789 (SPI), ES8311 for the speaker AND the microphone (as the ES3C28P), a CST816D touch
// on the "-Touch" units only, BOOT + a power key, battery with a power latch (T244, wiki 29). Build: pio run -e sp154
// Pins from xiaozhi-esp32 board "spotpear/sp-esp32-s3-1.54-muma" (config.h + .cc) and Spotpear's wiki; the user's
// board scan agrees (ES8311 0x18 on 15 / 14; pull-ups on 6 / 7 / 11 = the touch bus, 13 / 17 / 18 / 21 = the SD slot,
// 41 = charge detect, 42 = the backlight; pull-downs on 3 = the latch, 10 = ASDOUT, 46 = the amplifier)
// ############################################################
#define LCD_SQUARE_PANEL 1      // the 240x240 smartwatch UI (as the Waveshare 1.54)

// LCD — ST7789, 4-wire SPI (no MISO), SPI mode 0 (xiaozhi; it runs 60 MHz - 40 MHz here, as the Waveshare panel)
#define LCD_SPI_HOST    SPI2_HOST
#define LCD_MOSI        2
#define LCD_MISO        -1
#define LCD_SCK         4
#define LCD_CS          5
#define LCD_DC          47
#define LCD_RST         38
#define LCD_BL          42      // backlight PWM, active LOW (xiaozhi DISPLAY_BACKLIGHT_OUTPUT_INVERT)
#define LCD_WIDTH       240
#define LCD_HEIGHT      240
#define LCD_SPI_FREQ    40000000
#define LCD_SPI_READ_FREQ 16000000

// Touch — CST816D, I2C 0x15 on its own bus (I2C1: 11 / 7). Fitted on the "-Touch" units only: main.cpp polls it only
// if it answered after its reset (xiaozhi's firmware on the user's unit: "CST816D not found, running in non-touch mode")
#define TOUCH_I2C_ADDR  0x15
#define TOUCH_SDA       11
#define TOUCH_SCL       7
#define TOUCH_INT       12
#define TOUCH_RST       6
#define TOUCH_I2C_FREQ  400000

// Audio — ES8311 (0x18) plays and records (its own ADC + the DAC loopback as the echo reference, as the ES3C28P)
#define ES8311_I2C_ADDR 0x18
#define ES8311_SDA      15
#define ES8311_SCL      14
#define I2S_MCLK        16
#define I2S_BCLK        9
#define I2S_LRCK        45      // strapping pin (fine after boot)
#define I2S_DOUT        8       // MCU -> ES8311 (playback)
#define I2S_DIN         10      // ES8311 -> MCU (microphone)

// Speaker amplifier — enable HIGH (xiaozhi: the ES8311 PA pin, not inverted; a pull-down on the board)
#define PA_ENABLE       46      // strapping pin (fine after boot)
#define PA_ACTIVE_LEVEL HIGH

#define RGB_LED_PIN     48      // xiaozhi SingleLed: one addressable RGB LED (the "talking" light)
#define RGB_LED_COUNT   1

// Battery — ADC1_CH0 (GPIO 1) through a 1:2 divider (xiaozhi's table: 2480 raw = full); GPIO 41 HIGH = charging
// (xiaozhi PowerManager); GPIO 3 holds the power latch: the power key switches the board on, the firmware must drive
// 3 HIGH at once, LOW = off (xiaozhi: rtc_gpio 3 low + hold + deep sleep)
#define VBAT_ADC_PIN    1
#define VBAT_DIVIDER    2.0f
#define BAT_CHARGE_PIN  41
#define BAT_CHARGE_ACTIVE HIGH
#define BAT_LATCH_PIN   3

// Keys (active LOW): BOOT only - the power key switches the battery in hardware (no GPIO in xiaozhi's code)
#define BOOT_BUTTON     0

// MicroSD — SDMMC CMD 18, CLK 17, D0 21, D3 13 (Spotpear's wiki; D1 / D2 not listed): 1-bit with D3 held high
#define SD_1BIT_ONLY    1
#define SD_CLK          17
#define SD_CMD          18
#define SD_D0           21
#define SD_D3_CS        13

// No expansion header with free GPIOs (DeviceConfig): 43 / 44 = UART0 only
#define EXP_GPIO_1      43
#define EXP_GPIO_2      44

#elif defined(BOARD_JC3248W535)
// ############################################################
// Guition JC3248W535 — ESP32-S3-N16R8, 3.5" 320x480 IPS, AXS15231B screen + touch (T221, wiki 26)
// Build: pio run -e jc3248w535. Pins from the board's spec sheet / published configs (done.land, ESPHome,
// JC3248W535-Driver): NOT yet run on a board here. A user's board took the ES3C35P image and showed coloured
// noise - the ES3C35P drives an ST77922 on other pins.
// ############################################################
#define LCD_PORTRAIT_PANEL 1    // 320x480 portrait panel: UiManager::present() rotates + scales the 320x240 UI

// LCD — AXS15231B over QSPI. No reset pin (software reset in the init table), no hardware X/Y swap.
#define LCD_SPI_HOST    SPI2_HOST
#define LCD_CS          45      // strapping pin (fine after boot)
#define LCD_SCK         47
#define LCD_D0          21
#define LCD_D1          48
#define LCD_D2          40
#define LCD_D3          39
#define LCD_RST         -1
#define LCD_BL          1       // backlight via Q2, active HIGH, PWM
#define LCD_WIDTH       320     // native portrait
#define LCD_HEIGHT      480
#define LCD_SPI_FREQ    40000000    // the vendor example's 40 MHz

// Touch — the AXS15231B's own controller, I2C 0x3B (the schematic swaps the SDA / SCL labels: 4 = SDA, 8 = SCL)
#define TOUCH_I2C_ADDR  0x3B
#define TOUCH_SDA       4
#define TOUCH_SCL       8
#define TOUCH_INT       3
#define TOUCH_RST       -1
#define TOUCH_I2C_FREQ  400000

// Audio — no codec: an I2S class-D amplifier (U4, NS4168 / MAX98357 class) on I2S0, speaker on "SPEAK" JST 1.25-2P.
// The board has NO microphone: an external I2S MEMS mic (INMP441: L/R to GND) on the P2 header, I2S1.
// (AudioManager.h turns on AUDIO_SIMPLEX for this board: src/audio/AudioSimplex.cpp)
#define SPK_BCLK        42
#define SPK_LRCK        2
#define SPK_DOUT        41
#define PA_ENABLE       -1      // the amplifier is always on
#define PA_ACTIVE_LEVEL HIGH
#define MIC_SCK         15      // P2 header
#define MIC_WS          16
#define MIC_DIN         7

#define RGB_LED_PIN     -1      // none on this board
#define RGB_LED_COUNT   1

// Battery — ADC1_CH4 through R25 (0 ohm) to a 33k / 100k divider: Vbat = Vadc * 1.33
#define VBAT_ADC_PIN    5
#define VBAT_DIVIDER    1.33f

#define BOOT_BUTTON     0

// MicroSD — wired for SPI (CS 10, MOSI 11, CLK 12, MISO 13) = SD bus D3, CMD, CLK, D0: SDMMC 1-bit on the same
// lines with D3 / CS held high (Storage::mountSd)
#define SD_1BIT_ONLY    1
#define SD_CLK          12
#define SD_CMD          11
#define SD_D0           13
#define SD_D3_CS        10

// Free on the headers (DeviceConfig): P2 6, 9, 14 (+ 7 / 15 / 16 if no mic), P3/P4 17, 18, P1 43 / 44 (UART0)
#define EXP_GPIO_1      6
#define EXP_GPIO_2      9

#elif defined(BOARD_ES3C35P)
// ############################################################
// LCDWIKI ES3C35P — ESP32-S3-N16R8, 3.5" 320x480 IPS (T205, wiki 25)
// Pins from lcdwiki.com/3.5inch_ESP32-S3_Display; I2S directions as in the
// xiaozhi-esp32 board "lcdwiki-es3c35p" (named from the MCU side here,
// unlike the ES3C28P table). Build: pio run -e es3c35p
// ############################################################

// LCD — ST77922, QSPI (4 data lines). No XY swap in hardware: the panel stays
// portrait and the UI is rotated + scaled in software (UiManager::present).
#define LCD_PORTRAIT_PANEL 1
#define LCD_SPI_HOST    SPI2_HOST
#define LCD_CS          10
#define LCD_SCK         12
#define LCD_D0          11
#define LCD_D1          13
#define LCD_D2          14
#define LCD_D3          9
#define LCD_RST         -1      // tied to EN (chip reset)
#define LCD_BL          41      // backlight PWM, active HIGH
#define LCD_WIDTH       320     // native portrait
#define LCD_HEIGHT      480
#define LCD_SPI_FREQ    60000000    // 80 MHz corrupts data under LovyanGFX (ES3C35P LovyanGFX port, MIT)

// Touch — ST77922 built-in controller, I2C 0x55, 16-bit register addresses
#define TOUCH_I2C_ADDR  0x55
#define TOUCH_SDA       38      // shared with the ES8311 and the I2C header
#define TOUCH_SCL       39
#define TOUCH_INT       47      // active LOW
#define TOUCH_RST       48      // active LOW
#define TOUCH_I2C_FREQ  400000

// Audio codec — ES8311 (I2C + I2S)
#define ES8311_I2C_ADDR 0x18
#define ES8311_SDA      38
#define ES8311_SCL      39
#define I2S_MCLK        17
#define I2S_BCLK        18
#define I2S_LRCK        21
#define I2S_DOUT        15      // MCU -> codec (playback)
#define I2S_DIN         16      // codec -> MCU (microphone)

// Speaker amplifier — FM8002E, active LOW (vendor: "low enables")
#define PA_ENABLE       1
#define PA_ACTIVE_LEVEL LOW

// RGB LED — single-wire LED with a built-in driver IC (WS2812 type)
#define RGB_LED_PIN     40
#define RGB_LED_COUNT   1

// Battery — ADC (divider not published; x2 as on the ES3C28P - check against a meter)
#define VBAT_ADC_PIN    8
#define VBAT_DIVIDER    2.0f

#define BOOT_BUTTON     0

// MicroSD — 4-bit SDIO
#define SD_CLK          5
#define SD_CMD          4
#define SD_D0           6
#define SD_D1           7
#define SD_D2           2
#define SD_D3           3

// Expansion header: IO45 / IO46 (no ADC); UART header 43 / 44; I2C header = the touch / codec bus
#define EXP_GPIO_1      45
#define EXP_GPIO_2      46

#elif defined(BOARD_ZHENGCHEN)
// ============================================================
// T259: Zhengchen AI camera (征辰科技, xiaozhi-esp32 board "zhengchen-cam") - ESP32-S3 N16R8, 320x240 ST7789 SPI
// (no touch), ES8311 speaker + ES7210 microphones, PCA9557 I/O expander (screen CS / amplifier / camera power),
// GC0308 camera (left off), BOOT + VOL+ / VOL- keys, WS2812 LED, battery. Pins from xiaozhi's board file + a
// customer's board scan (2026-12-01: I2C SDA 1 / SCL 2 = 0x18 ES8311, 0x19 PCA9557, 0x41 ES7210). The ES3C28P's UI
// (320x240 landscape, the same canvas); worked with the keys and by voice (wiki 30)
// ============================================================
#define LCD_SPI_HOST    SPI3_HOST
#define LCD_MOSI        40
#define LCD_MISO        -1
#define LCD_SCK         41
#define LCD_CS          -1      // the expander's P0 (held low = selected, main.cpp)
#define LCD_DC          39
#define LCD_RST         -1
#define LCD_BL          42      // backlight PWM, active LOW (xiaozhi DISPLAY_BACKLIGHT_OUTPUT_INVERT true)
#define LCD_BL_INVERT   true
#define LCD_PANEL_INVERT false  // IPS: xiaozhi sends INVON - here the "invert" setting (on by default) sends it
#define LCD_WIDTH       240     // native portrait; the UI turns it to 320x240 as on the ES3C28P
#define LCD_HEIGHT      320
#define LCD_SPI_FREQ    40000000    // xiaozhi runs 80 MHz; 40 as on the other ST7789 boards (T230)
#define LCD_SPI_READ_FREQ 16000000  // (no MISO: never read)

// no touch: the FT6336 reader finds nothing on the bus and stays off (touch.ok() false)
#define TOUCH_I2C_ADDR  0x38
#define TOUCH_SDA       1       // = the codec bus (one I2C bus on this board)
#define TOUCH_SCL       2
#define TOUCH_INT       -1
#define TOUCH_RST       -1
#define TOUCH_I2C_FREQ  400000
#define BOARD_NO_TOUCH  1

#define ES8311_I2C_ADDR 0x18
#define ES8311_SDA      1
#define ES8311_SCL      2
#define ES7210_I2C_ADDR 0x41    // xiaozhi AUDIO_CODEC_ES7210_ADDR 0x82 (8-bit)
#define PCA9557_I2C_ADDR 0x19   // P0 = screen CS (low = on), P1 = amplifier (high = on), P2 = camera power (high = off)

#define I2S_MCLK        38
#define I2S_BCLK        14
#define I2S_LRCK        13
#define I2S_DOUT        45      // MCU -> ES8311 (playback)
#define I2S_DIN         12      // ES7210 -> MCU (microphones)

#define PA_ENABLE       -1      // the amplifier's enable is the expander's P1 (main.cpp)
#define PA_ACTIVE_LEVEL HIGH

#define RGB_LED_PIN     48      // xiaozhi BUILTIN_LED_GPIO (a WS2812)
#define RGB_LED_COUNT   1

#define VBAT_ADC_PIN    10      // ADC1 channel 9 (xiaozhi power_manager.h)
#define VBAT_DIVIDER    2.0f
#define BAT_CHARGE_PIN  47      // HIGH while charging (xiaozhi: input, no pull)
#define BAT_CHARGE_ACTIVE HIGH

#define BOOT_BUTTON     0
#define KEY_VOL_UP      3       // active LOW (internal pull-up)
#define KEY_VOL_DOWN    46      // strapping pin: fine after boot
#define KEY_SETTINGS_WINDOW 1   // T248's settings window: hold BOOT on the home face (no touch)

#define SD_NONE         1       // no card slot

#elif defined(BOARD_CHDBOX)
// ============================================================
// T260: CHD ESP32-S3-BOX (虫洞, xiaozhi-esp32 board "chd-esp32s3-box") - ESP32-S3-WROOM-1 N16R8, 2.8" 320x240
// ST7789 SPI + FT6336 touch, ES8311 speaker + ES7210 microphones, GC2145 camera (not used), BOOT key, battery,
// optional ML307 4G module on UART0 (not used). Pins from xiaozhi's board file + a customer's board scan
// (2026-12-01: I2C SDA 8 / SCL 18 = 0x18 ES8311, 0x38 FT6336, 0x40 ES7210, 0x68). The ES3C28P's UI (wiki 30)
// ============================================================
#define LCD_SPI_HOST    SPI3_HOST
#define LCD_MOSI        6
#define LCD_MISO        -1
#define LCD_SCK         7
#define LCD_CS          5
#define LCD_DC          4
#define LCD_RST         -1
#define LCD_BL          47      // backlight PWM, active HIGH
#define LCD_BL_INVERT   false
#define LCD_PANEL_INVERT true   // xiaozhi's 2.8" panel: DISPLAY_INVERT_COLOR false - the "invert" setting (on by
                                // default) flips this, so the default sends INVOFF as xiaozhi does
#define LCD_WIDTH       240     // native portrait; the UI turns it to 320x240 as on the ES3C28P
#define LCD_HEIGHT      320
#define LCD_SPI_FREQ    40000000    // xiaozhi's 40 MHz
#define LCD_SPI_READ_FREQ 16000000  // (no MISO: never read)

#define TOUCH_I2C_ADDR  0x38
#define TOUCH_SDA       8       // shared with the ES8311 / ES7210 (one I2C bus, as on the ES3C28P)
#define TOUCH_SCL       18
#define TOUCH_INT       -1
#define TOUCH_RST       -1      // xiaozhi: "shared with LCD reset" (not wired to a GPIO)
#define TOUCH_I2C_FREQ  400000

#define ES8311_I2C_ADDR 0x18
#define ES8311_SDA      8
#define ES8311_SCL      18
#define ES7210_I2C_ADDR 0x40

#define I2S_MCLK        2
#define I2S_BCLK        17
#define I2S_LRCK        45      // strapping pin: fine after boot
#define I2S_DOUT        15      // MCU -> ES8311 (playback)
#define I2S_DIN         16      // ES7210 -> MCU (microphones)

#define PA_ENABLE       46      // strapping pin (pulled down on the board: the amplifier stays off through the boot)
#define PA_ACTIVE_LEVEL HIGH

#define RGB_LED_PIN     -1
#define RGB_LED_COUNT   0

#define VBAT_ADC_PIN    1       // ADC1 channel 0 (xiaozhi power_manager.h - its "IO14" comment is old)
#define VBAT_DIVIDER    2.0f
#define BAT_CHARGE_PIN  48      // LOW while charging (xiaozhi: input + pull-up)

#define BOOT_BUTTON     0

#define SD_NONE         1       // no card slot

#else  // ES3C28P

// ============================================================
// LCD Display — ILI9341V (240x320, 4-Wire SPI)
// ============================================================
#define LCD_SPI_HOST    SPI2_HOST
#define LCD_MOSI        11
#define LCD_MISO        13
#define LCD_SCK         12
#define LCD_CS          10
#define LCD_DC          46
#define LCD_RST         -1      // Tied to CHIP_PU (hardware reset)
#define LCD_BL          45      // Backlight PWM — Active HIGH, default OFF!
#define LCD_WIDTH       240
#define LCD_HEIGHT      320
#define LCD_SPI_FREQ    40000000    // 40 MHz
#define LCD_SPI_READ_FREQ 16000000 // 16 MHz (read-back)

// ============================================================
// Capacitive Touch — FT6336G (I2C)
// ============================================================
#define TOUCH_I2C_ADDR  0x38
#define TOUCH_SDA       16      // Shared I2C bus with ES8311
#define TOUCH_SCL       15      // Shared I2C bus with ES8311
#define TOUCH_INT       17      // Interrupt — Active LOW
#define TOUCH_RST       18      // Hardware reset
#define TOUCH_I2C_FREQ  400000  // 400 kHz Fast Mode

// ============================================================
// Audio Codec — ES8311 (I2C + I2S)
// ============================================================
#define ES8311_I2C_ADDR 0x18
#define ES8311_SDA      16      // Shared I2C bus with FT6336G
#define ES8311_SCL      15      // Shared I2C bus with FT6336G

// I2S Audio Bus
// NOTE (verified on hardware 2026-10-14 with an ES8311 DAC->ADC loopback):
// the vendor table names the pins from the CODEC side. GPIO 8 carries
// MCU -> codec (DSDIN, playback) and GPIO 6 carries codec -> MCU (ASDOUT, mic).
// With 6/8 the other way round the speaker is silent and the mic reads zeros.
#define I2S_MCLK        4       // Master Clock
#define I2S_BCLK        5       // Bit Clock (SCK)
#define I2S_LRCK        7       // Word Select (WS)
#define I2S_DOUT        8       // MCU data out -> ES8311 DSDIN (playback)
#define I2S_DIN         6       // ES8311 ASDOUT -> MCU data in (microphone)

// Speaker Amplifier — FM8002E
// CRITICAL: Active LOW! Set LOW to enable, HIGH to disable
#define PA_ENABLE       1
#define PA_ACTIVE_LEVEL LOW     // LOW = Speaker ON, HIGH = Speaker OFF

// ============================================================
// RGB LED — WS2812 (NeoPixel)
// ============================================================
#define RGB_LED_PIN     42
#define RGB_LED_COUNT   1

// ============================================================
// Battery Monitoring — ADC
// ============================================================
#define VBAT_ADC_PIN    9
#define VBAT_DIVIDER    2.0f    // Voltage divider ratio (x2)

// ============================================================
// BOOT Button
// ============================================================
#define BOOT_BUTTON     0       // Active LOW, internal pull-up

// ============================================================
// MicroSD Card — 4-bit SDIO
// ============================================================
#define SD_CLK          38
#define SD_CMD          40
#define SD_D0           39
#define SD_D1           41
#define SD_D2           48
#define SD_D3           47

// ============================================================
// Expansion GPIOs
// ============================================================
#define EXP_GPIO_1      2
#define EXP_GPIO_2      3
#define EXP_GPIO_3      14
#define EXP_GPIO_4      21

#endif  // BOARD_WATCHER / BOARD_WS154 / BOARD_JC3248W535 / BOARD_ES3C35P

// ============================================================
// Audio Configuration Constants
// ============================================================
#define AUDIO_SAMPLE_RATE_IN    16000   // Mic input: 16 kHz (Gemini input)
#define AUDIO_SAMPLE_RATE_OUT   24000   // Speaker output: 24 kHz (Gemini output)
#define AUDIO_BITS_PER_SAMPLE   16
#define AUDIO_CHANNELS          1       // Mono
#define I2S_DMA_BUF_COUNT       8
#define I2S_DMA_BUF_LEN         1024

// ============================================================
// Ring Buffer Sizes (PSRAM)
// ============================================================
#define TX_RING_BUFFER_SIZE     (96 * 1024)     // 96 KB playback buffer
#define RX_RING_BUFFER_SIZE     (48 * 1024)     // 48 KB capture buffer
