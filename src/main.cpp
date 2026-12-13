/**
 * @file main.cpp
 * @brief ESP32-AI Personal Assistant v3 — boot sequence, UI/LED tasks, serial console
 * @see wiki/00-Home-Dashboard.md
 * @see wiki/04-System-Architecture.md
 *
 * Tasks:
 *   Core 0: audioOut (P6), audioIn (P6), textModel (P1), led (P1), [Wi-Fi/lwIP]
 *   Core 1: agent (P4), ui (P3), memWriter (P2), loopTask (console)
 *   any:    websocket (P5)
 */

#include <Arduino.h>
#include <dirent.h>
#include <sys/stat.h>
#include <ArduinoJson.h>
#include <ff.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#if defined(BOARD_WS154) || defined(BOARD_WATCHER) || defined(BOARD_SP154)
#include <driver/rtc_io.h>  // T230: the PWR key wakes the board from "off" on USB
#include <esp_sleep.h>
#include <esp_timer.h>      // IRAM-safe timestamp for keyEdgeIsr
#endif
#include <mbedtls/platform.h>

#include <memory>

#include "agent/AgentController.h"
#include "agent/Personas.h"
#include "app/AppConfig.h"
#include "app/Settings.h"
#include "audio/AudioManager.h"
#include "audio/RadioPlayer.h"
#include "audio/MusicLibrary.h"
#include "audio/RadioStations.h"
#include "audio/WakeWordCatalog.h"
#if defined(BOARD_WATCHER)  // T233: 1.45" SPD2010 412x412 round + its touch, TCA9555 rails, rotary knob
#include "display/LGFX_WATCHER.hpp"
#include "display/TouchSPD2010.h"
#include "system/Tca9555.h"
#elif defined(BOARD_WS154)  // T230: 1.54" ST7789 240x240 + CST816S touch, QMI8658 IMU
#include "display/LGFX_WS154.hpp"
#include "display/TouchCST816.h"
#include "system/Qmi8658.h"
#include "util/Motion.h"
#elif defined(BOARD_SP154)  // T244: Spotpear 1.54" ST7789 240x240, CST816D touch on some units, one key
#include "display/LGFX_SP154.hpp"
#include "display/TouchCST816.h"
#elif defined(BOARD_ZHENGCHEN) || defined(BOARD_CHDBOX)  // T259 / T260: 320x240 ST7789 (+ FT6336 on the CHD box)
#include "display/LGFX_ST7789_320.hpp"
#include "display/TouchFT6336.h"
#if defined(BOARD_ZHENGCHEN)
#include "system/Pca9557.h"
#endif
#elif defined(BOARD_JC3248W535)  // T221: 3.5" AXS15231B QSPI + its built-in touch
#include "display/LGFX_JC3248W535.hpp"
#include "display/TouchAXS15231B.h"
#elif defined(BOARD_ES3C35P)  // T205: 3.5" ST77922 QSPI + its built-in touch
#include "display/LGFX_ES3C35P.hpp"
#include "display/TouchST77922.h"
#else
#include "display/LGFX_ES3C28P.hpp"
#include "display/TouchFT6336.h"
#endif
#include "pins_config.h"
#if RGB_LED_PIN >= 0
#include <Adafruit_NeoPixel.h>
#endif
#include "system/I2cBus.h"
#include "system/OtaUpdater.h"
#include "system/Peripherals.h"
#include "system/SdProbe.h"
#include "system/Storage.h"
#include "ui/CardScreen.h"
#include "ui/NavScreen.h"
#include "ui/FaceScreen.h"
#include "ui/KeyboardScreen.h"
#include "ui/KeySettingsScreen.h"  // T248
#include "ui/RadioScreen.h"
#include "ui/LangScreen.h"
#include "ui/SettingsScreens.h"
#include "ui/SignalCard.h"
#include "agent/TvStream.h"
#include "agent/SmartHome.h"
#include "ui/UiManager.h"
#include "util/Base64.h"
#include "util/BatteryGauge.h"
#include "util/JsonFile.h"
#include "util/JsonAlloc.h"
#include "util/PsramAlloc.h"
#include "util/Sha256.h"
#include "util/Utf8.h"
#include "phone/PhoneLink.h"

#if defined(BOARD_WATCHER)
static LGFX_WATCHER lcd;
static I2cBus i2c;       // I2C0 47 / 48: ES8311, ES7243E, the TCA9555 expander
static I2cBus i2cTouch;  // I2C1 39 / 38: the SPD2010's touch controller
static TouchSPD2010 touch;
static Tca9555 gExpander;
#elif defined(BOARD_WS154)
static LGFX_WS154 lcd;
static I2cBus i2c;
static TouchCST816 touch;
static Qmi8658 imu;
// T230: measured on the board (the user turned it): +x points to the turn-3 edge, -x to turn 1 (left / right were
// the wrong way round with the guessed default), +y = turn 0, -y = turn 2 (upside down was right)
static motion::Tracker gMotion(motion::Axes{3, 1, 0, 2});
#elif defined(BOARD_SP154)
static LGFX_SP154 lcd;
static I2cBus i2c;       // I2C0 15 / 14: the ES8311
static I2cBus i2cTouch;  // I2C1 11 / 7: the CST816D (the -Touch units)
static TouchCST816 touch;
#elif defined(BOARD_ZHENGCHEN) || defined(BOARD_CHDBOX)
static LGFX_ST7789_320 lcd;
static I2cBus i2c;          // one bus: ES8311, ES7210 (+ PCA9557 on the Zhengchen board, FT6336 on the CHD box)
static TouchFT6336 touch;   // the Zhengchen board has none: begin() finds nothing, ok() stays false
#if defined(BOARD_ZHENGCHEN)
static Pca9557 gExpander;
#endif
#elif defined(BOARD_JC3248W535)
static LGFX_JC3248W535 lcd;
static I2cBus i2c;
static TouchAXS15231B touch;
#elif defined(BOARD_ES3C35P)
static LGFX_ES3C35P lcd;
static I2cBus i2c;
static TouchST77922 touch;
#else
static LGFX_ES3C28P lcd;
static I2cBus i2c;
static TouchFT6336 touch;
#endif
static AudioManager audio;
static Storage storage;
static AgentController agent;
#if RGB_LED_PIN >= 0
static Adafruit_NeoPixel rgbLed(RGB_LED_COUNT, RGB_LED_PIN, NEO_GRB + NEO_KHZ800);
#endif

// ============================================================
// UI commands from the serial console (executed in the UI task)
// ============================================================

struct UiCommand {
    enum Type : uint8_t { Tap, Long, Drag, Open, Type, Back, Home, Shot, Rotate, Invert, Panel } type;
    int16_t x0, y0, x1, y1;
    char text[200];
};
static QueueHandle_t uiQueue;
static volatile bool shotRequested = false;

// Dump the sprite right after a complete frame (called from the UI task)
static void dumpScreenshot() {
    size_t len = 0;
    const uint8_t* fb = gUi.frameBuffer(len);
    Serial.printf("SCREENSHOT %d %d %u\n", gUi.frameWidth(), gUi.frameHeight(), (unsigned)len);
    // One write: HWCDC keeps its TX lock for the whole frame, so other tasks' log lines wait
    // (≤ tx timeout) instead of landing inside the image. The PC app checks the END trailer.
    if (fb) Serial.write(fb, len);
    Serial.print("\nEND\n");
}

static void panelCommand(const UiCommand& c);  // T230 (Waveshare 1.54): console `lcd`, below

// T248: what the screen shows now, for the assistant (tool `screen`, get_device_status) - the UI task sets it each loop
// (the user: "it said the window was closed, it was not")
static Screen* volatile gScreenTop = nullptr;
static volatile bool gScreenAtRoot = true;
static const char* screenName() {
    Screen* const s = gScreenTop;
    if (gScreenAtRoot) return agent.powerSave() ? "home face (dimmed clock, screen rest)" : "home face";
#if defined(BOARD_ZHENGCHEN)
    if (s == &gKeySettings) return "settings window (keys: VOL+ = next, VOL- = change, BOOT = out)";  // T259
#else
    if (s == &gKeySettings) return "settings window (one key: press = next, two presses = change, hold = out)";
#endif
    if (s == &gRadioUi) return "radio / music player";
    if (s == &gLangUi) return "language window (translation / lessons / meeting notes)";  // T258
    if (s == &gCard) return "info card";
    if (s == &gSignalCard) return "market signal card";
    if (s == &gNavUi) return "navigation";
    if (s == &gKeyboard) return "keyboard";
    return "settings menu";
}

static void postUi(const UiCommand& c) {
    UiCommand* p = new UiCommand(c);
    if (xQueueSend(uiQueue, &p, 0) != pdTRUE) delete p;
}

static void runUiCommands() {
    UiCommand* c;
    while (xQueueReceive(uiQueue, &c, 0) == pdTRUE) {
        switch (c->type) {
            case UiCommand::Tap: gUi.injectTap(c->x0, c->y0); break;
            case UiCommand::Long: gUi.injectLongPress(c->x0, c->y0); break;
            case UiCommand::Drag: gUi.injectDrag(c->x0, c->y0, c->x1, c->y1); break;
            case UiCommand::Open:  // T248: also what the assistant opens (tool `screen`)
                if (!strcmp(c->text, "keysettings")) {
                    if (gKeySettings.count() && gUi.top() != &gKeySettings) {
                        gUi.popToRoot();
                        gUi.push(&gKeySettings);
                    }
                } else if (!strcmp(c->text, "radio")) {
                    if (gUi.top() != &gRadioUi) gUi.push(&gRadioUi);
                } else if (!strcmp(c->text, "language")) {
                    if (gUi.top() != &gLangUi) {
                        gLangUi.openAt(LangScreen::Page::Home);
                        gUi.push(&gLangUi);
                    }
                } else {
                    settingsui::openPage(c->text);
                }
                break;
            case UiCommand::Type:
                if (gUi.top() == &gKeyboard) gKeyboard.typeText(c->text);
                break;
            case UiCommand::Back: gUi.pop(); break;
            case UiCommand::Home: gUi.popToRoot(); break;
            case UiCommand::Shot: shotRequested = true; break;
            case UiCommand::Rotate: gUi.setRotation((uint8_t)c->x0); break;
            case UiCommand::Invert: gUi.setInvert(c->x0 != 0); break;
            case UiCommand::Panel: panelCommand(*c); break;
        }
        delete c;
    }
}

// ============================================================
// Battery (LiPo via 1:2 divider on GPIO 9)
// ============================================================

// T170: one voltage is all there is, and it lies on both sides (the charger's 4.2 V on USB, the board's sag on
// battery) - util/BatteryGauge.h tells USB from battery by the plug / unplug voltage step (and the PC's USB frames)
// and moves the shown percent at most 1 % a minute: up only on USB, down only on battery.
static batt::Gauge gBattery(50.0f);  // ES3C28P: ~50 mV of board load on the cell
static float gBatteryRawMv = -1;

static void updateBattery(uint32_t now) {
    uint32_t sumMv = 0;
    for (int i = 0; i < 16; i++) sumMv += analogReadMilliVolts(VBAT_ADC_PIN);
    gBatteryRawMv = (sumMv / 16.0f) * VBAT_DIVIDER;
#if defined(BOARD_WATCHER)
    bool hostUsb = gExpander.usbPower();  // T235: USB reaches it through a CH342 - the expander's VBUS detect says
#elif ARDUINO_USB_MODE
    bool hostUsb = HWCDC::isPlugged();  // a PC's USB frames on the native port = the cable is in
#else
    bool hostUsb = false;
#endif
#if defined(BAT_CHARGE_PIN) && defined(BAT_CHARGE_ACTIVE)
    const bool chargerActive = digitalRead(BAT_CHARGE_PIN) == BAT_CHARGE_ACTIVE;  // T244: the Spotpear's is HIGH
#elif defined(BAT_CHARGE_PIN)
    const bool chargerActive = digitalRead(BAT_CHARGE_PIN) == LOW;  // T230: LOW while actively charging (implies USB + cell)
#elif defined(BAT_CHARGE_EXPANDER)
    const bool chargerActive = gExpander.charging();  // T233: expander P0.0 CHRG_DET (read by the input task)
#else
    const bool chargerActive = false;
#endif
    gBattery.update(gBatteryRawMv, hostUsb, now, chargerActive);
    const uint8_t mode = gSettings.get().batteryMode;
    const int pct = gBattery.display(mode);
    agent.setBattery(pct, pct >= 0 && gBattery.charging());
}

static void printBattery() {
    static const char* const kSrc[] = {"unknown", "usb", "battery"};
    Serial.printf("BAT raw %.0f mV | fast %.0f slow %.0f avg %.0f rest %.0f | source %s host %d present %d charging %d"
                  " | target %d shown %d display %d | rise %.0f full %d\n",
                  gBatteryRawMv, gBattery.fastMv(), gBattery.slowMv(), gBattery.avgMv(), gBattery.restMv(),
                  kSrc[(int)gBattery.source()], gBattery.hostUsb(), gBattery.present(), gBattery.charging(),
                  gBattery.target(), gBattery.shown(), gBattery.display(gSettings.get().batteryMode),
                  gBattery.riseMv(), gBattery.full());
}

// ============================================================
// Tasks
// ============================================================

#if defined(BOARD_WATCHER)
// ============================================================
// T233: SenseCAP Watcher - the knob (A / B on 41 / 42, its button on the expander), the power rails
// ============================================================

// Quadrature edges of the knob, counted by an interrupt on both lines (+1 / -1 for each valid step of the Gray
// code); kKnobEdgesPerStep edges = one click of the knob (console `knob` shows the raw count to check it)
static constexpr int kKnobEdgesPerStep = 4;
static volatile int32_t gKnobEdges = 0;
static volatile uint8_t gKnobState = 0;
static void IRAM_ATTR knobIsr() {
    static DRAM_ATTR const int8_t kStep[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
    const uint8_t cur = (uint8_t)((gpio_get_level((gpio_num_t)KNOB_A) << 1) | gpio_get_level((gpio_num_t)KNOB_B));
    gKnobEdges = gKnobEdges + kStep[(gKnobState << 2) | cur];
    gKnobState = cur;
}

enum WatcherEvent : uint8_t { kKnobUp, kKnobDown, kButtonShort, kButtonLong, kButtonHolding, kButtonOff };
static QueueHandle_t gWatcherQueue = nullptr;

/** Every 10 ms: the expander's inputs (the knob button, the charger) and the knob's clicks -> gWatcherQueue. */
static void watcherInputTask(void*) {
    static constexpr uint32_t kLongMs = 1500, kHintMs = 3000, kOffMs = 5000;
    auto post = [](WatcherEvent e) { xQueueSend(gWatcherQueue, &e, 0); };
    bool armed = false;  // the press that switched the board on is not a click
    bool down = false, longSent = false, hintSent = false, offSent = false;
    uint32_t at = 0;
    int32_t used = 0;
    for (;;) {
        const uint32_t now = millis();
        gExpander.readInputs();
        const bool pressed = gExpander.knobPressed();
        if (!armed) {
            armed = !pressed;
        } else if (pressed && !down) {
            down = true;
            longSent = hintSent = offSent = false;
            at = now;
        } else if (pressed && down) {
            const uint32_t held = now - at;
            if (!longSent && held >= kLongMs) {
                longSent = true;
                post(kButtonLong);
            }
            if (!hintSent && held >= kHintMs) {
                hintSent = true;
                post(kButtonHolding);
            }
            if (!offSent && held >= kOffMs) {
                offSent = true;
                post(kButtonOff);
            }
        } else if (!pressed && down) {
            down = false;
            if (!longSent && now - at > 30) post(kButtonShort);
        }
        const int32_t edges = gKnobEdges;
        while (edges - used >= kKnobEdgesPerStep) {
            used += kKnobEdgesPerStep;
            post(kKnobUp);
        }
        while (used - edges >= kKnobEdgesPerStep) {
            used -= kKnobEdgesPerStep;
            post(kKnobDown);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void setAiVolumeStep(int delta) {
    int v = 0;
    gSettings.update([&](SettingsData& d) {
        d.aiVolume = (uint8_t)constrain((int)d.aiVolume + delta, 10, 100);
        v = d.aiVolume;
    });
    char hint[32];
    snprintf(hint, sizeof(hint), "เสียง %d%%", v);
    gUi.setToast(hint, 1500);
}

/** Off: close Live + flush memory, chips to sleep, every rail off, SYSTEM last. Still running = USB power: deep
 *  sleep until the knob button (the expander's INT on GPIO 2) - the next boot switches the rails on again. */
static void watcherPowerOff() {
    gUi.popToRoot();
    gUi.setToast(nullptr, 0);
    gFace.setSystemText("กำลังปิดเครื่อง…", 0);
    gUi.frame(millis());
    gRadio.stop();
    agent.requestShutdown();
    const uint32_t t0 = millis();
    while (!agent.shutdownReady() && millis() - t0 < 2500) delay(20);
    audio.sleep();  // ES8311 + ES7243E down
    gExpander.set(Tca9555::kCodecPa, false);
    delay(60);
    gUi.setBrightness(0);
    lcd.sleep();
    gExpander.set(Tca9555::kLcdPower | Tca9555::kAiChip | Tca9555::kSdPower | Tca9555::kGrove, false);
    gExpander.set(Tca9555::kSystem, false);  // on battery the board goes off here
    delay(600);  // still here: USB power
    while (gExpander.readInputs() && gExpander.knobPressed()) delay(10);  // wake on the next press, not this one
    delay(50);
    gExpander.readInputs();  // clears the INT line
    rtc_gpio_pullup_en((gpio_num_t)EXPANDER_INT);
    esp_sleep_enable_ext0_wakeup((gpio_num_t)EXPANDER_INT, 0);
    esp_deep_sleep_start();
}

/** The knob: turn = the assistant's volume (5 % a click) · button: short = talk / back, held 1.5 s = settings menu,
 *  held 5 s = power off (a hint from 3 s). */
static void watcherInputs() {
    if (!gWatcherQueue) {
        gWatcherQueue = xQueueCreate(16, sizeof(WatcherEvent));
        xTaskCreatePinnedToCore(watcherInputTask, "knob", 3072, nullptr, 7, nullptr, 1);  // sleeps 10 ms a turn
        return;
    }
    WatcherEvent e;
    while (xQueueReceive(gWatcherQueue, &e, 0) == pdTRUE) {
        switch (e) {
            case kKnobUp: setAiVolumeStep(5); break;
            case kKnobDown: setAiVolumeStep(-5); break;
            case kButtonShort:
                if (gUi.atRoot()) agent.uiTap();
                else gUi.pop();
                break;
            case kButtonLong:
                if (gUi.atRoot()) settingsui::openMenu();
                break;
            case kButtonHolding: gUi.setToast("ค้างไว้เพื่อปิดเครื่อง…", 2000); break;
            case kButtonOff: watcherPowerOff(); break;
        }
    }
}
#endif  // BOARD_WATCHER

#if defined(BOARD_WS154)
// ============================================================
// T230: Waveshare 1.54 - three keys, the power latch, the IMU
// ============================================================

/** Off: cleanly close Live + flush memory, sleep peripherals, release the power latch; on USB deep-sleep until PWR. */
static void ws154PowerOff() {
    gUi.popToRoot();
    gUi.setToast(nullptr, 0);
    gFace.setSystemText("กำลังปิดเครื่อง…", 0);
    gUi.frame(millis());
    gRadio.stop();
    agent.requestShutdown();
    // Wait up to 2.5 s for Gemini Live close + SD/NVS memory flush so cutting battery power never corrupts files
    const uint32_t t0 = millis();
    while (!agent.shutdownReady() && millis() - t0 < 2500) delay(20);
    audio.sleep();  // PA off + ES8311 & ES7210 power down (no pop, low USB sleep draw)
    delay(60);
    gUi.setBrightness(0);
    lcd.sleep();    // ST7789 DISPOFF + SLPIN
    touch.sleep();  // CST816S auto-sleep / deep sleep
    imu.sleep();    // QMI8658 accel + gyro off
    digitalWrite(BAT_LATCH_PIN, LOW);
    delay(600);  // still here: USB power
    while (digitalRead(KEY_POWER) == LOW) delay(10);  // wake on the next press, not this one
    rtc_gpio_hold_en((gpio_num_t)BAT_LATCH_PIN);      // keep latch LOW across deep sleep
    esp_sleep_enable_ext0_wakeup((gpio_num_t)KEY_POWER, 0);
    rtc_gpio_pullup_en((gpio_num_t)KEY_POWER);
    esp_deep_sleep_start();
}

static void setAiVolumeStep(int delta) {
    int v = 0;
    gSettings.update([&](SettingsData& d) {
        d.aiVolume = (uint8_t)constrain((int)d.aiVolume + delta, 10, 100);
        v = d.aiVolume;
    });
    char hint[32];
    snprintf(hint, sizeof(hint), "เสียง %d%%", v);
    gUi.setToast(hint, 1500);
}

/** VOL- (BOOT): short = quieter, long = settings menu · VOL+: short = louder, long = mic on / off ·
 *  PWR: short (< 0.6 s) = mic on / off (back in a menu), held 2 s = power off (a hint from 0.6 s; let go between
 *  0.6 and 2 s = nothing - the user held it "long" and got the mic toggled with the old 3 s). */
// T230: every edge of the three keys, timed by an interrupt. The key task reads them from here: a press is measured
// from its own edges, so it is right even when the task runs late (the agent task, priority 5 on the same core, held
// it for a whole short press while it reconnected: "PWR toggles the mic 3-4 times, then nothing"). Edge ring: 32.
struct KeyEdge {
    uint32_t at;
    uint8_t key, low;
};
static volatile KeyEdge gKeyEdges[32];
static volatile uint32_t gKeyEdgeN = 0;
static volatile uint32_t gPwrEdges = 0;  // (console "keys log")
static DRAM_ATTR const int kKeyPins[3] = {BOOT_BUTTON, KEY_VOL_UP, KEY_POWER};
static void IRAM_ATTR keyEdgeIsr(void* arg) {
    const uint8_t k = (uint8_t)(uintptr_t)arg;
    const uint32_t n = gKeyEdgeN;
    volatile KeyEdge& e = gKeyEdges[n & 31];
    e.at = (uint32_t)(esp_timer_get_time() / 1000ULL);  // IRAM-safe (safe during NVS / OTA flash writes)
    e.key = k;
    e.low = gpio_get_level((gpio_num_t)kKeyPins[k]) == 0;
    __sync_synchronize();
    gKeyEdgeN = n + 1;
    if (k == 2) gPwrEdges = gPwrEdges + 1;
}

// the last 16 key events, kept for console "keys log" (pressed while nobody watched the serial port)
static char gKeyLog[16][56];
static uint32_t gKeyLogN = 0;
static void keyLog(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char* line = gKeyLog[gKeyLogN++ & 15];
    const int n = snprintf(line, sizeof(gKeyLog[0]), "%7lus ", (unsigned long)(millis() / 1000));
    vsnprintf(line + n, sizeof(gKeyLog[0]) - n, fmt, ap);
    va_end(ap);
    Serial.printf("[Keys] %s\n", line);
}

// T230: the keys are sampled every 10 ms by their own task (the UI task looked at them once a frame - 70-100 ms in
// a menu - and missed short presses: "the keys do nothing"); it only queues what happened, the UI task acts on it
enum KeyEvent : uint8_t { kVolDownShort, kVolDownLong, kVolUpShort, kVolUpLong, kPwrShort, kPwrHolding, kPwrLong };
static QueueHandle_t gKeyQueue = nullptr;

static void keyTask(void*) {
    struct Key {
        uint32_t longMs;
        bool down, fired, warned;
        uint32_t at;
    };
    static Key keys[3] = {{1500, false, false, false, 0}, {1500, false, false, false, 0}, {2000, false, false, false, 0}};
    static constexpr uint32_t kPowerShortMs = 600, kBounceMs = 25;
    static const char* const kName[3] = {"VOL-", "VOL+", "PWR"};
    bool powerArmed = digitalRead(KEY_POWER) == HIGH;  // the press that switched the board on is not a click
    uint32_t seen = gKeyEdgeN;
    auto post = [](KeyEvent e) { xQueueSend(gKeyQueue, &e, 0); };
    for (;;) {
        // the edges since the last look, in order (a bounce = a level that lasted under kBounceMs is dropped)
        while (seen != gKeyEdgeN) {
            KeyEdge e;
            e.at = gKeyEdges[seen & 31].at;
            e.key = gKeyEdges[seen & 31].key;
            e.low = gKeyEdges[seen & 31].low;
            seen++;
            if (e.key > 2) continue;
            Key& k = keys[e.key];
            if (e.key == 2 && !powerArmed) {
                if (!e.low) powerArmed = true;
                continue;
            }
            if (e.low && !k.down) {
                k.down = true;
                k.fired = k.warned = false;
                k.at = e.at;
            } else if (!e.low && k.down) {
                const uint32_t held = e.at - k.at;
                if (held < kBounceMs) continue;  // still the same press
                k.down = false;
                keyLog("%s %lu ms%s", kName[e.key], (unsigned long)held, k.fired ? " (long)" : "");
                if (!k.fired && (e.key != 2 || held < kPowerShortMs)) {
                    post(e.key == 0 ? kVolDownShort : (e.key == 1 ? kVolUpShort : kPwrShort));
                }
            }
        }
        // held: the long press (and the PWR hint) by the time since its edge
        const uint32_t now = millis();
        for (int i = 0; i < 3; i++) {
            Key& k = keys[i];
            if (!k.down || k.fired) continue;
            if (digitalRead(kKeyPins[i]) == HIGH && now - k.at > 100 && seen == gKeyEdgeN) {
                k.down = false;  // an up edge was lost: let it go
                continue;
            }
            const uint32_t held = now - k.at;
            if (i == 2 && !k.warned && held >= kPowerShortMs) {
                k.warned = true;
                post(kPwrHolding);
            }
            if (held >= k.longMs) {
                k.fired = true;
                keyLog("%s long", kName[i]);
                post(i == 0 ? kVolDownLong : (i == 1 ? kVolUpLong : kPwrLong));
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/** What the key task saw, done in the UI task. */
static void ws154Keys(uint32_t now) {
    (void)now;
    if (!gKeyQueue) {
        gKeyQueue = xQueueCreate(8, sizeof(KeyEvent));
        xTaskCreatePinnedToCore(keyTask, "keys", 3072, nullptr, 7, nullptr, 1);  // above the agent (5): it sleeps 10 ms
        return;
    }
    KeyEvent e;
    while (xQueueReceive(gKeyQueue, &e, 0) == pdTRUE) {
        switch (e) {
            case kVolDownShort: setAiVolumeStep(-10); break;
            case kVolUpShort: setAiVolumeStep(10); break;
            case kVolDownLong:
                if (gUi.atRoot()) settingsui::openMenu();
                break;
            case kVolUpLong:
                gUi.setToast(agent.micMuted() ? "เปิดไมค์" : "ปิดไมค์", 1500);
                agent.uiToggleMic();
                break;
            case kPwrHolding: gUi.setToast("ค้างไว้เพื่อปิดเครื่อง…", 1600); break;
            case kPwrLong: ws154PowerOff(); break;
            case kPwrShort:
                if (gUi.atRoot()) {  // the user: PWR once = mic off, once more = mic on (no mic icon on the face)
                    gUi.setToast(agent.micMuted() ? "เปิดไมค์" : "ปิดไมค์", 1500);
                    agent.uiToggleMic();
                } else {
                    gUi.pop();
                }
                break;
        }
    }
}

/** The IMU every 20 ms: auto-rotate, a shake = a tap, a pick-up wakes the clock face, the tilt moves the circle. */
static void ws154Motion(uint32_t now) {
    static uint32_t last = 0;
    if (!imu.ok() || now - last < 20) return;
    last = now;
    float ax, ay, az, gx, gy, gz;
    if (!imu.read(ax, ay, az, gx, gy, gz)) return;
    const motion::Event ev = gMotion.update(ax, ay, az, now);
    if (ev.turned && gSettings.get().autoRotate) gUi.setTurn(gMotion.turn());
    // Rotate gravity into logical screen axes (same transform as flick below) so tilt shifts match every orientation
    auto toScreen = [&](float sx, float sy, float& lx, float& ly) {
        const float vx = -sx, vy = -sy;
        switch (gUi.turn()) {
            case 1: lx = vy, ly = -vx; break;
            case 2: lx = -vx, ly = -vy; break;
            case 3: lx = -vy, ly = vx; break;
            default: lx = vx, ly = vy; break;
        }
    };
    float tx, ty;
    toScreen(gMotion.gx(), gMotion.gy(), tx, ty);
    gFace.setTilt(constrain(tx, -1.0f, 1.0f), constrain(ty, -1.0f, 1.0f));
    if ((ev.flick || ev.shake) && gUi.top() == &gRadioUi) {
        // T231: on the music player a flick / shake to the left or right = the previous / next song.
        float lx, ly;
        toScreen(ev.fx, ev.fy, lx, ly);
        const bool sideways = fabsf(lx) > 1.4f * fmaxf(fabsf(ly), fabsf(ev.fz));
        Serial.printf("[Motion] %s on the player: push x %.2f y %.2f z %.2f (screen) -> %s\n",
                      ev.shake ? "shake" : "flick", lx, ly, ev.fz,
                      sideways ? (lx > 0 ? "next" : "previous") : "not sideways");
        if (sideways) gRadioUi.requestStep(lx > 0 ? 1 : -1);
        agent.uiActivity();
    } else if (ev.shake) {
        gFace.poke();
        if (gUi.atRoot()) agent.uiTap();
    } else if (ev.moved) {
        if (agent.powerSave()) agent.uiTap();
        else agent.uiActivity();
    }
}

// T230: panel register sets to compare on the real screen (the user: "paler than the screenshots") - console `lcd`
struct PanelVariant {
    uint8_t preset, gamset;
    const char* label;
};
static const PanelVariant kPanelVariants[] = {
    {0, 0, "A  โรงงาน"},
    {1, 0, "B  Waveshare"},
    {2, 0, "C  LovyanGFX"},
    {0, 4, "D  โรงงาน + gamma 2.5 (ค่าเริ่มต้น)"},  // = what the panel boots with (LGFX_WS154.hpp)
    {1, 4, "E  Waveshare + gamma 2.5"},
};
static constexpr uint8_t kPanelVariantCount = sizeof(kPanelVariants) / sizeof(kPanelVariants[0]);
static uint8_t gPanelVariant = 3;  // D: the boot default (the user's pick, 2026-11-21)

static void applyPanelVariant(uint8_t v) {  // (UI task: between frames)
    gPanelVariant = v % kPanelVariantCount;
    const PanelVariant& p = kPanelVariants[gPanelVariant];
    ws154panel::apply(lcd, p.preset, p.gamset, gSettings.get().lcdInvert);
    Serial.printf("LCD variant %s (registers %s, gamset %u)\n", p.label, ws154panel::presetName(p.preset), p.gamset);
}

/** A test pattern for judging the panel: 16 grey steps, the six colours full and at 1/4, the face's cyan-magenta
 *  ramp, the darkest steps of each primary. `lcd cycle` steps through the variants every 7 s (three rounds). */
class PanelTestScreen : public Screen {
public:
    bool cycling = false;
    uint32_t nextMs = 0;
    uint8_t rounds = 0;

    void tick(uint32_t now, float) override {
        if (!cycling || (int32_t)(now - nextMs) < 0) return;
        nextMs = now + 7000;
        const uint8_t next = (gPanelVariant + 1) % kPanelVariantCount;
        if (next == 0 && ++rounds >= 3) {
            cycling = false;
            Serial.println("LCD cycle done");
        }
        applyPanelVariant(next);
    }
    // the user steps through the variants with a finger: tap = the next one; hold or swipe = back to the face (the
    // variant stays until the next boot or `lcd <A-E>`)
    void onTouch(const TouchEvent& e) override {
        if (e.type == TouchEvent::Tap) {
            cycling = false;
            applyPanelVariant((gPanelVariant + 1) % kPanelVariantCount);
        } else if (e.type == TouchEvent::LongPress ||
                   (e.type == TouchEvent::Up && abs(e.x - e.startX) > 60 && abs(e.x - e.startX) > abs(e.y - e.startY))) {
            cycling = false;
            gUi.pop();
        }
    }
    void draw(LGFX_Sprite& c) override {
        c.fillScreen(0x0000);
        gUi.drawFitted(c, kPanelVariants[gPanelVariant].label, 120, 16, 232, gUi.thai26(), 0xFFFF,
                       textdatum_t::middle_center);
        for (int i = 0; i < 16; i++) {  // grey 0..255 in 16 steps
            const uint8_t v = (uint8_t)(i * 17);
            c.fillRect(i * 15, 34, 15, 34, c.color565(v, v, v));
        }
        static const uint8_t kCol[6][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {0, 255, 255}, {255, 0, 255}, {255, 255, 0}};
        for (int i = 0; i < 6; i++) {
            c.fillRect(i * 40, 72, 40, 40, c.color565(kCol[i][0], kCol[i][1], kCol[i][2]));
            c.fillRect(i * 40, 114, 40, 30, c.color565(kCol[i][0] / 4, kCol[i][1] / 4, kCol[i][2] / 4));
        }
        for (int x = 0; x < 240; x++) {  // the face's ramp: cyan -> violet -> magenta
            const float u = x / 239.0f;
            const uint8_t r = (uint8_t)(u < 0.5f ? u * 2 * 140 : 140 + (u - 0.5f) * 2 * 115);
            const uint8_t g = (uint8_t)(u < 0.5f ? 255 - u * 2 * 200 : 55 - (u - 0.5f) * 2 * 55);
            const uint8_t b = (uint8_t)(u < 0.5f ? 255 : 255 - (u - 0.5f) * 2 * 100);
            c.drawFastVLine(x, 148, 34, c.color565(r, g, b));
        }
        for (int i = 0; i < 8; i++) {  // the darkest steps (0..56) of red, green, blue: are they told apart from black?
            const uint8_t v = (uint8_t)(i * 8);  // (RGB565: the 5-bit levels 0..7 of red / blue)
            c.fillRect(i * 30, 186, 30, 16, c.color565(v, 0, 0));
            c.fillRect(i * 30, 203, 30, 16, c.color565(0, v, 0));
            c.fillRect(i * 30, 220, 30, 20, c.color565(0, 0, v));
        }
    }
};
static PanelTestScreen gPanelTest;

// x1: 0 = switch to variant x0, 1 = show the test pattern, 2 = test pattern + cycle, 3 = raw bytes (text: cmd data..)
static void panelCommand(const UiCommand& c) {
    if (c.x1 == 3) {
        uint8_t b[16];
        int n = 0;
        for (const char* p = c.text; *p && n < 16;) {
            char* end = nullptr;
            const long v = strtol(p, &end, 16);
            if (end == p) break;
            b[n++] = (uint8_t)v;
            p = end;
        }
        if (!n) return;
        lcd.startWrite();
        lcd.writeCommand(b[0]);
        for (int i = 1; i < n; i++) lcd.writeData(b[i]);
        lcd.endWrite();
        Serial.printf("LCD raw cmd %02X + %d bytes\n", b[0], n - 1);
        return;
    }
    if (c.x1 == 0) {
        applyPanelVariant((uint8_t)c.x0);
        return;
    }
    if (gUi.top() != &gPanelTest) gUi.push(&gPanelTest);
    if (c.x1 == 2) {
        gPanelTest.cycling = true;
        gPanelTest.rounds = 0;
        gPanelTest.nextMs = millis() + 7000;
        applyPanelVariant(0);
    }
}
#elif defined(BOARD_SP154)
// ============================================================
// T244: Spotpear 1.54 (muma) - one key (BOOT), the power latch on GPIO 3, touch only on the -Touch units
// ============================================================

static bool gSpTouch = false;  // the CST816D answered after its reset (setup)

/** Off: close Live + flush memory, chips to sleep, release the latch (on battery the board goes off here). Still
 *  running = USB power: deep sleep until the BOOT key (the next boot holds the latch again). */
static void sp154PowerOff() {
    gUi.popToRoot();
    gUi.setToast(nullptr, 0);
    gFace.setSystemText("กำลังปิดเครื่อง…", 0);
    gUi.frame(millis());
    gRadio.stop();
    agent.requestShutdown();
    const uint32_t t0 = millis();  // Live close + SD / NVS flush: cutting the battery never corrupts files
    while (!agent.shutdownReady() && millis() - t0 < 2500) delay(20);
    audio.sleep();  // PA off + ES8311 down
    delay(60);
    gUi.setBrightness(0);
    lcd.sleep();  // ST7789 DISPOFF + SLPIN
    if (gSpTouch) touch.sleep();
    digitalWrite(BAT_LATCH_PIN, LOW);
    delay(600);  // still here: USB power
    while (digitalRead(BOOT_BUTTON) == LOW) delay(10);  // wake on the next press, not this one
    delay(50);
    rtc_gpio_hold_en((gpio_num_t)BAT_LATCH_PIN);  // the latch stays LOW through the deep sleep
    esp_sleep_enable_ext0_wakeup((gpio_num_t)BOOT_BUTTON, 0);
    rtc_gpio_pullup_en((gpio_num_t)BOOT_BUTTON);
    esp_deep_sleep_start();
}

// The BOOT key's edges, timed by an interrupt (as the Waveshare's keys, T230: a press is measured from its own edges,
// right even when the key task runs late)
struct BootEdge {
    uint32_t at;
    uint8_t low;
};
static volatile BootEdge gBootEdges[16];
static volatile uint32_t gBootEdgeN = 0;
static void IRAM_ATTR bootEdgeIsr() {
    const uint32_t n = gBootEdgeN;
    volatile BootEdge& e = gBootEdges[n & 15];
    e.at = (uint32_t)(esp_timer_get_time() / 1000ULL);  // IRAM-safe (safe during NVS / OTA flash writes)
    e.low = gpio_get_level((gpio_num_t)BOOT_BUTTON) == 0;
    __sync_synchronize();
    gBootEdgeN = n + 1;
}

enum SpKey : uint8_t { kSpShort, kSpLong, kSpHolding, kSpOff };
struct SpKeyEvent {
    SpKey key;
    uint32_t at;  // millis of the release (short) - T247: two presses are told apart by it, not by when the UI looks
};
static QueueHandle_t gSpKeyQueue = nullptr;

/** Every 10 ms: the BOOT key's presses -> gSpKeyQueue (short / held 1.5 s / held 3 s = the hint / held 5 s = off). */
static void spKeyTask(void*) {
    static constexpr uint32_t kBounceMs = 25, kLongMs = 1500, kHintMs = 3000, kOffMs = 5000;
    bool armed = digitalRead(BOOT_BUTTON) == HIGH;  // held through the boot (woken by it): not a press
    bool down = false, longSent = false, hintSent = false;
    uint32_t at = 0, seen = gBootEdgeN;
    auto post = [](SpKey k, uint32_t when = 0) {
        const SpKeyEvent e{k, when ? when : (uint32_t)millis()};
        xQueueSend(gSpKeyQueue, &e, 0);
    };
    for (;;) {
        while (seen != gBootEdgeN) {
            const uint32_t edgeAt = gBootEdges[seen & 15].at;
            const bool low = gBootEdges[seen & 15].low;
            seen++;
            if (!armed) {
                if (!low) armed = true;
                continue;
            }
            if (low && !down) {
                down = true;
                longSent = hintSent = false;
                at = edgeAt;
            } else if (!low && down) {
                const uint32_t held = edgeAt - at;
                if (held < kBounceMs) continue;  // still the same press
                down = false;
                Serial.printf("[Keys] BOOT %lu ms%s\n", (unsigned long)held, longSent ? " (long)" : "");
                if (!longSent) post(kSpShort, edgeAt);
            }
        }
        if (down) {
            const uint32_t now = millis();
            if (digitalRead(BOOT_BUTTON) == HIGH && now - at > 100 && seen == gBootEdgeN) {
                down = false;  // an up edge was lost: let it go
            } else {
                const uint32_t held = now - at;
                if (!longSent && held >= kLongMs) {
                    longSent = true;
                    post(kSpLong);
                }
                if (!hintSent && held >= kHintMs) {
                    hintSent = true;
                    post(kSpHolding);
                }
                if (held >= kOffMs) {
                    down = false;
                    post(kSpOff);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void spLiveCommand(UiLiveCmd::Op op) {
    UiLiveCmd c;
    c.op = op;
    agent.uiLiveCommand(c);
}

/** BOOT: short = talk / stop / wake (back in a menu) · held 1.5 s = the settings menu (touch units) or mic on / off
 *  (no touch: a menu could not be used) · held 5 s = power off (a hint from 3 s). Done in the UI task.
 *  T247 (the user's scheme) - the interpreter on: one press = swap the languages, two presses = stop it (the assistant
 *  back, to take a command: another language, close the mode); stopped with its window still open: one press = home
 *  and the mode closed. (It used to go back to the face with the interpreter still on, and "หยุดแปล" was misheard.)
 *  T250: two presses on the home face = the settings window (one press still talks / wakes, after the 0.4 s wait; at once
 *  while an alarm rings or the assistant speaks - stopping them is not held back). */
static void sp154Keys() {
    static constexpr uint32_t kDoubleMs = 400;
    static uint32_t pendingAt = 0;  // a press (interpreter / settings window / home face) waiting for a second one
    static bool pendingHome = false;  // T250: that press was on the home face - one press only = the assistant (uiTap)
    static UiLiveState ls;          // (not on the UI task's stack: ~560 B)
    if (!gSpKeyQueue) {
        gSpKeyQueue = xQueueCreate(8, sizeof(SpKeyEvent));
        xTaskCreatePinnedToCore(spKeyTask, "keys", 3072, nullptr, 7, nullptr, 1);  // above the agent (5): sleeps 10 ms
        return;
    }
    agent.uiLiveState(ls);
    const bool interp = ls.mode == UiLiveState::Interpreter && !ls.pending;
    // T248: the one-key settings window (the C3's scheme): one press = next item, two = change it, held = out
    const bool keyMenu = gUi.top() == &gKeySettings;
    // T250: the home face waits for a second press (= the settings window), unless a press must act now
    const bool homeDouble = !keyMenu && !interp && gUi.atRoot() && gKeySettings.count() && !agent.ringing() &&
                            agent.state() != AVATAR_SPEAKING;
    SpKeyEvent e;
    while (xQueueReceive(gSpKeyQueue, &e, 0) == pdTRUE) {
        switch (e.key) {
            case kSpShort:
                if (keyMenu || interp || homeDouble) {
                    if (pendingAt && e.at - pendingAt <= kDoubleMs) {  // the second press
                        pendingAt = 0;
                        pendingHome = false;
                        if (keyMenu) {
                            gKeySettings.change();
                            Serial.printf("[Keys] settings: %s -> %s\n", gKeySettings.label(), gKeySettings.value().c_str());
                        } else if (interp) {  // the interpreter: stop
                            spLiveCommand(UiLiveCmd::Stop);
                            gLangUi.autoOpened = false;  // the window stays: one more press = home
                            gUi.setToast("หยุดแปลแล้ว • สั่งผู้ช่วยได้เลย", 2500);
                            Serial.println("[Keys] interpreter: two presses - stop");
                        } else {  // T250: the home face - the settings window
                            gUi.push(&gKeySettings);
                            Serial.println("[Keys] home: two presses - the settings window");
                        }
                    } else {
                        pendingAt = e.at ? e.at : 1;  // one press, if no second one comes (below)
                        pendingHome = homeDouble;
                    }
                } else if (gUi.top() == &gLangUi && ls.mode != UiLiveState::Meeting) {
                    // the interpreter stopped (or still waiting to start) with its window open: home, the mode closed
                    if (ls.mode != UiLiveState::None) spLiveCommand(UiLiveCmd::Stop);
                    gUi.popToRoot();
                } else if (gUi.atRoot() || (!gSpTouch && gUi.top() == &gRadioUi)) {
                    // T245: no touch = the player cannot be worked by hand, the assistant does it ("ปิดวิทยุ",
                    // "เพลงถัดไป", "เบาลง"): one press on the player wakes it to listen (it went to the face first)
                    agent.uiTap();
                } else {
                    gUi.pop();
                }
                break;
            case kSpLong:
                if (keyMenu) {  // T248: out of the settings window
                    pendingAt = 0;
                    pendingHome = false;
                    gUi.popToRoot();
                } else if (gSpTouch) {
                    if (gUi.atRoot()) settingsui::openMenu();
                } else {
                    gUi.setToast(agent.micMuted() ? "เปิดไมค์" : "ปิดไมค์", 1500);
                    agent.uiToggleMic();
                }
                break;
            case kSpHolding: gUi.setToast("ค้างไว้เพื่อปิดเครื่อง…", 2200); break;
            case kSpOff: sp154PowerOff(); break;
        }
    }
    if (pendingAt && (int32_t)(millis() - pendingAt) > (int32_t)kDoubleMs) {  // one press only
        pendingAt = 0;
        const bool wasHome = pendingHome;
        pendingHome = false;
        if (gUi.top() == &gKeySettings) {
            gKeySettings.next();
        } else if (interp) {
            spLiveCommand(UiLiveCmd::Swap);
            gUi.setToast("สลับภาษา", 1200);
            Serial.println("[Keys] interpreter: one press - swap");
        } else if (wasHome && gUi.atRoot()) {
            agent.uiTap();  // T250: as before (talk / stop / wake), 0.4 s later
        }
    }
}

static void panelCommand(const UiCommand&) {}
#else
static void panelCommand(const UiCommand&) {}
#endif

#if defined(BOARD_ZHENGCHEN)
static bool handleSet(const String& field, const String& value);  // the console's `set` (below)

/**
 * T259 (Zhengchen camera, no touch): VOL+ / VOL- = 10 % up / down of what plays (the radio / a song, else the
 * assistant's voice); in the settings window VOL+ = next item, VOL- = change it. VOL- held 1.5 s = mic on / off.
 * Polled by the UI task (16-40 ms); a press under 30 ms is a bounce.
 */
static void zcKeys(uint32_t now) {
    static const uint8_t kPins[2] = {KEY_VOL_UP, KEY_VOL_DOWN};
    static bool down[2] = {false, false};
    static bool held[2] = {false, false};
    static uint32_t at[2] = {0, 0};
    for (int k = 0; k < 2; k++) {
        const bool b = digitalRead(kPins[k]) == LOW;
        if (b && !down[k]) {
            down[k] = true;
            held[k] = false;
            at[k] = now;
        } else if (b && !held[k] && now - at[k] > 1500) {
            held[k] = true;
            if (k == 1 && gUi.top() != &gKeySettings) {
                gUi.setToast(agent.micMuted() ? "เปิดไมค์" : "ปิดไมค์", 1500);
                agent.uiToggleMic();
                Serial.println("[Keys] VOL- held: mic on / off");
            }
        } else if (!b && down[k]) {
            down[k] = false;
            if (held[k] || now - at[k] < 30) continue;
            if (gUi.top() == &gKeySettings) {
                if (k == 0) gKeySettings.next();
                else gKeySettings.change();
                continue;
            }
            const bool music = gRadio.active() || gMusic.playing();
            const int cur = music ? gSettings.get().volume : gSettings.get().aiVolume;
            const int next = constrain(cur + (k == 0 ? 10 : -10), music ? 0 : 10, 100);
            handleSet(music ? "volume" : "aivolume", String(next));
            char t[64];
            snprintf(t, sizeof(t), "%s %d%%", music ? "เสียงเพลง / วิทยุ" : "เสียงผู้ช่วย", next);
            gUi.setToast(t, 1500);
            Serial.printf("[Keys] %s: %s %d%%\n", k == 0 ? "VOL+" : "VOL-", music ? "volume" : "aivolume", next);
        }
    }
}
#endif

/**
 * T263: console `touch [seconds]` - a customer's ES3C35P showed its screen but did nothing on a touch, and the board is
 * far away: a line per change of finger (down / up, the raw point the UI gets), one every 250 ms while it stays down,
 * then a summary (the ST77922 reader's own counters: reports, valid points, I2C errors).
 */
static volatile uint32_t gTouchLogUntil = 0;
static void touchLog(bool down, int16_t rx, int16_t ry, uint32_t now) {
    static bool was = false;
    static uint32_t lastAt = 0, downs = 0;
    if ((int32_t)(now - gTouchLogUntil) >= 0) {
        gTouchLogUntil = 0;
#if defined(BOARD_ES3C35P)
        char d[160];
        touch.describe(d, sizeof(d));
        Serial.printf("TOUCH done: %lu touch(es) | %s\n", (unsigned long)downs, d);
#else
        Serial.printf("TOUCH done: %lu touch(es) | touch %s\n", (unsigned long)downs, touch.ok() ? "ok" : "not found");
#endif
        was = false;
        downs = 0;
        return;
    }
    if (down != was || (down && now - lastAt >= 250)) {
        if (down && !was) downs++;
        Serial.printf("TOUCH %s raw %d,%d\n", down ? "down" : "up", rx, ry);
        lastAt = now;
    }
    was = down;
}

/** UI task — core 1: touch, BOOT button, console UI commands, rendering. */
static void uiTask(void*) {
    bool bootDown = false;
    uint32_t bootAt = 0, lastBattery = 0;
    bool bootLong = false;
    for (;;) {
        const uint32_t now = millis();
        runUiCommands();

        int16_t rx = 0, ry = 0;
        const bool down = touch.read(rx, ry);
        gUi.handleRawTouch(down, rx, ry, now);
        if (gTouchLogUntil) touchLog(down, rx, ry, now);  // T263: console `touch`

#if defined(BOARD_WS154)
        ws154Keys(now);
        ws154Motion(now);
        (void)bootDown;
        (void)bootAt;
        (void)bootLong;
#elif defined(BOARD_SP154)
        sp154Keys();  // T244: the BOOT key, also power off
        (void)bootDown;
        (void)bootAt;
        (void)bootLong;
#elif defined(BOARD_WATCHER)
        watcherInputs();  // T233: the knob and its button (GPIO 0 is not reachable on the Watcher)
        (void)bootDown;
        (void)bootAt;
        (void)bootLong;
#else
#if defined(BOARD_ZHENGCHEN)
        zcKeys(now);  // T259: VOL+ / VOL-
        // T259 (no touch, as the Spotpear's T247): the interpreter on = BOOT swaps the languages, held stops it
        UiLiveState zls;
        agent.uiLiveState(zls);
        const bool zInterp = zls.mode == UiLiveState::Interpreter && !zls.pending;
        auto zLive = [](UiLiveCmd::Op op) {
            UiLiveCmd c;
            c.op = op;
            agent.uiLiveCommand(c);
        };
#endif
        // BOOT button: short = tap (or back in menus), long (1.5 s) = settings menu
        const bool b = digitalRead(BOOT_BUTTON) == LOW;
        if (b && !bootDown) {
            bootDown = true;
            bootAt = now;
            bootLong = false;
        } else if (b && !bootLong && now - bootAt > 1500) {
            bootLong = true;
#if defined(KEY_SETTINGS_WINDOW)
            // T259: no touch - the key window (VOL+ = next, VOL- = change, BOOT = out) instead of the touch menu
            if (zInterp) {
                zLive(UiLiveCmd::Stop);
                gUi.setToast("หยุดแปล", 1200);
                Serial.println("[Keys] interpreter: BOOT held - stop");
            } else if (gUi.atRoot() && gKeySettings.count()) {
                gUi.push(&gKeySettings);
            }
#else
            if (gUi.atRoot()) settingsui::openMenu();  // always reachable, even with bad touch
#endif
        } else if (!b && bootDown) {
            bootDown = false;
            if (!bootLong && now - bootAt > 30) {
#if defined(BOARD_ZHENGCHEN)
                if (zInterp) {
                    zLive(UiLiveCmd::Swap);
                    gUi.setToast("สลับภาษา", 1200);
                    Serial.println("[Keys] interpreter: BOOT - swap");
                } else if (gUi.top() == &gLangUi && zls.mode != UiLiveState::Meeting) {
                    // the interpreter stopped (or not started yet) with its window open: home, the mode closed
                    if (zls.mode != UiLiveState::None) zLive(UiLiveCmd::Stop);
                    gUi.popToRoot();
                } else if (gUi.atRoot()) {
                    agent.uiTap();
                } else {
                    gUi.pop();
                }
#else
                if (gUi.atRoot()) agent.uiTap();
                else gUi.pop();
#endif
            }
        }
#endif

        // info cards from the web tools: over the face only (never over a menu), closed after a while
        if (gCard.hasPending()) {
            if (gUi.top() == &gCard) {
                gCard.activate();
            } else if (gUi.atRoot() || gUi.top() == &gRadioUi || gUi.top() == &gLangUi) {  // T238: the drill's cards
                gCard.activate();
                gUi.push(&gCard);
            }
        } else if (gUi.top() == &gCard && (gCard.expired(now) || agent.powerSave())) {
            gUi.pop();  // power save: the clock face must not stay hidden under a card
        }
        // T190: a market_anticipation signal pops up over any screen but the keyboard; a minute untouched, or kept
        // (a tap on it) until its ✕ / BOOT. Info cards that come meanwhile wait under it.
        if (gSignalCard.hasPending() && gUi.top() != &gKeyboard) {
            gSignalCard.activate();
            if (gUi.top() != &gSignalCard) gUi.push(&gSignalCard);
        } else if (gUi.top() == &gSignalCard && gSignalCard.expired(now)) {
            gUi.pop();
        }


        // navigation from the phone (wiki 18): its screen over the face
        // (taken only over the face: from a menu it opens once the user is back, if still navigating)
        if (!agent.powerSave() && (gUi.atRoot() || gUi.top() == &gCard || gUi.top() == &gRadioUi) &&
            gPhone.takeNavStarted() && gPhone.nav().fresh(millis())) {
            gUi.popToRoot();
            gUi.push(&gNavUi);
        }
        if (gPhone.takeNavEnded() && gUi.top() == &gNavUi) gUi.pop();

        // T238: the language screen opens by itself when the interpreter / meeting notes start (by voice too) over the
        // face, and closes when the mode ends - unless the user opened it
        {
            static bool liveWas = false;
            static UiLiveState ls;  // (not on the UI task's stack: ~560 B)
            agent.uiLiveState(ls);
            const bool liveOn =
                !ls.pending && (ls.mode == UiLiveState::Interpreter || ls.mode == UiLiveState::Meeting);
            if (liveOn && !liveWas && !agent.powerSave() && (gUi.atRoot() || gUi.top() == &gCard)) {
                gUi.popToRoot();
                gLangUi.openAt(LangScreen::Page::Home);  // the page of the mode that is on
                gUi.push(&gLangUi);
                gLangUi.autoOpened = true;
            } else if (!liveOn && liveWas && gLangUi.autoOpened && gUi.top() == &gLangUi) {
                gUi.pop();
            }
            if (!liveOn) gLangUi.autoOpened = false;
            liveWas = liveOn;
        }

        // radio player screen: opens when a station starts (voice or console) over the face; the power-save
        // clock is the face itself, so the player steps aside while dimmed and comes back on wake
        static bool radioWas = false, radioHidden = false;
        const bool radioOn = gRadio.active();
        if (agent.powerSave()) {
            if (gUi.top() == &gRadioUi) {
                gUi.pop();
                radioHidden = true;
            }
        } else if (radioOn && gUi.atRoot() && (!radioWas || radioHidden)) {
            gUi.push(&gRadioUi);
            radioHidden = false;
        }
        if (!radioOn) radioHidden = false;
        radioWas = radioOn;

        if (now - lastBattery > 1000) {
            lastBattery = now;
            updateBattery(now);
        }
        // power save: dimlevel 0 sleeps the LCD panel (SLPIN); otherwise redraw the clock face only when
        // its displayed content actually changes (1/s for second/colon themes, 1/min for static themes).
        static uint32_t lastFrame = 0, frameMs = 0, lastClockSig = 0;
        static bool wasClockFace = false;
        const bool clockFace = agent.powerSave() && gUi.atRoot();
        const bool wantPanelSleep = clockFace && gSettings.get().dimBrightness == 0;
        if (wantPanelSleep) {
            if (!gUi.panelSleeping()) gUi.setPanelSleep(true);
            if (shotRequested) {
                gUi.frame(now);
                shotRequested = false;
                dumpScreenshot();
            }
            wasClockFace = true;
            gScreenTop = gUi.top();
            gScreenAtRoot = gUi.atRoot();
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        bool wokePanel = false;
        if (gUi.panelSleeping()) {
            gUi.setPanelSleep(false);
            wokePanel = true;
            wasClockFace = false;  // force immediate redraw before restoring backlight
        }
        bool needFrame = shotRequested || wokePanel;
        if (clockFace) {
            const uint32_t sig = gFace.clockSignature(now);
            if (!wasClockFace || sig != lastClockSig) {
                lastClockSig = sig;
                needFrame = true;
            }
        } else {
#if defined(LCD_SQUARE_PANEL)
            // T230: the quiet face (only slow idle waves) at 10 fps instead of ~15: the user found the board running hot
            // (chip ~64 C) - a voice, a touch or the corners bring the full rate back at once (FaceScreen::calm)
            const uint32_t minGap = (gUi.top() == &gFace && gFace.calm(now)) ? 100u : 0u;
#else
            const uint32_t minGap = 0u;
#endif
            if (now - lastFrame >= minGap) needFrame = true;
        }
        wasClockFace = clockFace;
        if (needFrame) {
            lastFrame = now;
            gUi.frame(now);
            frameMs = millis() - now;
            if (wokePanel) {
                const SettingsData s = gSettings.get();
                gUi.setBrightness(clockFace ? s.dimBrightness : s.brightness);
            }
        }
        if (shotRequested) {
            shotRequested = false;
            dumpScreenshot();
        }
        gScreenTop = gUi.top();  // T248: for the assistant's `screen` tool
        gScreenAtRoot = gUi.atRoot();
#if defined(LCD_SQUARE_PANEL)
        // T230: a heavy frame (the sound-wave circle) leaves at least half as long again to the other core-1 tasks
        // (the console the Flasher talks to): it held the core ~90 % of the time before
        const uint32_t rest = clockFace ? 50 : (frameMs / 2 > 16 ? frameMs / 2 : 16);
        vTaskDelay(pdMS_TO_TICKS(rest));
#else
        vTaskDelay(pdMS_TO_TICKS(clockFace ? 50 : 16));
#endif
    }
}

#if RGB_LED_PIN >= 0
/** LED task — core 0: status colors (or the color chosen by control_led). */
static void ledTask(void*) {
    uint32_t lastColor = 0xFFFFFFFFu;
    for (;;) {
        const uint32_t now = millis();
        uint32_t rgb = 0;
        uint32_t color = 0;
        const bool ps = agent.powerSave();
        const AvatarState st = agent.state();
        if (agent.ledOverride(rgb)) {
            color = rgbLed.Color((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
        } else if (ps && st != AVATAR_ERROR) {
            color = 0;  // power save: LED off (saves WS2812 draw + avoids 20 Hz RMT/interrupt wakeups)
        } else {
            const int pulse = (int)(sinf(now / 300.0f) * 50 + 50);
            switch (st) {
                case AVATAR_BOOT: color = rgbLed.Color(50, 50, 50); break;
                case AVATAR_SETUP: color = (now / 800 % 2) ? rgbLed.Color(60, 60, 60) : 0; break;
                case AVATAR_CONNECTING: color = (now / 500 % 2) ? rgbLed.Color(0, 0, 100) : 0; break;
                case AVATAR_IDLE:
                    color = agent.micMuted() ? rgbLed.Color(40, 0, 20) : rgbLed.Color(0, 30, 0);
                    break;
                case AVATAR_LISTENING: color = rgbLed.Color(0, 0, 150); break;
                case AVATAR_THINKING: color = rgbLed.Color(pulse, pulse, 0); break;
                case AVATAR_SPEAKING: color = rgbLed.Color(0, pulse, 0); break;
                case AVATAR_SLEEP: color = rgbLed.Color(pulse / 8, 0, pulse / 5); break;
                case AVATAR_ERROR: color = (now / 250 % 2) ? rgbLed.Color(150, 0, 0) : 0; break;
            }
        }
        if (color != lastColor) {
            lastColor = color;
            rgbLed.setPixelColor(0, color);
            rgbLed.show();
        }
        vTaskDelay(pdMS_TO_TICKS(ps ? 250 : 50));
    }
}
#endif  // RGB_LED_PIN >= 0

// ============================================================
// Serial console: type "help"
// ============================================================

static void printStatus() {
    const SettingsData s = gSettings.get();
    Serial.printf("fw %s | state %d | wifi %s | storage %s | agent \"%s\" voice %s | model %s\n", FIRMWARE_VERSION,
                  (int)agent.state(), agent.wifiConnected() ? "up" : "down", storage.kindName(), s.agentName,
                  s.voice, liveModelId(s.model));
    Serial.printf("heap %u KB (min %u KB) | psram %u KB free | codec %s | touch %s | volume %d | mic %.4f\n",
                  ESP.getFreeHeap() / 1024, ESP.getMinFreeHeap() / 1024, ESP.getFreePsram() / 1024,
#if defined(BOARD_NO_TOUCH)
                  audio.codecReady() ? "ok" : "FAIL", "none", audio.volume(), audio.micLevel());  // T259
#else
                  audio.codecReady() ? "ok" : "FAIL", touch.ok() ? "ok" : "FAIL", audio.volume(), audio.micLevel());
#endif
}

// ---- Machine-readable replies for the PC app (tools/pc_app): one line "<TAG> <json>" ----

// console RX queue: lines with Thai JSON exceed the 256-byte default; a song upload from Studio (T123) borrows more
constexpr size_t kRxBuf = 2048, kRxBufUpload = 12288;

// One Serial.write per line: HWCDC holds its TX lock for a whole write, so log lines printed by
// other tasks cannot land in the middle of the JSON (chunked writes let them, breaking the PC app).
static void printTagged(const char* tag, const String& json) {
    String line;
    line.reserve(strlen(tag) + json.length() + 3);
    line += tag;
    line += ' ';
    line += json;
    line += '\n';
    Serial.write((const uint8_t*)line.c_str(), line.length());
}


static void printTagged(const char* tag, const JsonDocument& doc) {
    String s;
    serializeJson(doc, s);
    printTagged(tag, s);
}

static void printConfig() {
    const SettingsData s = gSettings.get();
    JsonDocument d;
    d["fw"] = FIRMWARE_VERSION;
    d["chip"] = BOARD_CHIP;  // the PC / phone app: screen size, which firmware to build / flash
    d["board"] = BOARD_LABEL;
    d["ssid"] = s.wifiSsid;
    const char* connSsid = agent.wifiSsid();
    d["connectedSsid"] = connSsid[0] ? String(connSsid) : (WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(""));
    if (WiFi.status() == WL_CONNECTED) {
        d["ip"] = WiFi.localIP().toString();
        d["rssi"] = WiFi.RSSI();
    }
    d["passSet"] = s.wifiPass[0] != '\0';  // secrets are never printed
    const wifiknown::List known = gSettings.knownWifi();  // T099: names only
    JsonArray kn = d["knownWifi"].to<JsonArray>();
    for (size_t i = 0; i < known.size(); i++) kn.add((const char*)known.at(i).ssid);
    d["keySet"] = gSettings.hasApiKey();
    // enough to recognise which key is stored without printing it
    const size_t keyLen = strlen(s.apiKey);
    d["keyLen"] = (uint32_t)keyLen;
    d["keyHint"] = keyLen >= 12 ? String(s.apiKey).substring(0, 3) + "..." + String(s.apiKey + keyLen - 4) : String();
    d["agent"] = s.agentName;
    d["user"] = s.userName;
    d["voice"] = s.voice;
    d["profile"] = s.profile;
    d["gender"] = persona::genderId((persona::Gender)s.gender);
    d["personality"] = persona::kPersonalities[s.personality % persona::kPersonalityCount].id;
    d["eye"] = persona::kEyeColors[s.eyeColor % persona::kEyeColorCount].id;
    d["model"] = s.model;
    d["thinking"] = s.thinking;
    d["language"] = s.language;  // AiLanguage (T116)
    d["textmodel"] = s.textModel;
    d["volume"] = s.volume;      // the radio
    d["aivolume"] = s.aiVolume;  // the voice (locked)
    d["brightness"] = s.brightness;
    d["sleep"] = s.sleepMinutes;
    d["clock"] = s.clockMinutes;
    d["dimlevel"] = s.dimBrightness;
    d["clocktheme"] = s.clockTheme;
#if defined(LCD_SQUARE_PANEL)
    d["facetheme"] = s.faceTheme;  // T236: 0 sound-wave circle, 1 eyes
#endif
    d["batmode"] = s.batteryMode;
    d["clockcolor"] = s.clockColor;
    d["city"] = s.weatherCity;
    d["rotation"] = s.rotation;
#if defined(BOARD_WS154)
    d["autorotate"] = s.autoRotate;  // T230: the IMU turns the picture
#endif
    d["invert"] = s.lcdInvert;
    d["consolidate"] = s.consolidate;
    d["search"] = s.googleSearch;
    d["micgain"] = s.micGain;
    d["wake"] = s.wakeMode;  // the word always (T144); loudness: 0 everywhere, 1 never, 2 not at the clock
    d["wakeword"] = wakewords::at(s.wakeWord) ? wakewords::at(s.wakeWord)->key : "";  // T145: catalog key, OPTIONS wakeWords
    d["wakethreshold"] = s.wakeThreshold;  // x100
    d["finance"] = s.financeTools;
    d["water"] = s.waterTools;
    d["secretsSealed"] = gSettings.secretsSealed();      // AES-GCM on flash (SecretBox)
    d["secretsMigratedAtBoot"] = gSettings.migratedAtBoot();
    d["secretsStore"] = gSettings.secretsStore();         // "sd" (agent/secrets.json) or "nvs"
    d["setupFileImported"] = gSettings.importedSetupFile();
    d["secretsMovedFromNvs"] = gSettings.movedFromNvs();
    d["touchCal"] = s.touchCal;
    printTagged("CONFIG", d);
}

static void printOptions() {
    JsonDocument d;
    JsonArray profiles = d["profiles"].to<JsonArray>();
    for (size_t i = 0; i < persona::kProfileCount; i++) {
        const persona::Profile& p = persona::kProfiles[i];
        JsonObject o = profiles.add<JsonObject>();
        o["id"] = p.id;
        o["name"] = p.agentName;
        o["voice"] = p.voice;
        o["gender"] = persona::genderId(p.gender);
        o["personality"] = p.personality;
        o["eye"] = persona::kEyeColors[p.eyeColor % persona::kEyeColorCount].id;
        o["summary"] = p.summaryTh;
    }
    JsonArray voices = d["voices"].to<JsonArray>();
    for (size_t i = 0; i < persona::kVoiceCount; i++) {
        const persona::VoiceInfo& v = persona::kVoices[i];
        JsonObject o = voices.add<JsonObject>();
        o["name"] = v.name;
        o["gender"] = persona::genderId(v.gender);
        o["style"] = v.styleTh;
        o["styleEn"] = v.styleEn;
    }
    JsonArray pers = d["personalities"].to<JsonArray>();
    for (size_t i = 0; i < persona::kPersonalityCount; i++) {
        JsonObject o = pers.add<JsonObject>();
        o["id"] = persona::kPersonalities[i].id;
        o["name"] = persona::kPersonalities[i].nameTh;
    }
    JsonArray eyes = d["eyes"].to<JsonArray>();
    for (size_t i = 0; i < persona::kEyeColorCount; i++) {
        const persona::EyeColor& e = persona::kEyeColors[i];
        char rgb[8];
        snprintf(rgb, sizeof(rgb), "#%02X%02X%02X", e.r, e.g, e.b);
        JsonObject o = eyes.add<JsonObject>();
        o["id"] = e.id;
        o["name"] = e.nameTh;
        o["rgb"] = rgb;
    }
    JsonArray genders = d["genders"].to<JsonArray>();
    for (uint8_t g = 0; g < persona::kGenderCount; g++) {
        JsonObject o = genders.add<JsonObject>();
        o["id"] = persona::genderId((persona::Gender)g);
        o["name"] = persona::genderNameTh((persona::Gender)g);
    }
    JsonArray live = d["liveModels"].to<JsonArray>();
    for (uint8_t m = 0; m < (uint8_t)LiveModel::Count; m++) {
        JsonObject o = live.add<JsonObject>();
        o["id"] = liveModelId(m);
        o["label"] = liveModelLabel(m);
    }
    JsonArray text = d["textModels"].to<JsonArray>();
    for (uint8_t m = 0; m < 2; m++) text.add(textModelId(m));
    JsonArray thinking = d["thinking"].to<JsonArray>();
    for (uint8_t t = 0; t < 3; t++) thinking.add(thinkingLevelId(t));
    JsonArray langs = d["languages"].to<JsonArray>();
    for (uint8_t i = 0; i < (uint8_t)AiLanguage::Count; i++) langs.add(aiLanguageLabel(i));
    // T145: the wake words this board has (its model partition: an OTA-updated board keeps its old pack)
    JsonArray words = d["wakeWords"].to<JsonArray>();
    for (size_t i = 0; i < wakewords::count(); i++) {
        const wakewords::Word* w = wakewords::at(i);
        if (!agent.wakeWord().has(w->model)) continue;
        JsonObject o = words.add<JsonObject>();
        o["id"] = w->key;
        o["name"] = w->label;
        o["tts"] = w->tts;
    }
    printTagged("OPTIONS", d);
}

static void printWifiScan() {
    if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
    const int n = WiFi.scanNetworks(false, false);
    JsonDocument d;
    JsonArray a = d.to<JsonArray>();
    for (int i = 0; i < n; i++) {
        JsonObject o = a.add<JsonObject>();
        o["ssid"] = WiFi.SSID(i);
        o["rssi"] = WiFi.RSSI(i);
        o["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    }
    WiFi.scanDelete();
    printTagged("WIFISCAN", d);
}

// Internal RAM budget (wiki 14: ESP-SR needs headroom) and every task's stack: where it lives and how
// much of it was never touched (high-water mark).
// sdls: bytes and files under a folder (sub-folders up to 8 deep; the path lives in PSRAM, little stack per level)
static void sdTotal(PsString& path, int depth, uint64_t& bytes, uint32_t& files) {
    DIR* d = opendir(path.c_str());
    if (!d) return;
    const size_t base = path.size();
    while (const struct dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        path += '/';
        path += e->d_name;
        if (e->d_type == DT_DIR) {
            if (depth < 8) sdTotal(path, depth + 1, bytes, files);
        } else {
            struct stat st;
            if (stat(path.c_str(), &st) == 0) bytes += (uint64_t)st.st_size;
            files++;
        }
        path.resize(base);
    }
    closedir(d);
}

static String normSdPath(const String& path) {
    String p = path;
    p.trim();
    if (p.indexOf("..") >= 0) return "";
    if (!p.startsWith("/sdcard")) {
        if (p.startsWith("/")) p = "/sdcard" + p;
        else p = "/sdcard/" + p;
    }
    while (p.length() > 8 && p.endsWith("/")) p.remove(p.length() - 1);
    return p;
}

static void sdList(const String& dir) {
    if (!dir.startsWith("/sdcard")) {
        Serial.println("ERR sdls: only under /sdcard");
        return;
    }
    DIR* d = opendir(dir.c_str());
    if (!d) {
        Serial.printf("ERR sdls: cannot open %s\n", dir.c_str());
        return;
    }
    Serial.printf("SDLS %s\n", dir.c_str());
    uint64_t sum = 0;
    PsString path;
    while (const struct dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        path = dir.c_str();
        path += '/';
        path += e->d_name;
        uint64_t bytes = 0;
        uint32_t files = 0;
        if (e->d_type == DT_DIR) {
            sdTotal(path, 1, bytes, files);
            Serial.printf("  <DIR> %10.1f MB  %6lu files  %s\n", bytes / 1048576.0, (unsigned long)files, e->d_name);
        } else {
            struct stat st;
            if (stat(path.c_str(), &st) == 0) bytes = (uint64_t)st.st_size;
            Serial.printf("        %10.1f MB               %s\n", bytes / 1048576.0, e->d_name);
        }
        sum += bytes;
    }
    closedir(d);
    Serial.printf("SDLS END %.1f MB in %s (card: %llu MB used of %llu MB)\n", sum / 1048576.0, dir.c_str(),
                  storage.usedBytes() >> 20, storage.totalBytes() >> 20);
}

// T237: the SD slot for the ESP32-AI Flasher (tag SDINFO) - also a card that does not mount (exFAT etc.)
static void printSdInfo() {
    JsonDocument d;
    const sdprobe::Card& c = sdprobe::last();
    d["state"] = storage.sdState();                         // ok | none | unreadable | error
    d["fs"] = c.readOk ? sdboot::name(c.info.fs) : "?";     // FAT32 | exFAT | NTFS | none | ...
    d["card_mb"] = c.cardMb;                                // the card's size, also when it does not mount
    d["cluster"] = c.info.clusterBytes;
    d["bus"] = storage.sd4bit() ? "4-bit" : "1-bit";
    d["storage"] = storage.kindName();                      // where memory is kept now
    if (storage.kind() == StorageKind::SdCard) {
        d["total_mb"] = (uint32_t)(storage.totalBytes() >> 20);
        d["free_mb"] = (uint32_t)((storage.totalBytes() - storage.usedBytes()) >> 20);
    }
    d["format"] = true;  // "sdformat confirm" works here, also on a card the board cannot read
    const sdprobe::FormatResult& f = sdprobe::format();
    if (f.result >= 0) {  // this boot carried out a format
        JsonObject o = d["formatted"].to<JsonObject>();
        o["ok"] = f.result == 1;
        o["ms"] = f.ms;
        if (f.error[0]) o["error"] = f.error;
    }
    printTagged("SDINFO", d);
}

// SD card JSON list for PC Studio (tag SDLIST)
static void printSdList(const String& dir) {
    if (storage.kind() != StorageKind::SdCard) {
        Serial.println("SDLIST {\"error\":\"ไม่มี SD card หรือ SD card ไม่ได้ mount\"}");
        return;
    }
    const String dpath = normSdPath(dir.length() ? dir : String("/sdcard"));
    if (dpath.isEmpty() || !dpath.startsWith("/sdcard")) {
        Serial.println("SDLIST {\"error\":\"invalid path\"}");
        return;
    }
    DIR* d = opendir(dpath.c_str());
    if (!d) {
        Serial.printf("SDLIST {\"error\":\"cannot open %s\"}\n", dpath.c_str());
        return;
    }
    JsonDocument doc(JsonPsramAllocator::instance());
    doc["path"] = dpath;
    doc["free_mb"] = (uint32_t)((storage.totalBytes() - storage.usedBytes()) >> 20);
    doc["total_mb"] = (uint32_t)(storage.totalBytes() >> 20);
    JsonArray entries = doc["entries"].to<JsonArray>();

    PsString path;
    while (const struct dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        path = dpath.c_str();
        if (!dpath.endsWith("/")) path += '/';
        path += e->d_name;
        JsonObject item = entries.add<JsonObject>();
        item["name"] = String(e->d_name);
        struct stat st;
        if (stat(path.c_str(), &st) == 0) {
            item["dir"] = S_ISDIR(st.st_mode);
            item["size"] = S_ISDIR(st.st_mode) ? 0 : (uint32_t)st.st_size;
            item["mtime"] = (uint32_t)st.st_mtime;
        } else {
            item["dir"] = (e->d_type == DT_DIR);
            item["size"] = 0;
            item["mtime"] = 0;
        }
    }
    closedir(d);
    String json;
    serializeJson(doc, json);
    printTagged("SDLIST", json);
}

// SD card file download for PC Studio: sdget <path> [offset] [length]
static void sdGet(const String& arg) {
    if (storage.kind() != StorageKind::SdCard) {
        Serial.println("SDGETERR no SD card mounted");
        return;
    }
    String rawPath = arg;
    long off = 0, len = -1;
    const int sp = arg.indexOf(' ');
    if (sp > 0) {
        rawPath = arg.substring(0, sp);
        String r = arg.substring(sp + 1);
        r.trim();
        off = r.toInt();
        const int sp2 = r.indexOf(' ');
        if (sp2 > 0) len = r.substring(sp2 + 1).toInt();
    }
    const String path = normSdPath(rawPath);
    if (path.isEmpty() || !path.startsWith("/sdcard/")) {
        Serial.printf("SDGETERR %s: invalid path\n", rawPath.c_str());
        return;
    }
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        Serial.printf("SDGETERR %s: cannot open file\n", path.c_str());
        return;
    }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    if (off < 0 || off > size) off = size;
    if (len < 0 || off + len > size) len = size - off;
    fseek(f, off, SEEK_SET);

    Serial.printf("SDGETFILE %s %ld %ld %ld\n", path.c_str(), size, off, len);
    sha256::Hash h;
    uint8_t chunk[768];
    char line[1100];
    long pos = off;
    while (pos < off + len) {
        const size_t want = (size_t)(off + len - pos) < sizeof(chunk) ? (size_t)(off + len - pos) : sizeof(chunk);
        const size_t got = fread(chunk, 1, want, f);
        if (!got) break;
        h.update(chunk, got);
        int n = snprintf(line, sizeof(line), "SDGETDATA %ld ", pos);
        n += (int)b64::encode(chunk, got, line + n);
        line[n++] = '\n';
        for (int i = 0; i < 250 && Serial.availableForWrite() < n; i++) delay(2);
        Serial.write((const uint8_t*)line, (size_t)n);
        pos += (long)got;
    }
    fclose(f);
    uint8_t digest[32];
    char hex[65];
    h.finish(digest);
    sha256::toHex(digest, hex);
    Serial.printf("SDGETEND %s %ld %ld %s\n", path.c_str(), off, pos - off, hex);
}

// Clear FAT attributes (Read-Only 0x01, Hidden 0x02, System 0x04, Archive 0x20)
// Often left on files created by cameras/dashcams (e.g. GoPro).
static void clearFatReadOnly(const char* vfsPath) {
    const char* rel = vfsPath;
    if (strncmp(rel, "/sdcard", 7) == 0) {
        rel += 7;
        if (*rel == '\0') rel = "/";
    }
    char fatPath[160];
    snprintf(fatPath, sizeof(fatPath), "0:%s", (rel[0] == '/') ? rel : "");
    if (rel[0] != '/') snprintf(fatPath, sizeof(fatPath), "0:/%s", rel);

    const BYTE mask = AM_RDO | AM_HID | AM_SYS | AM_ARC;
    f_chmod(fatPath, 0, mask);
    if (rel[0] == '/') {
        f_chmod(rel, 0, mask);
    }
}

static int safeUnlink(const char* vfsPath) {
    clearFatReadOnly(vfsPath);
    int ret = unlink(vfsPath);
    if (ret != 0) {
        // Fallback: try f_unlink directly
        const char* rel = vfsPath;
        if (strncmp(rel, "/sdcard", 7) == 0) rel += 7;
        char fatPath[160];
        snprintf(fatPath, sizeof(fatPath), "0:%s", (rel[0] == '/') ? rel : "");
        if (rel[0] != '/') snprintf(fatPath, sizeof(fatPath), "0:/%s", rel);
        if (f_unlink(fatPath) == FR_OK || f_unlink(rel) == FR_OK) {
            ret = 0;
        }
    }
    return ret;
}

// SD card file / recursive dir delete
static bool sdRmTree(const char* path, int depth = 0) {
    if (depth > 10) return false;
    DIR* d = opendir(path);
    if (!d) return safeUnlink(path) == 0;
    while (const struct dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sub[160];
        snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name);
        struct stat st;
        if (stat(sub, &st) == 0) {
            if (S_ISDIR(st.st_mode)) sdRmTree(sub, depth + 1);
            else safeUnlink(sub);
        }
    }
    closedir(d);
    clearFatReadOnly(path);
    int r = rmdir(path);
    if (r != 0) {
        const char* rel = path;
        if (strncmp(rel, "/sdcard", 7) == 0) rel += 7;
        char fatPath[160];
        snprintf(fatPath, sizeof(fatPath), "0:%s", (rel[0] == '/') ? rel : "");
        if (rel[0] != '/') snprintf(fatPath, sizeof(fatPath), "0:/%s", rel);
        if (f_unlink(fatPath) == FR_OK || f_unlink(rel) == FR_OK) r = 0;
    }
    return r == 0;
}

static void sdDel(const String& rawPath) {
    if (storage.kind() != StorageKind::SdCard) {
        Serial.println("ERR sddel: no SD card mounted");
        return;
    }
    const String path = normSdPath(rawPath);
    if (path.isEmpty() || !path.startsWith("/sdcard/")) {
        Serial.println("ERR sddel: invalid path");
        return;
    }
    if (path == "/sdcard" || path == "/sdcard/agent" || path == "/sdcard/music") {
        Serial.println("ERR sddel: cannot delete system directory");
        return;
    }
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        Serial.printf("ERR sddel: not found %s\n", path.c_str());
        return;
    }
    const bool isDir = S_ISDIR(st.st_mode);
    int ret = isDir ? (sdRmTree(path.c_str()) ? 0 : -1) : safeUnlink(path.c_str());
    if (ret == 0) {
        Serial.printf("OK sddel %s\n", path.c_str());
    } else {
        Serial.printf("ERR sddel: failed (%d)\n", errno);
    }
}

// SD card directory creation
static void sdMkdir(const String& rawPath) {
    if (storage.kind() != StorageKind::SdCard) {
        Serial.println("ERR sdmkdir: no SD card mounted");
        return;
    }
    const String path = normSdPath(rawPath);
    if (path.isEmpty() || !path.startsWith("/sdcard/")) {
        Serial.println("ERR sdmkdir: invalid path");
        return;
    }
    int ret = mkdir(path.c_str(), 0755);
    if (ret == 0) {
        Serial.printf("OK sdmkdir %s\n", path.c_str());
    } else {
        Serial.printf("ERR sdmkdir: failed (%d)\n", errno);
    }
}

// T123: the song list for ESP32-AI Studio's music tab
static void printMusicList() {
    JsonDocument d(JsonPsramAllocator::instance());
    gMusic.toJson(d.to<JsonObject>());
    if (storage.kind() == StorageKind::SdCard) d["free_mb"] = (uint32_t)((storage.totalBytes() - storage.usedBytes()) >> 20);
    String json;
    serializeJson(d, json);
    printTagged("MUSICLIST", json);
}

static void printMemory() {
    JsonDocument d;
    d["internal_free_kb"] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024;
    d["internal_min_kb"] = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024;
    d["internal_largest_kb"] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024;
    d["psram_free_kb"] = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
    d["card_in_psram"] = esp_ptr_external_ram(&gCard);  // T113: made at static init - PSRAM must be up by then
    const UBaseType_t n = uxTaskGetNumberOfTasks();
    TaskStatus_t* tasks = (TaskStatus_t*)heap_caps_malloc((n + 4) * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM);
    if (tasks) {
        const UBaseType_t got = uxTaskGetSystemState(tasks, n + 4, nullptr);
        JsonArray a = d["tasks"].to<JsonArray>();
        for (UBaseType_t i = 0; i < got; i++) {
            JsonObject o = a.add<JsonObject>();
            o["name"] = tasks[i].pcTaskName;
            o["prio"] = tasks[i].uxCurrentPriority;
            o["unused"] = tasks[i].usStackHighWaterMark;  // bytes (IDF: StackType_t is uint8_t)
            o["psram"] = esp_ptr_external_ram(tasks[i].pxStackBase);
        }
        heap_caps_free(tasks);
    }
    printTagged("MEM", d);
}

static int indexOrFind(const String& v, int (*find)(const char*)) {
    if (v.length() && isDigit(v[0])) return v.toInt();
    return find(v.c_str());
}

// set <field> <value> — returns false for an unknown field / invalid value
static bool handleSet(const String& field, const String& value) {
    static const char* const kFields[] = {"ssid", "pass", "key", "agent", "user", "voice", "profile",
                                          "personality", "gender", "eye", "model", "thinking", "language", "textmodel",
                                          "volume", "aivolume", "brightness", "sleep", "clock", "dimlevel", "clocktheme",
                                          "clockcolor", "batmode", "city", "rotation", "invert", "consolidate",
                                          "search", "micgain", "touch", "finance", "water", "wake", "wakeword", "wakethreshold",
                                          "autorotate", "facetheme"};
    bool known = false;
    for (const char* f : kFields) known |= field == f;
    if (!known) return false;
    if (field == "voice" && !persona::findVoice(value.c_str())) return false;
    if (field == "profile" && !persona::findProfile(value.c_str())) return false;
    // T145: a catalog word whose model is in this board's partition (key "alexa", label or index)
    const int wakeIdx = field == "wakeword" ? wakewords::find(value.c_str()) : -1;
    if (field == "wakeword" && (wakeIdx < 0 || !agent.wakeWord().has(wakewords::at(wakeIdx)->model))) return false;
    const int pers = field == "personality" ? indexOrFind(value, persona::findPersonality) : 0;
    const int eye = field == "eye" ? indexOrFind(value, persona::findEyeColor) : 0;
    if (pers < 0 || pers >= (int)persona::kPersonalityCount || eye < 0 || eye >= (int)persona::kEyeColorCount) return false;

    uint8_t rotation = 0;
    int invert = -1;
    const bool on = value == "1" || value == "on" || value == "true";
    gSettings.update([&](SettingsData& d) {
        auto copy = [&](char* dst, size_t n) {  // never half a Thai character (invalid UTF-8 in the prompt)
            const size_t len = utf8::clampToBoundary(value.c_str(), value.length(), n - 1);
            memcpy(dst, value.c_str(), len);
            dst[len] = '\0';
        };
        auto markCustom = [&]() { strncpy(d.profile, "custom", sizeof(d.profile)); };
        if (field == "ssid") copy(d.wifiSsid, sizeof(d.wifiSsid));
        else if (field == "pass") copy(d.wifiPass, sizeof(d.wifiPass));
        else if (field == "key") copy(d.apiKey, sizeof(d.apiKey));
        else if (field == "agent") copy(d.agentName, sizeof(d.agentName));
        else if (field == "user") copy(d.userName, sizeof(d.userName));
        else if (field == "voice") {
            strncpy(d.voice, persona::findVoice(value.c_str())->name, sizeof(d.voice) - 1);
            markCustom();
        } else if (field == "profile") Settings::applyProfile(d, value.c_str());
        else if (field == "personality") {
            d.personality = (uint8_t)pers;
            markCustom();
        } else if (field == "gender") {
            d.gender = isDigit(value[0]) ? (uint8_t)constrain(value.toInt(), 0, (int)persona::kGenderCount - 1)
                                         : (uint8_t)persona::parseGender(value.c_str());
            markCustom();
        } else if (field == "eye") d.eyeColor = (uint8_t)eye;
        else if (field == "model") d.model = (uint8_t)constrain(value.toInt(), 0, (int)LiveModel::Count - 1);
        else if (field == "thinking") d.thinking = (uint8_t)constrain(value.toInt(), 0, 2);
        else if (field == "language") {  // 0/1/2 or th/en/auto
            for (uint8_t i = 0; i < (uint8_t)AiLanguage::Count; i++) {
                if (value == aiLanguageId(i)) d.language = i;
            }
            if (isDigit(value[0])) d.language = (uint8_t)constrain(value.toInt(), 0, (int)AiLanguage::Count - 1);
        }
        else if (field == "textmodel") d.textModel = (uint8_t)constrain(value.toInt(), 0, 1);
        else if (field == "volume") d.volume = (uint8_t)constrain(value.toInt(), 0, 100);
        else if (field == "aivolume") d.aiVolume = (uint8_t)constrain(value.toInt(), 10, 100);
        else if (field == "brightness") d.brightness = (uint8_t)constrain(value.toInt(), 0, 100);  // T230: 0 = backlight off
        else if (field == "sleep") d.sleepMinutes = (uint8_t)constrain(value.toInt(), 0, 120);
        else if (field == "clock") d.clockMinutes = (uint8_t)constrain(value.toInt(), 0, 120);
        else if (field == "dimlevel") d.dimBrightness = (uint8_t)constrain(value.toInt(), 0, 60);
        else if (field == "clocktheme") d.clockTheme = (uint8_t)constrain(value.toInt(), 0, (int)kClockThemeCount - 1);
        else if (field == "clockcolor") d.clockColor = (uint8_t)constrain(value.toInt(), 0, (int)kClockColorCount - 1);
        else if (field == "batmode") d.batteryMode = (uint8_t)constrain(value.toInt(), 0, (int)kBatteryModeCount - 1);
        else if (field == "facetheme") d.faceTheme = value == "eyes" ? 1 : (value == "wave" ? 0 : (uint8_t)constrain(value.toInt(), 0, (int)kFaceThemeCount - 1));
        else if (field == "city") {
            if (value == "auto" || value == "ip" || value == "-") d.weatherCity[0] = '\0';
            else copy(d.weatherCity, sizeof(d.weatherCity));
        }
        else if (field == "rotation") rotation = d.rotation = value.toInt() == 3 ? 3 : 1;
        else if (field == "invert") invert = d.lcdInvert = on;
        else if (field == "consolidate") d.consolidate = on;
        else if (field == "search") d.googleSearch = on;
        else if (field == "micgain") d.micGain = (uint8_t)constrain(value.toInt(), 0, 7);
        else if (field == "finance") d.financeTools = on;
        else if (field == "water") d.waterTools = on;
        else if (field == "wakethreshold") d.wakeThreshold = (uint8_t)constrain(value.toFloat() < 1.0f ? value.toFloat() * 100.0f + 0.5f : value.toFloat(), 40, 99);
        else if (field == "wakeword") d.wakeWord = (uint8_t)wakeIdx;  // the agent swaps the word at once
        else if (field == "wake") d.wakeMode = value == "level" ? 0 : value == "word" ? 1 : value == "both" ? 2 : (uint8_t)constrain(value.toInt(), 0, 2);
        else if (field == "touch") d.touchMap = (uint8_t)constrain(value.toInt(), 0, 7);
        else if (field == "autorotate") d.autoRotate = on;
    });
#if defined(BOARD_WS154)
    if (field == "autorotate") {  // off: back to the "rotation" setting; on: the IMU's next turn
        UiCommand c{};
        c.type = UiCommand::Rotate;
        c.x0 = gSettings.get().rotation;
        if (!on) postUi(c);
        else gMotion.setTurn(gUi.turn());
    }
#endif
    if (field == "search" && on) agent.retrySearch();  // try Google Search again now, not in 6 h
    if (field == "city") webtools::requestClockWeatherRefresh();
    if (rotation) {  // the LCD belongs to the UI task
        UiCommand c{};
        c.type = UiCommand::Rotate;
        c.x0 = rotation;
        postUi(c);
    }
    if (invert >= 0) {
        UiCommand c{};
        c.type = UiCommand::Invert;
        c.x0 = invert;
        postUi(c);
    }
    return true;
}

static void handleConsoleLine(String line) {
    line.trim();
    if (line.isEmpty()) return;
    const int sp = line.indexOf(' ');
    const String cmd = sp < 0 ? line : line.substring(0, sp);
    String rest = sp < 0 ? String() : line.substring(sp + 1);
    rest.trim();

    if (cmd == "help") {
        Serial.println("status | touch [s] (what the touch reads, T263) | bat (battery gauge: BAT ...) | audio | tone [hz] [ms] | mic [sec] | vol <0-100> | i2c | regs | reg <r> [v]");
        Serial.println("tool <name> [json] | say <u|a|s> <text> | expr <emotion> | sleep | powersave | wake | screenshot | radio [<n>|<url> [name]|stop]");
        Serial.println("music [list|rescan|next|prev|pause|resume|<n>|<words>] (MP3 from /sdcard/music)");
        Serial.println("sd card: sdls [path] | sdlist [path] | sdget <path> [off] [len] | sddel <path> | sdmkdir <path> | sdremount | sdinfo | sdformat [confirm]");
        Serial.println("ask <text> (type to the assistant) | mute (toggle mic) | retry | new (fresh session) | memclear <facts|history>");
        Serial.println("rec [sec] (record what the mic sends to Gemini: RECINFO <json> + RECORD <rate> <bytes> + PCM + END)");
        Serial.println("recref [sec] (raw mic + echo reference, interleaved: RECPAIRS <rate> <bytes> + PCM + END)");
        Serial.println("ui tap x y | ui long x y | ui drag x0 y0 x1 y1 | ui flick <-1|1> | ui open <menu|wifi|apikey|agent|user|profile|voice|info>");
        Serial.println("ui type <text> | ui back | ui home | signaltest [buy|sell] (T190: the anticipation signal card, sample numbers) | stream (T192: STREAM <json>)");
        Serial.println("cardtest <title>|<big line>|<body> (T213: a text card - any script the screen can show)");
        Serial.println("set <ssid|pass|key|agent|user|voice|profile|personality|gender|eye|model|thinking|language(th|en|auto)|textmodel|");
        Serial.println("     volume(radio)|aivolume(voice)|brightness|sleep|clock|dimlevel|rotation|invert|consolidate|search|micgain(0-7)|touch|finance|water|wake(level|word|both)|wakeword(<key>: jarvis|hiesp|alexa|himfive|heygigi|computer|sophia|mycroft|heywillow, at once)|wakethreshold(0.40-0.99)> <value>");
        Serial.println("PC app: config | options | tools | diag | wifiscan | apitest  (reply: '<TAG> <json>')");
        Serial.println("wifi (remembered networks: WIFIKNOWN <json>) | wifi forget <ssid>");
        Serial.println("diagnostics: keymode <query|header> | setupmode <full|nosearch|min|searchonly|onetool> | searchretry | trace [on|off]");
        Serial.println("time <unix-epoch> (set clock offline) | devices [reload | save <json>] | device <name> [on|off|0-100] | mem (internal RAM + task stacks) | wakeword [threshold x | test [sec]] | reboot");
        Serial.println("ota (status: OTA <json>) | ota check | ota install | ota rollback | ota fetch <https-url> | ota selftest");
        Serial.println("radio list: radiolist | radioadd name|url|genre | radioedit <n> name|url|genre | radiodel <n> | radiomove <from> <to> | radioreset | radio <n>");
#if defined(BOARD_WATCHER)
        Serial.println("sensecap watcher: knob (raw edges) | rails [<hex>] (TCA9555 port 1) | uistat | tasks");
#elif defined(BOARD_WS154)
        Serial.println("waveshare 1.54: imu | keys [watch|log] | lcd [A-E|test|cycle|raw <hex..>] | adc <reg> [val] | uistat | tasks");
#elif defined(BOARD_SP154)
        Serial.println("spotpear 1.54: keys [watch] (BOOT, latch, charger, touch INT, GPIO 39 / 40) | keys press [1-3] | ui open keysettings | uistat | tasks");
#else
        Serial.println("profiling: uistat | tasks");
#endif
        Serial.println("phone app (wiki 18): phone (PHONEINFO <json>) | phone {json} (from the app) | phone nav <place> | phone stop | phone unpair");
        Serial.println("tuya [set <access_id> <access_secret> [sg|us|us-e|eu|eu-w|in|cn] | clear] (T254: Smart Life keys for smart_home, TUYA <json>)");
    } else if (cmd == "tuya") {  // T254 (the P4's T253): the Tuya Cloud keys of smart_home (the secret is sealed, never printed back)
        JsonDocument d(JsonPsramAllocator::instance());
        JsonObject o = d.to<JsonObject>();
        if (rest.startsWith("set ")) {  // tuya set <access_id> <access_secret> [region]
            String a = rest.substring(4);
            a.trim();
            const int s1 = a.indexOf(' ');
            String tail = s1 < 0 ? String() : a.substring(s1 + 1);
            tail.trim();
            const int s2 = tail.indexOf(' ');
            String region = s2 < 0 ? String() : tail.substring(s2 + 1);
            region.trim();
            const String id = s1 < 0 ? a : a.substring(0, s1);
            const String secret = s2 < 0 ? tail : tail.substring(0, s2);
            if (const char* e = smarthome::setKeys(id.c_str(), secret.c_str(), region.c_str())) {
                o["error"] = e;
            } else {
                o["saved"] = true;
                agent.uiNewSession();  // the tool list changed: the next session declares smart_home
            }
        } else if (rest == "clear") {
            smarthome::clearKeys();
            o["cleared"] = true;
            agent.uiNewSession();
        }
        smarthome::describe(o);
        printTagged("TUYA", d);
    } else if (cmd == "config") {
        printConfig();
    } else if (cmd == "options") {
        printOptions();
    } else if (cmd == "tools") {
        String s;
        agent.describeTools(s);
        printTagged("TOOLS", s);
    } else if (cmd == "diag") {
        String r;
        printTagged("DIAG", agent.runTool("_diag", "{}", r) ? r : String("{\"error\":\"busy\"}"));
    } else if (cmd == "wifiscan") {
        printWifiScan();
    } else if (cmd == "wifi") {  // wifi [forget <ssid>] -> WIFIKNOWN {"connected","known":[...]} (T099, no passwords)
        if (rest.startsWith("forget ")) {
            const String ssid = rest.substring(7);
            Serial.println(gSettings.forgetWifi(ssid.c_str()) ? "OK forgotten" : "ERR not remembered");
        }
        const wifiknown::List known = gSettings.knownWifi();
        JsonDocument d;
        const char* connSsid = agent.wifiSsid();
        d["connected"] = connSsid[0] ? String(connSsid) : (WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(""));
        JsonArray a = d["known"].to<JsonArray>();
        for (size_t i = 0; i < known.size(); i++) {
            JsonObject o = a.add<JsonObject>();
            o["ssid"] = (const char*)known.at(i).ssid;
            o["open"] = known.at(i).pass[0] == '\0';
            o["used"] = known.at(i).used;
        }
        printTagged("WIFIKNOWN", d);
    } else if (cmd == "wakeword") {  // wakeword [threshold <0.4-0.9999>] -> WAKEWORD <json>
        WakeWord& w = agent.wakeWord();
        if (rest.startsWith("test")) {  // the speaker into the wake word for N s (then: ask it to say "Jarvis")
            const int sec = rest.length() > 5 ? rest.substring(5).toInt() : 20;
            agent.wakeWordTest((uint32_t)constrain(sec, 3, 120) * 1000u);
            Serial.println("OK wakeword test");
        } else if (rest.startsWith("threshold ")) {
            const float t = rest.substring(10).toFloat();
            Serial.println(w.setThreshold(t) ? "OK wakeword threshold" : "ERR wakeword threshold (0.4-0.9999, engine running?)");
        }
        JsonDocument d;
        d["ready"] = w.ready();
        d["model"] = w.model();
        d["mode"] = gSettings.get().wakeMode;
        d["heard"] = w.detections();
        d["dropped"] = w.dropped();
        d["threshold"] = w.threshold();
        d["last_dbfs"] = w.lastVolumeDb();
        d["peak_dbfs"] = w.takePeakDb();
        JsonArray words = d["available"].to<JsonArray>();  // `set wakeword <key>` (T145)
        for (size_t i = 0; i < wakewords::count(); i++) {
            if (w.has(wakewords::at(i)->model)) words.add(wakewords::at(i)->key);
        }
        printTagged("WAKEWORD", d);
    } else if (cmd == "devices") {  // devices [reload] -> DEVICES {"count", "devices":[...], "errors"} (wiki 15)
        char path[96];
        snprintf(path, sizeof(path), "%s/devices.json", storage.agentDir());
        bool reload = rest == "reload";
        if (rest.startsWith("save ")) {  // devices save {"devices":[...]} - written to the SD card, then loaded
            JsonDocument in;
            if (storage.kind() == StorageKind::None || deserializeJson(in, rest.substring(5)) || !in["devices"].is<JsonArray>()) {
                Serial.println("ERR devices save: needs storage and {\"devices\":[...]}");
            } else {
                reload = jsonfile::save(path, in);
                Serial.println(reload ? "OK devices saved" : "ERR devices save: write failed");
            }
        }
        if (reload) {
            gPeriph.begin(storage.kind() != StorageKind::None ? path : "");
            agent.uiNewSession();  // the tool list and the prompt changed
        }
        JsonDocument d;
        d["count"] = gPeriph.count();
        gPeriph.describe(d["devices"].to<JsonArray>());
        d["errors"] = gPeriph.errors();
        printTagged("DEVICES", d);
    } else if (cmd == "device") {  // device <name> <on|off|0-100> (or just <name> to read)
        const int sp2 = rest.lastIndexOf(' ');
        JsonDocument d, v;
        const String name = sp2 > 0 ? rest.substring(0, sp2) : rest;
        const char* why;
        if (sp2 > 0) {
            v.set(rest.substring(sp2 + 1));
            why = gPeriph.set(name.c_str(), v.as<JsonVariantConst>(), d.to<JsonObject>());
        } else {
            why = gPeriph.read(name.c_str(), d.to<JsonObject>());
        }
        if (why) d["error"] = why;
        printTagged("DEVICE", d);
    } else if (cmd == "phone") {  // the phone app (wiki 18): its messages over USB, status, tests
        if (rest.startsWith("{")) {
            gPhone.onLine(rest.c_str(), PhoneLink::Via::Usb);  // GPS 1 Hz: no echo
            return;
        }
        JsonDocument d;
        if (rest == "unpair") {
            gPhone.unpair();
        } else if (rest.startsWith("nav ")) {
            String to = rest.substring(4);
            to.trim();
            if (!gPhone.request("navigate", to.c_str())) d["error"] = "no phone connected";
        } else if (rest == "stop") {
            if (!gPhone.request("stop")) d["error"] = "no phone connected";
        }
        if (!d.is<JsonObject>()) d.to<JsonObject>();  // keeps an "error" already set
        gPhone.describe(d.as<JsonObject>());
        printTagged("PHONEINFO", d);
    } else if (cmd == "mem") {
        printMemory();
    } else if (cmd == "ota") {  // firmware update from GitHub Releases (see system/OtaUpdater.h)
        const int sp = rest.indexOf(' ');
        const String sub = sp < 0 ? rest : rest.substring(0, sp);
        const String arg = sp < 0 ? String() : rest.substring(sp + 1);
        bool ok = true;
        String why;
        if (sub == "check") ok = gOta.requestCheck();
        else if (sub == "install") ok = gOta.requestInstall();
        else if (sub == "fetch") ok = gOta.requestFetch(arg.c_str());
        else if (sub == "selftest") ok = gOta.requestSelfTest();
        else if (sub == "rollback") {
            ok = gOta.rollbackNow(why);
            if (ok) agent.uiRestart();  // clean close, then boot the other slot
        } else if (sub.length()) {
            Serial.println("ota [check|install|rollback|fetch <url>|selftest]");
            return;
        }
        if (!ok) Serial.printf("ERR ota %s%s%s\n", sub.c_str(), why.length() ? ": " : " (busy / nothing to install)", why.c_str());
        JsonDocument d;
        gOta.describe(d.to<JsonObject>());
        String s;
        serializeJson(d, s);
        printTagged("OTA", s);
    } else if (cmd == "searchretry") {
        agent.retrySearch();
    } else if (cmd == "rec") {
        agent.requestRecording((uint8_t)(rest.isEmpty() ? 5 : rest.toInt()));  // reply: RECINFO + RECORD
    } else if (cmd == "recref") {  // raw mic + echo reference (reply: RECPAIRS <rate> <bytes> + PCM + END)
        agent.requestRecording((uint8_t)(rest.isEmpty() ? 10 : rest.toInt()), true);
    } else if (cmd == "ask") {
        Serial.println(agent.ask(rest.c_str()) ? "OK ask" : "ERR ask: empty or queue full");
    } else if (cmd == "live") {  // T212: live stop | live swap (start: tool use_tool {"name":"live_translate",...})
        if (rest == "stop" || rest == "swap") {
            agent.liveCommand(rest == "stop");
            Serial.printf("OK live %s\n", rest.c_str());
        } else if (rest.startsWith("heard ")) {  // T214: a transcript as if spoken (the drill tested without a voice)
            agent.liveHeard(rest.substring(6).c_str());
            Serial.println("OK live heard");
        } else if (rest.startsWith("said ")) {  // T251: a reply as if the assistant said it (its interpreter claim check)
            agent.liveSaid(rest.substring(5).c_str());
            Serial.println("OK live said");
        } else {
            Serial.println("live <stop|swap|heard <text>|said <text>>  (interpreter / meeting notes / drill: start them with use_tool)");
        }
    } else if (cmd == "keymode") {
        if (rest == "header" || rest == "query") agent.setKeyInHeader(rest == "header");
        else Serial.println("keymode <query|header>  (how the Live API key is sent; not saved)");
    } else if (cmd == "setupmode") {
        if (rest == "full") agent.setSetupMode(0);
        else if (rest == "nosearch") agent.setSetupMode(1);
        else if (rest == "min") agent.setSetupMode(2);
        else if (rest == "searchonly") agent.setSetupMode(3);
        else if (rest == "onetool") agent.setSetupMode(4);  // T108: does the model call even one tool?
        else Serial.println("setupmode <full|nosearch|min|searchonly|onetool>  (diagnostic Live API setup; not saved)");
    } else if (cmd == "trace") {  // trace [on|off]: one [Trace] line per Live API event / client JSON message
        agent.setTrace(rest.isEmpty() ? !agent.trace() : (rest == "on" || rest == "1"));
        Serial.printf("OK trace %s\n", agent.trace() ? "on" : "off");
    } else if (cmd == "apitest") {
        agent.uiApiTest();  // reply: "APITEST <json>" a few seconds later
    } else if (cmd == "mute") {
        agent.uiToggleMic();
    } else if (cmd == "retry") {
        agent.requestRetry();
    } else if (cmd == "new") {
        agent.uiNewSession();
    } else if (cmd == "memclear") {
        if (rest == "facts") agent.uiClearMemory();
        else if (rest == "history") agent.uiClearHistory();
        else Serial.println("memclear <facts|history>");
    } else if (cmd == "bat") {
        printBattery();
    } else if (cmd == "tasks") {  // T230: CPU per FreeRTOS task since the last `tasks` (% of one core), core, priority
        static uint32_t lastTotal = 0;
        static TaskHandle_t lastH[48];
        static uint32_t lastC[48];
        static int lastN = 0;
        const UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
        TaskStatus_t* st = (TaskStatus_t*)malloc(sizeof(TaskStatus_t) * cap);
        if (!st) return;
        uint32_t total = 0;
        const UBaseType_t n = uxTaskGetSystemState(st, cap, &total);
        const uint32_t dt = total - lastTotal;
        for (UBaseType_t i = 0; i < n; i++) {
            uint32_t prev = 0;
            for (int k = 0; k < lastN; k++)
                if (lastH[k] == st[i].xHandle) prev = lastC[k];
            const uint32_t d = st[i].ulRunTimeCounter - prev;
            const float pct = lastTotal && dt ? d * 100.0f / dt : 0.0f;
            if (pct >= 0.5f || !lastTotal)
                Serial.printf("TASK %-12s core %2d prio %2u  %5.1f %%\n", st[i].pcTaskName,
                              st[i].xCoreID > 1 ? -1 : (int)st[i].xCoreID, (unsigned)st[i].uxCurrentPriority, pct);
        }
        lastN = 0;
        for (UBaseType_t i = 0; i < n && lastN < 48; i++, lastN++) {
            lastH[lastN] = st[i].xHandle;
            lastC[lastN] = st[i].ulRunTimeCounter;
        }
        lastTotal = total;
        free(st);
        Serial.println("TASK end");
    } else if (cmd == "uistat") {  // T230: what one UI frame costs (tick + draw, the push to the panel)
        static uint32_t lastFrames = 0, lastAt = 0;
        uint32_t d, p, dm, pm, f;
        gUi.frameStats(d, p, dm, pm, f);
        const uint32_t now = millis();
        Serial.printf("UI draw %lu us (max %lu) | present %lu us (max %lu) | %.1f fps | top %s\n", (unsigned long)d,
                      (unsigned long)dm, (unsigned long)p, (unsigned long)pm,
                      lastAt ? (f - lastFrames) * 1000.0f / (float)(now - lastAt) : 0.0f, gUi.atRoot() ? "face" : "other");
#if defined(LCD_SQUARE_PANEL)
        extern uint32_t gOrbProfUs[3];
        Serial.printf("ORB waves %lu us | burst + mic %lu us | whole face %lu us\n", (unsigned long)gOrbProfUs[0],
                      (unsigned long)gOrbProfUs[1], (unsigned long)gOrbProfUs[2]);
        extern uint32_t gFaceProfUs[4], gFaceProfMaxUs[4];
        Serial.printf("FACE tick %lu (max %lu) | layout %lu (max %lu) | facts %lu (max %lu) | draw %lu (max %lu) us\n",
                      (unsigned long)gFaceProfUs[0], (unsigned long)gFaceProfMaxUs[0], (unsigned long)gFaceProfUs[1],
                      (unsigned long)gFaceProfMaxUs[1], (unsigned long)gFaceProfUs[2], (unsigned long)gFaceProfMaxUs[2],
                      (unsigned long)gFaceProfUs[3], (unsigned long)gFaceProfMaxUs[3]);
        for (int i = 0; i < 4; i++) gFaceProfMaxUs[i] = 0;
#endif
        lastFrames = f;
        lastAt = now;
#if defined(BOARD_WATCHER)
    } else if (cmd == "knob") {  // T233: the raw quadrature count (4 a click expected) and the expander's inputs
        gExpander.readInputs();
        Serial.printf("KNOB edges %ld (%d a click) | A %d B %d | button %s | inputs P0 0x%02X P1 0x%02X | charging %d"
                      " vbus %d\n",
                      (long)gKnobEdges, kKnobEdgesPerStep, digitalRead(KNOB_A), digitalRead(KNOB_B),
                      gExpander.knobPressed() ? "down" : "up", gExpander.in0(), gExpander.in1(), gExpander.charging(),
                      gExpander.usbPower());
    } else if (cmd == "rails") {  // T233: rails [<hex>] - the TCA9555's port 1 (power switches)
        if (rest.length()) gExpander.setOutputs((uint8_t)strtoul(rest.c_str(), nullptr, 16));
        Serial.printf("RAILS 0x%02X (SD %d LCD %d SYSTEM %d AI %d PA %d GROVE %d BATADC %d)\n", gExpander.outputs(),
                      !!(gExpander.outputs() & Tca9555::kSdPower), !!(gExpander.outputs() & Tca9555::kLcdPower),
                      !!(gExpander.outputs() & Tca9555::kSystem), !!(gExpander.outputs() & Tca9555::kAiChip),
                      !!(gExpander.outputs() & Tca9555::kCodecPa), !!(gExpander.outputs() & Tca9555::kGrove),
                      !!(gExpander.outputs() & Tca9555::kBatAdc));
#endif
#if defined(BOARD_WS154)
    } else if (cmd == "imu") {  // T230: the QMI8658 and what the motion tracker makes of it
        float ax = 0, ay = 0, az = 0, gx = 0, gy = 0, gz = 0;
        const bool ok = imu.read(ax, ay, az, gx, gy, gz);
        Serial.printf("IMU %s | acc %.2f %.2f %.2f g | gyro %.0f %.0f %.0f dps | %.1f C | gravity %.2f %.2f %.2f | "
                      "turn %u (screen %u) | charge pin %d\n",
                      ok ? "ok" : "FAIL", ax, ay, az, gx, gy, gz, imu.temperature(), gMotion.gx(), gMotion.gy(),
                      gMotion.gz(), gMotion.turn(), gUi.turn(), digitalRead(BAT_CHARGE_PIN));
        Serial.printf("TEMP board (IMU) %.1f C | chip %.1f C\n", imu.temperature(), temperatureRead());
    } else if (cmd == "lcd") {  // T230: panel register sets on the real screen - lcd [A-E | test | cycle | raw <hex..>]
        UiCommand c{};
        c.type = UiCommand::Panel;
        if (rest == "test") c.x1 = 1;
        else if (rest == "cycle") c.x1 = 2;
        else if (rest.startsWith("raw ")) {
            c.x1 = 3;
            strlcpy(c.text, rest.c_str() + 4, sizeof(c.text));
        } else if (rest.length() == 1 && toupper(rest[0]) >= 'A' && toupper(rest[0]) < 'A' + kPanelVariantCount) {
            c.x0 = toupper(rest[0]) - 'A';
        } else {
            for (uint8_t i = 0; i < kPanelVariantCount; i++)
                Serial.printf("LCD %c %s%s\n", 'A' + i, kPanelVariants[i].label, i == gPanelVariant ? "  <- now" : "");
            Serial.println("lcd <A-E> | lcd test | lcd cycle | lcd raw <cmd> [data..] (hex)");
            return;
        }
        postUi(c);
    } else if (cmd == "keys" && rest == "log") {  // T230: the last 16 key events
        const uint32_t from = gKeyLogN > 16 ? gKeyLogN - 16 : 0;
        for (uint32_t i = from; i < gKeyLogN; i++) Serial.printf("KEYLOG %s\n", gKeyLog[i & 15]);
        Serial.printf("KEYLOG end (%lu events, PWR edges %lu)\n", (unsigned long)gKeyLogN, (unsigned long)gPwrEdges);
    } else if (cmd == "keys") {  // T230: the three keys as the firmware reads them (1 = up), for `keys watch` below
        const uint32_t until = millis() + (rest == "watch" ? 15000 : 0);
        int last = -1;
        do {
            const int v = (digitalRead(BOOT_BUTTON) << 2) | (digitalRead(KEY_VOL_UP) << 1) | digitalRead(KEY_POWER);
            if (v != last) {
                Serial.printf("KEYS VOL-(0)=%d VOL+(4)=%d PWR(5)=%d latch(2)=%d\n", (v >> 2) & 1, (v >> 1) & 1, v & 1,
                              digitalRead(BAT_LATCH_PIN));
                last = v;
            }
            delay(20);
        } while ((int32_t)(until - millis()) > 0);
#endif
#if defined(BOARD_SP154)
    } else if (cmd == "keys" && rest.startsWith("press")) {  // T250 test: BOOT presses without a hand - `keys press 2`
        const int n = constrain(rest.length() > 5 ? (int)rest.substring(5).toInt() : 1, 1, 3);
        for (int i = 0; i < n && gSpKeyQueue; i++) {
            if (i) delay(150);  // two quick presses (< 0.4 s apart)
            const SpKeyEvent ev{kSpShort, (uint32_t)millis()};
            xQueueSend(gSpKeyQueue, &ev, 0);
        }
        Serial.printf("KEYS pressed BOOT x%d\n", n);
    } else if (cmd == "keys") {  // T244: BOOT, the latch, the charger, the touch INT and the two pulled-up pins whose
                                 // job is not known (39 / 40: the power key? the SD card's D1 / D2?) - `keys watch` 15 s
        const uint32_t until = millis() + (rest == "watch" ? 15000 : 0);
        pinMode(39, INPUT);
        pinMode(40, INPUT);
        int last = -1;
        do {
            const int v = (digitalRead(BOOT_BUTTON) << 5) | (digitalRead(BAT_LATCH_PIN) << 4) |
                          (digitalRead(BAT_CHARGE_PIN) << 3) | (digitalRead(TOUCH_INT) << 2) | (digitalRead(39) << 1) |
                          digitalRead(40);
            if (v != last) {
                Serial.printf("KEYS BOOT(0)=%d latch(3)=%d charge(41)=%d tpint(12)=%d gpio39=%d gpio40=%d touch %s\n",
                              (v >> 5) & 1, (v >> 4) & 1, (v >> 3) & 1, (v >> 2) & 1, (v >> 1) & 1, v & 1,
                              gSpTouch ? "yes" : "no");
                last = v;
            }
            delay(20);
        } while ((int32_t)(until - millis()) > 0);
#endif
    } else if (cmd == "status") {
        printStatus();
    } else if (cmd == "touch") {  // T263: `touch [seconds]` - what the touch reads while you touch (the UI task prints)
        const int secs = constrain(rest.length() ? (int)rest.toInt() : 10, 1, 60);
        gTouchLogUntil = millis() + secs * 1000u;
        Serial.printf("TOUCH logging %d s - touch the screen now (lines \"TOUCH ...\")\n", secs);
    } else if (cmd == "audio") {
        Serial.printf("i2s rx blocks %lu | raw L %.5f R %.5f | slot %s | mic16k %.5f | playing %d\n",
                      (unsigned long)audio.inBlocks(), audio.rawLevelLeft(), audio.rawLevelRight(),
                      audio.micOnRight() ? "R" : "L", audio.micLevel(), audio.isPlaying());
#if defined(AUDIO_ES7210)
        Serial.printf("ES7210 inputs (0.5 s RMS): MIC1 %.5f | MIC2 %.5f | MIC3 %.5f | MIC4 %.5f\n", audio.halfRms(0),
                      audio.halfRms(1), audio.halfRms(2), audio.halfRms(3));
#endif
    } else if (cmd == "tone") {
        int hz = 1000, ms = 500, amp = 6000;  // tone [hz] [ms] [amplitude 1-32000]
        sscanf(rest.c_str(), "%d %d %d", &hz, &ms, &amp);
        audio.playTone((uint16_t)hz, (uint16_t)ms, (int16_t)constrain(amp, 1, 32000));
    } else if (cmd == "radiotone") {  // radiotone [hz] [ms] [amp]: a tone through the radio path (the mic
                                      // stays open, unlike "tone"): speaker linearity / echo tests with recref
        int hz = 200, ms = 2000, amp = 12000;
        sscanf(rest.c_str(), "%d %d %d", &hz, &ms, &amp);
        amp = constrain(amp, 1, 32000);
        static int16_t block[480];
        const size_t total = (size_t)AUDIO_I2S_RATE * (size_t)constrain(ms, 100, 3500) / 1000;
        for (size_t done = 0; done < total;) {
            const size_t n = total - done < 480 ? total - done : 480;
            for (size_t i = 0; i < n; i++) {
                block[i] = (int16_t)(amp * sinf(2.0f * (float)M_PI * hz * (float)(done + i) / AUDIO_I2S_RATE));
            }
            done += audio.writeRadio(block, n);
            if (audio.radioFree() < 480) delay(5);
        }
    } else if (cmd == "mic") {
        const int sec = rest.isEmpty() ? 3 : rest.toInt();
        float peak = 0;
        for (int i = 0; i < sec * 10; i++) {
            const float l = audio.micLevel();
            peak = l > peak ? l : peak;
            Serial.printf("%.4f %.*s\n", l, (int)min(60.0f, l * 400), "############################################################");
            delay(100);
        }
        Serial.printf("peak %.4f\n", peak);
    } else if (cmd == "vol") {
        String r;
        agent.runTool("set_volume", (String("{\"level\":") + rest.toInt() + "}").c_str(), r);
        Serial.println(r);
    } else if (cmd == "i2c") {
        for (uint8_t a = 1; a < 127; a++) {
            if (i2c.probe(a)) Serial.printf("i2c device at 0x%02X\n", a);
        }
    } else if (cmd == "reg") {
        unsigned r = 0, v = 0;
        const int n = sscanf(rest.c_str(), "%x %x", &r, &v);
        if (n == 2) audio.codec().write((uint8_t)r, (uint8_t)v);
        if (n >= 1) Serial.printf("ES8311[0x%02X] = 0x%02X\n", r, audio.codec().read((uint8_t)r));
#if defined(AUDIO_ES7210)
    } else if (cmd == "adc") {  // T230: ES7210 register read / write: adc <reg hex> [value hex]
        unsigned r = 0, v = 0;
        const int n = sscanf(rest.c_str(), "%x %x", &r, &v);
        if (n == 2) audio.adc().write((uint8_t)r, (uint8_t)v);
        if (n >= 1) Serial.printf("ES7210[0x%02X] = 0x%02X\n", r, audio.adc().read((uint8_t)r));
#endif
    } else if (cmd == "regs") {
        for (unsigned r = 0; r <= 0x45; r++) {
            Serial.printf("%02X:%02X%s", r, audio.codec().read((uint8_t)r), (r % 8 == 7) ? "\n" : " ");
        }
        Serial.println();
    } else if (cmd == "tool") {
        const int s2 = rest.indexOf(' ');
        const String name = s2 < 0 ? rest : rest.substring(0, s2);
        const String args = s2 < 0 ? String("{}") : rest.substring(s2 + 1);
        String result;
        if (!agent.runTool(name.c_str(), args.c_str(), result)) result = "{\"error\":\"busy\"}";
        printTagged((String("TOOL ") + name).c_str(), result);
    } else if (cmd == "say") {
        const char role = rest.length() ? rest[0] : 's';
        gFace.pushTranscript(role, rest.length() > 2 ? rest.c_str() + 2 : "");
    } else if (cmd == "expr") {
        String r;
        agent.runTool("set_expression", (String("{\"emotion\":\"") + rest + "\"}").c_str(), r);
        Serial.println(r);
    } else if (cmd == "sleep") {
        String r;
        agent.runTool("go_to_sleep", "{}", r);
        Serial.println(r);
    } else if (cmd == "radio") {  // radio <url> [name] | radio stop | radio (status)
        if (rest == "stop") {
            gRadio.stop();
        } else if (rest.length() && rest.toInt() > 0) {  // number in the station list
            Serial.println(gStations.play((size_t)rest.toInt() - 1) ? "OK radio" : "ERR radio");
        } else if (rest.startsWith("http")) {
            const int s2 = rest.indexOf(" ");
            const String url = s2 < 0 ? rest : rest.substring(0, s2);
            const String name = s2 < 0 ? String("console") : rest.substring(s2 + 1);
            Serial.println(gRadio.play(url.c_str(), name.c_str()) ? "OK radio" : "ERR radio");
        } else {
            char rn[128], rt[128];
            gRadio.info(rn, sizeof(rn), rt, sizeof(rt));
            Serial.printf("radio %s | %s | %s | %s %lu Hz | buffered %u ms | %s\n", gRadio.stateName(), rn, rt, gRadio.codec(),
                          (unsigned long)gRadio.sampleRate(), (unsigned)(audio.radioBuffered() / 24), gRadio.lastError());
        }
    } else if (cmd == "music") {  // T122: MP3 from /sdcard/music - music [list|rescan|next|prev|pause|resume|<n>|<words>]
        if (!gMusic.available()) {
            Serial.println("ERR no SD card");
        } else if (rest == "" || rest == "list" || rest == "rescan") {
            if (rest == "rescan") gMusic.scan();
            const size_t n = gMusic.count();
            Serial.printf("music: %u song(s) in %s%s\n", (unsigned)n, gMusic.root(), gMusic.playing() ? " (playing)" : "");
            char nm[96], fd[64];
            for (size_t i = 0; i < n && i < 200; i++) {
                if (gMusic.get(i, nm, sizeof(nm), fd, sizeof(fd))) {
                    Serial.printf("%c%3u %s%s%s%s\n", (int)i == gMusic.current() ? '>' : ' ', (unsigned)(i + 1), nm,
                                  fd[0] ? "  [" : "", fd, fd[0] ? "]" : "");
                }
            }
        } else if (rest == "next" || rest == "prev") {
            Serial.println(gMusic.step(rest == "next" ? 1 : -1) ? "OK music" : "ERR music");
        } else if (rest == "pause") {
            gMusic.pause();
            Serial.println("OK music");
        } else if (rest == "resume") {
            Serial.println(gMusic.resume() ? "OK music" : "ERR music");
        } else {
            const int i = gMusic.find(rest.c_str());
            Serial.println(i >= 0 && gMusic.play(i) ? "OK music" : "ERR no such song");
        }
    } else if (cmd == "lessonreset") {  // T214: lessonreset <code> - delete a learner's profile (then reboot: cached)
        char path[160];
        snprintf(path, sizeof(path), "%s/lang/%s.json", storage.agentDir(), rest.c_str());
        Serial.printf(rest.length() && !remove(path) ? "OK removed %s\n" : "ERR no %s\n", path);
        snprintf(path, sizeof(path), "%s/lang/current", storage.agentDir());  // "the language learned last"
        remove(path);
    } else if (cmd == "sdls") {  // sdls [folder] (read-only): what is on the card - files, and folders with their total size
        sdList(rest.length() ? rest : String("/sdcard"));
    } else if (cmd == "sdlist") {  // sdlist [folder] -> SDLIST <json> for PC studio
        printSdList(rest.length() ? rest : String("/sdcard"));
    } else if (cmd == "sdget") {  // sdget <path> [offset] [length] -> SDGETFILE, SDGETDATA, SDGETEND
        sdGet(rest);
    } else if (cmd == "sddel") {  // sddel <path>
        sdDel(rest);
    } else if (cmd == "sdmkdir") {  // sdmkdir <path>
        sdMkdir(rest);
    } else if (cmd == "sdremount") {  // T125: test the SD card recovery (the agent task mounts it again)
        Storage::requestRemount();
        Serial.println("OK sdremount requested");
    } else if (cmd == "sdinfo") {  // T237: sdinfo -> SDINFO <json> (state of the card, its file system, last format)
        printSdInfo();
    } else if (cmd == "sdformat") {  // T237: sdformat -> what is on the card | sdformat confirm -> erase it on a restart
        if (!strcmp(storage.sdState(), "none")) {
            Serial.println("ERR sdformat: no SD card");
        } else if (rest != "confirm") {
            const sdprobe::Card& c = sdprobe::last();
            Serial.printf("SD card: %lu MB, %s (%s). sdformat confirm = ERASE EVERYTHING on it (memory, songs, logs),\n"
                          "FAT32 with 32 KB clusters, while the board restarts; Wi-Fi, the API key and the remembered\n"
                          "networks are kept.\n",
                          (unsigned long)c.cardMb, c.readOk ? sdboot::name(c.info.fs) : "?", storage.sdState());
        } else {
            Storage::requestFormat();
            Serial.println("OK sdformat: the card is formatted while the board restarts");
            Serial.flush();
            delay(500);
            ESP.restart();
        }
    } else if (cmd == "musiclist") {
        printMusicList();
    } else if (cmd == "musicput") {  // T123: musicput <size> <file name> -> MUSICPUT READY 0 | MUSICPUT ERR <why>
        const int sp2 = rest.indexOf(' ');
        const long size = sp2 > 0 ? rest.substring(0, sp2).toInt() : 0;
        const uint64_t freeBytes = storage.totalBytes() - storage.usedBytes();
        const char* err = sp2 > 0 && size > 0 ? gMusic.uploadBegin(rest.substring(sp2 + 1).c_str(), (uint32_t)size, freeBytes)
                                              : "usage: musicput <size> <file name>";
        if (err) {
            Serial.printf("MUSICPUT ERR %s\n", err);
        } else {
            // the PC keeps 8 chunk lines (~11 KB) in flight: the console's RX queue (internal RAM, one byte per item,
            // bytes past its end are dropped) grows to 12 KB only while a song comes in - back to 2 KB in loop()
            // (nothing is in the queue now: the PC waits for this READY)
#if ARDUINO_USB_CDC_ON_BOOT
            Serial.setRxBufferSize(kRxBufUpload);
#endif  // a UART console (T235: the Watcher) cannot resize while running: it has the 12 KB from setup()
            Serial.println("MUSICPUT READY 8");
        }
    } else if (cmd == "musicdata") {  // musicdata <offset> <length> <base64 of up to 1 KB> -> MUSICPUT ACK <bytes in>
        // the length catches a line that lost bytes (RX buffer overrun) and ran into the next one: base64 skips the
        // spaces, so "....musicend 00" would decode - such a chunk is not written, the PC sends it again
        static uint8_t* bin = (uint8_t*)psramMalloc(1100);
        const int sp2 = rest.indexOf(' ');
        const int sp3 = sp2 > 0 ? rest.indexOf(' ', sp2 + 1) : -1;
        if (!gMusic.uploading() || sp3 <= 0 || !bin) {
            Serial.println(gMusic.uploading() ? "MUSICPUT ERR usage: musicdata <offset> <length> <base64>"
                                              : "MUSICPUT ERR no upload in progress");
        } else {
            const char* b64 = rest.c_str() + sp3 + 1;
            const size_t blen = strlen(b64);
            const size_t want = (size_t)rest.substring(sp2 + 1, sp3).toInt();
            const size_t n = blen <= 1400 ? b64::decode(b64, blen, bin) : b64::kError;
            const uint32_t before = gMusic.uploadChunk(0xFFFFFFFF, nullptr, 0);  // (just the count)
            const uint32_t got = n == b64::kError || n != want
                                     ? before  // refused: the PC sends it again
                                     : gMusic.uploadChunk((uint32_t)rest.substring(0, sp2).toInt(), bin, n);
            // an ACK per 4 KB (and for a refused chunk, and the last one): replies written back to back took ~15 ms
            // each, the PC keeps 8 lines in flight
            const bool ack = got == before || got % 4096 == 0 || got == gMusic.uploadSize();
            if (!gMusic.uploading()) Serial.println("MUSICPUT ERR SD card write failed");
            else if (ack) Serial.printf("MUSICPUT ACK %lu\n", (unsigned long)got);
        }
    } else if (cmd == "musicend") {  // musicend <sha256 hex> -> MUSICPUT OK | MUSICPUT ERR <why>, then MUSICLIST
        const char* err = gMusic.uploadEnd(rest.c_str());
        if (err) Serial.printf("MUSICPUT ERR %s\n", err);
        else Serial.println("MUSICPUT OK");
        printMusicList();
    } else if (cmd == "musicabort") {
        if (gMusic.uploading()) gMusic.uploadAbort("cancelled from the PC");
        Serial.println("MUSICPUT ABORTED");
    } else if (cmd == "musicdel") {  // musicdel <n> (1-based)
        const char* err = rest.toInt() > 0 ? gMusic.remove((size_t)rest.toInt() - 1) : "usage: musicdel <n>";
        Serial.println(err ? (String("ERR ") + err) : String("OK deleted"));
        printMusicList();
    } else if (cmd.startsWith("radio")) {  // station list (ESP32-AI Studio radio tab); numbers are 1-based
        const char* err = nullptr;
        RadioStation st;
        const int sp2 = rest.indexOf(' ');
        if (cmd == "radioadd") {
            err = RadioStations::parse(rest, st);
            if (!err) err = gStations.add(st);
        } else if (cmd == "radioedit") {
            err = sp2 < 0 ? "radioedit <n> name|url|genre" : RadioStations::parse(rest.substring(sp2 + 1), st);
            if (!err) err = gStations.update((size_t)(rest.toInt() - 1), st);
        } else if (cmd == "radiodel") {
            if (!gStations.remove((size_t)(rest.toInt() - 1))) err = "ไม่มีสถานีลำดับนี้";
        } else if (cmd == "radiomove") {
            if (sp2 < 0 || !gStations.move((size_t)(rest.toInt() - 1), (size_t)(rest.substring(sp2 + 1).toInt() - 1))) {
                err = "radiomove <from> <to>";
            }
        } else if (cmd == "radioreset") {
            gStations.resetDefaults();
        } else if (cmd != "radiolist") {
            err = "unknown radio command";
        }
        if (cmd != "radiolist") Serial.println(err ? String("ERR ") + err : String("OK"));
        JsonDocument d;
        gStations.toJson(d["stations"].to<JsonArray>());
        char rn[64];
        gRadio.info(rn, sizeof(rn), nullptr, 0);
        d["playing"] = gRadio.active() ? gStations.indexOf(rn) + 1 : 0;
        d["state"] = gRadio.stateName();
        d["max"] = (int)RadioStations::kMax;
        if (err) d["error"] = err;
        printTagged("RADIOLIST", d);
    } else if (cmd == "powersave") {
        agent.requestPowerSave();  // sleep now + dim clock face (voice or a tap wakes it)
    } else if (cmd == "wake") {
        agent.requestWake();
    } else if (cmd == "ui") {
        UiCommand c{};
        const int s2 = rest.indexOf(' ');
        const String sub = s2 < 0 ? rest : rest.substring(0, s2);
        const String arg = s2 < 0 ? String() : rest.substring(s2 + 1);
        int a = 0, b = 0, x = 0, y = 0;
        sscanf(arg.c_str(), "%d %d %d %d", &a, &b, &x, &y);
        c.x0 = a, c.y0 = b, c.x1 = x, c.y1 = y;
        if (sub == "flick") {  // T231: ui flick <-1|1> = what a sideways flick of the board does on the music player
            if (gUi.top() == &gRadioUi) gRadioUi.requestStep(a);
            Serial.println(gUi.top() == &gRadioUi ? (a > 0 ? "OK flick next" : "OK flick previous")
                                                  : "ui flick: the music player is not open");
            return;
        }
        if (sub == "tap") c.type = UiCommand::Tap;
        else if (sub == "long") c.type = UiCommand::Long;
        else if (sub == "drag") c.type = UiCommand::Drag;
        else if (sub == "back") c.type = UiCommand::Back;
        else if (sub == "home") c.type = UiCommand::Home;
        else if (sub == "open" || sub == "type") {
            c.type = sub == "open" ? UiCommand::Open : UiCommand::Type;
            strncpy(c.text, arg.c_str(), sizeof(c.text) - 1);
        } else {
            Serial.println("ui: tap|long|drag|open|type|back|home");
            return;
        }
        postUi(c);
    } else if (cmd == "set") {
        const int s2 = rest.indexOf(' ');
        if (s2 < 0) {
            Serial.println("set <field> <value>");
            return;
        }
        const String field = rest.substring(0, s2);
        if (handleSet(field, rest.substring(s2 + 1))) Serial.printf("OK set %s (saved to NVS)\n", field.c_str());
        else Serial.printf("ERR set %s: unknown field or invalid value\n", field.c_str());
    } else if (cmd == "stream") {  // T192: the live TradingView stream of the anticipation watch (STREAM <json>)
        JsonDocument d(JsonPsramAllocator::instance());
        tvstream::describe(d.to<JsonObject>());
        printTagged("STREAM", d);
    } else if (cmd == "cardtest") {  // T213: a text card from the console - cardtest <title>|<big line>|<body>
        std::unique_ptr<CardData> d(new CardData());  // ~5 KB: not on this task's stack
        const int b1 = rest.indexOf('|'), b2 = b1 < 0 ? -1 : rest.indexOf('|', b1 + 1);
        d->kind = CardData::Text;
        strlcpy(d->title, (b1 < 0 ? rest : rest.substring(0, b1)).c_str(), sizeof(d->title));
        if (b1 >= 0) strlcpy(d->big, (b2 < 0 ? rest.substring(b1 + 1) : rest.substring(b1 + 1, b2)).c_str(), sizeof(d->big));
        if (b2 >= 0) strlcpy(d->body, rest.substring(b2 + 1).c_str(), sizeof(d->body));
        gCard.show(*d);
        Serial.println("OK card");
    } else if (cmd == "signaltest") {  // T190: the market_anticipation signal card with sample numbers (buy | sell)
        SignalCardData d;
        const bool sell = rest == "sell";
        strncpy(d.name, sell ? "Bitcoin (ทดสอบ)" : "ทองคำ (ทดสอบ)", sizeof(d.name) - 1);
        strncpy(d.symbol, sell ? "BINANCE:BTCUSDT" : "OANDA:XAUUSD", sizeof(d.symbol) - 1);
        strncpy(d.timeframe, sell ? "H1" : "M15", sizeof(d.timeframe) - 1);
        d.bias = sell ? -1 : 1;
        d.confidence = sell ? 58 : 72;
        strncpy(d.entry, sell ? "81,370.57" : "2,345.60", sizeof(d.entry) - 1);
        strncpy(d.tp, sell ? "80,510.00" : "2,371.20", sizeof(d.tp) - 1);
        strncpy(d.sl, sell ? "81,800.00" : "2,331.80", sizeof(d.sl) - 1);
        d.tpPct = sell ? -1.06f : 1.09f;
        d.slPct = sell ? 0.53f : -0.59f;
        d.rr = sell ? 2.0f : 1.86f;
        strncpy(d.summary,
                sell ? "H1 ทำ lower high ใต้แนวต้าน ราคาหลุด EMA20 และโมเมนตัมขาลงเพิ่มขึ้น"
                     : "M15 กลับตัวขึ้นจากแนวรับ H1 พร้อมแท่งกลืนกินขาขึ้น แนวโน้ม H4 ยังเป็นขาขึ้น",
                sizeof(d.summary) - 1);
        d.epoch = (uint32_t)time(nullptr);
        gSignalCard.show(d);
        Serial.println("OK signal card");
    } else if (cmd == "screenshot") {
        UiCommand c{};
        c.type = UiCommand::Shot;
        postUi(c);  // taken by the UI task between frames (no tearing)
    } else if (cmd == "time") {
        // time <unix epoch> : set the clock without NTP (offline testing)
        struct timeval tv = {(time_t)strtoul(rest.c_str(), nullptr, 10), 0};
        settimeofday(&tv, nullptr);
        setenv("TZ", TIME_TZ, 1);
        tzset();
        Serial.printf("clock set to %lu\n", (unsigned long)tv.tv_sec);
    } else if (cmd == "reboot") {
        agent.uiRestart();  // closes the Live session cleanly, then restarts
        // fallback if the agent task is stuck - after its own worst case (close handshake 3.5 s +
        // memory flush 2 s + 0.2 s): 4 s cut it short, leaving a session open on the server
        delay(8000);
        ESP.restart();
    } else {
        Serial.println("unknown command - type help");
    }
}

#if ARDUINO_USB_CDC_ON_BOOT
// T238: Arduino 3.3's HWCDC::write() retries a full TX buffer 20 times at the timeout below (20 ms) - 400 ms for EVERY
// log line while the PC holds the USB port without reading it (plugged in, no program open). The interpreter logs every
// second: its voice and captions stuttered, the text came a word or two at a time, smooth only while a script was
// reading the port (one stall logged: "loop held 403 ms (slowest: liveModes 401 ms)"). The host's reads come as TX
// events from the USB interrupt: none for 0.5 s with the buffer nearly full = nobody reads - no waiting at all (the
// lines are dropped) until it reads again (Studio / the Flasher / a script opens the port: replies whole again)
static volatile uint32_t gUsbHostReadAt = 0;

static void onUsbHostRead(void*, esp_event_base_t, int32_t, void*) {
    gUsbHostReadAt = millis();
}

static void serialTxGuard() {
    static bool dropping = false;
    const uint32_t readAt = gUsbHostReadAt;
    const bool reading = readAt && millis() - readAt < 500;
    if (dropping) {
        if (reading) {
            dropping = false;
            Serial.setTxTimeoutMs(20);
        }
    } else if (!reading && Serial.availableForWrite() < 512) {
        dropping = true;
        Serial.setTxTimeoutMs(0);
    }
}
#endif

static void pollConsole() {
#if ARDUINO_USB_CDC_ON_BOOT
    serialTxGuard();
#endif
    static String buf;
    static bool tooLong = false;  // a cut line must not run as a command (half a `devices save`, `ask` ...)
    // T123: in blocks - one read() per byte took the RX ring buffer's lock each time, ~50 ms for a 1.4 KB
    // song chunk line (the upload ran at 14 KB/s)
    char block[256];
    int got;
    while ((got = Serial.available()) > 0) {
        got = (int)Serial.read((uint8_t*)block, got < (int)sizeof(block) ? (size_t)got : sizeof(block));
        if (got <= 0) break;
        int start = 0;
        for (int i = 0; i < got; i++) {
            const char c = block[i];
            if (c != '\n' && c != '\r') continue;
            if (i > start && !tooLong) {
                if (buf.length() + (i - start) <= 1500) buf.concat(block + start, (unsigned)(i - start));
                else tooLong = true;
            }
            start = i + 1;
            if (tooLong) Serial.println("ERR line too long (max 1500 characters) - not run");
            else if (buf.length()) handleConsoleLine(buf);
            buf = "";
            tooLong = false;
        }
        if (got > start && !tooLong) {  // the rest of the line comes in the next block
            if (buf.length() + (got - start) <= 1500) buf.concat(block + start, (unsigned)(got - start));
            else tooLong = true;
        }
    }
}

// ============================================================
// Setup & loop
// ============================================================

// The prebuilt Arduino SDK has CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC: every TLS link (Gemini Live, web
// tools, REST probe, consolidation) took ~40 KB of internal RAM, and two at once failed with
// mbedtls_ssl_setup -0x7F00 (alloc failed). Buffers go to PSRAM; small objects stay internal (fast).
// T113 / T119: whenever internal RAM runs low (radio + Live + a web lookup + the OTA check at once): below
// kTlsInternalFloor every TLS object goes to PSRAM, so a handshake never eats the last KB that Wi-Fi and the
// esp-aes DMA buffers (internal only) need.
constexpr size_t kTlsInternalFloor = 32 * 1024;

static void* tlsCalloc(size_t n, size_t size) {
    if (size && n > SIZE_MAX / size) return nullptr;  // n * size would wrap
    const size_t bytes = n * size;
    const bool toPsram = bytes >= 512 || heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < kTlsInternalFloor;
    void* p = toPsram ? heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
    if (!p) p = heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_calloc(n, size, MALLOC_CAP_8BIT);
    return p;
}

// ============================================================
// T248: the assistant reads / changes every setting (the console's `set`, the checks Studio relies on) and sees /
// changes the screen. The user (Spotpear 1.54): "the AI must be able to check and change every setting, maybe not
// the API key / Wi-Fi password"
// ============================================================

static void settingsForAssistant(JsonObject out) {
    const SettingsData s = gSettings.get();
    JsonObject v = out["values"].to<JsonObject>();
    // (const char*): ArduinoJson keeps a const char[N] by pointer as if it were a literal - `s` is gone by the time the
    // reply is sent (the names came out as garbage on the board)
    v["agent"] = (const char*)s.agentName;
    v["user"] = (const char*)s.userName;
    v["voice"] = (const char*)s.voice;
    v["profile"] = (const char*)s.profile;
    v["gender"] = persona::genderId((persona::Gender)s.gender);
    v["personality"] = persona::kPersonalities[s.personality % persona::kPersonalityCount].id;
    v["eye"] = persona::kEyeColors[s.eyeColor % persona::kEyeColorCount].id;
    v["model"] = s.model;
    v["thinking"] = s.thinking;
    v["language"] = aiLanguageId(s.language);
    v["textmodel"] = s.textModel;
    v["volume"] = s.volume;
    v["aivolume"] = s.aiVolume;
    v["brightness"] = s.brightness;
    v["sleep"] = s.sleepMinutes;
    v["clock"] = s.clockMinutes;
    v["dimlevel"] = s.dimBrightness;
    v["clocktheme"] = s.clockTheme;
    v["clockcolor"] = s.clockColor;
#if defined(LCD_SQUARE_PANEL)
    v["facetheme"] = s.faceTheme ? "eyes" : "wave";
#endif
    v["batmode"] = s.batteryMode;
    v["city"] = s.weatherCity[0] ? s.weatherCity : "auto";
    v["rotation"] = s.rotation;
#if defined(BOARD_WS154)
    v["autorotate"] = s.autoRotate ? 1 : 0;
#endif
    v["invert"] = s.lcdInvert ? 1 : 0;
    v["consolidate"] = s.consolidate ? 1 : 0;
    v["search"] = s.googleSearch ? 1 : 0;
    v["micgain"] = s.micGain;
    v["wake"] = s.wakeMode == 0 ? "level" : (s.wakeMode == 1 ? "word" : "both");
    v["wakeword"] = wakewords::at(s.wakeWord) ? wakewords::at(s.wakeWord)->key : "";
    v["wakethreshold"] = s.wakeThreshold / 100.0f;
    v["finance"] = s.financeTools ? 1 : 0;
    v["water"] = s.waterTools ? 1 : 0;

    auto list = [](const char* (*label)(uint8_t), uint8_t n) {  // "0 xxx, 1 yyy, ..."
        String t;
        for (uint8_t i = 0; i < n; i++) t += String(i ? ", " : "") + i + " " + label(i);
        return t;
    };
    JsonObject t = out["takes"].to<JsonObject>();
    t["agent"] = "your name (text)";
    t["user"] = "what to call the user (text)";
    t["voice / profile / personality / eye"] = "an id from list_assistant_options";
    t["gender"] = "female / male / neutral";
    t["model"] = list(liveModelLabel, (uint8_t)LiveModel::Count);
    t["thinking"] = "0 low, 1 medium, 2 high";
    t["language"] = "th / en / auto (the language you answer in)";
    t["textmodel"] = String("0 ") + textModelId(0) + ", 1 " + textModelId(1);
    t["volume"] = "radio / music 0-100";
    t["aivolume"] = "your voice 10-100";
    t["brightness"] = "screen 0-100 (0 = backlight off)";
    t["sleep"] = "minutes of silence before you sleep, 0 = never (0-120)";
    t["clock"] = "minutes asleep before the dim clock (screen rest), 0 = never (0-120)";
    t["dimlevel"] = "the dim clock's brightness 0-60 (0 = screen off)";
    t["clocktheme"] = list(clockThemeLabel, kClockThemeCount);
    t["clockcolor"] = list(clockColorLabel, kClockColorCount);
#if defined(LCD_SQUARE_PANEL)
    t["facetheme"] = "wave (sound-wave circle) / eyes";
#endif
    t["batmode"] = list(batteryModeLabel, kBatteryModeCount);
    t["city"] = "the clock's weather city (text), auto = by IP";
    t["rotation"] = "1 normal, 3 upside down";
    t["invert / consolidate / search / finance / water"] =
        "1 on, 0 off (screen colour inversion, memory consolidation, Google Search, finance tools, water tools)";
    t["micgain"] = "mic sensitivity 0-7 (default 5)";
    t["wake"] = "word (wake word only) / level (any loud voice) / both";
    String words;
    for (size_t i = 0; wakewords::at(i); i++) {
        const wakewords::Word* w = wakewords::at(i);
        if (!agent.wakeWord().has(w->model)) continue;  // not in this board's model partition
        words += String(words.length() ? ", " : "") + w->key + " (" + w->label + ")";
    }
    t["wakeword"] = words;
    t["wakethreshold"] = "0.40-0.99 (higher = fewer false wakes)";
    out["not_here"] = "the Wi-Fi network / password and the API key: ESP32-AI Studio or the phone app only";
}

static const char* settingProblem(const char* field, const char* value) {
    static const char* const kSecret[] = {"ssid", "pass", "key", "touch"};
    for (const char* f : kSecret) {
        if (!strcmp(field, f)) return "the Wi-Fi network / password and the API key are set in ESP32-AI Studio or the phone app";
    }
    // the console's `set` takes "abc" as 0 for a number and anything but 1 / on / true as off: say so instead
    static const char* const kNumber[] = {"volume", "aivolume", "brightness", "sleep", "clock", "dimlevel", "clocktheme",
                                          "clockcolor", "batmode", "micgain", "model", "thinking", "textmodel",
                                          "rotation", "wakethreshold"};
    for (const char* f : kNumber) {
        if (!strcmp(field, f) && !isdigit((unsigned char)value[0]) && value[0] != '.') {
            return "this setting takes a number - see settings get";
        }
    }
    static const char* const kSwitch[] = {"invert", "consolidate", "search", "finance", "water", "autorotate"};
    for (const char* f : kSwitch) {
        if (!strcmp(field, f)) {
            static const char* const kOk[] = {"1", "0", "on", "off", "true", "false"};
            for (const char* o : kOk) {
                if (!strcmp(value, o)) return nullptr;
            }
            return "this setting takes 1 (on) or 0 (off)";
        }
    }
    auto oneOf = [&](std::initializer_list<const char*> ok) {
        for (const char* o : ok) {
            if (!strcmp(value, o)) return true;
        }
        return false;
    };
    if (!strcmp(field, "language") && !oneOf({"th", "en", "auto", "0", "1", "2"})) return "language takes th, en or auto";
    if (!strcmp(field, "wake") && !oneOf({"word", "level", "both", "0", "1", "2"})) return "wake takes word, level or both";
    if (!strcmp(field, "facetheme") && !oneOf({"wave", "eyes", "0", "1"})) return "facetheme takes wave or eyes";
    return nullptr;
}

static void setupAssistantHooks() {
    AgentController::UiHooks h;
    h.screenStatus = [](JsonObject out) {
        out["showing"] = screenName();
        out["home"] = (bool)gScreenAtRoot;
        if (gScreenTop == &gKeySettings) {
            out["settings_item"] = gKeySettings.label();
            out["settings_value"] = gKeySettings.value();
        }
#if defined(BOARD_SP154)
        out["touch_screen"] = gSpTouch;  // no: the user works it with the BOOT key (or asks you)
#elif defined(BOARD_NO_TOUCH)
        out["touch_screen"] = false;  // T259: the keys (BOOT, VOL+ / VOL-) or ask you
#endif
    };
    h.screenAction = [](const char* action, const char* target, JsonObject r) -> const char* {
        UiCommand c{};
        r["was_showing"] = screenName();
        if (!strcmp(action, "close") || !strcmp(target, "home")) {
            c.type = UiCommand::Home;
            postUi(c);
            r["status"] = gScreenAtRoot ? "the home face is already showing" : "closed: the home face shows now";
            return nullptr;
        }
        c.type = UiCommand::Open;
        if (!strcmp(target, "settings")) {
#if defined(BOARD_SP154)
            strlcpy(c.text, gSpTouch ? "menu" : "keysettings", sizeof(c.text));
            if (!gSpTouch) r["how"] = "the user: BOOT once = next item, twice = change it, held = out - or ask you";
#elif defined(KEY_SETTINGS_WINDOW)  // T259 (Zhengchen camera): no touch - the key window
            strlcpy(c.text, "keysettings", sizeof(c.text));
            r["how"] = "the user: VOL+ = next item, VOL- = change it, BOOT = out - or ask you";
#else
            strlcpy(c.text, "menu", sizeof(c.text));
#endif
        } else if (!strcmp(target, "radio") || !strcmp(target, "language")) {
            strlcpy(c.text, target, sizeof(c.text));
        } else {
            return "target must be settings, radio, language or home";
        }
        postUi(c);
        r["status"] = "opened";
        return nullptr;
    };
    h.readSettings = [](JsonObject out) { settingsForAssistant(out); };
    h.writeSetting = [](const char* field, const char* value, JsonObject r) -> const char* {
        if (const char* why = settingProblem(field, value)) return why;
        if (!handleSet(String(field), String(value))) return "unknown setting or a value it does not take - see settings get";
        JsonDocument now;
        settingsForAssistant(now.to<JsonObject>());
        r["field"] = field;
        r["now"] = now["values"][field];
        r["status"] = "saved";
        return nullptr;
    };
    agent.setUiHooks(h);
}

#if defined(BOARD_SP154) || defined(KEY_SETTINGS_WINDOW)
/** T248: the one-key settings window's items (each change goes through the console's `set`, as Studio's do).
 *  T259: also the Zhengchen camera's (no touch: hold BOOT on the home face, VOL+ = next, VOL- = change) */
static void setupKeySettings() {
    using Item = KeySettingsScreen::Item;
    auto pct = [](int v) -> String { return String(v) + "%"; };
    auto step10 = [](const char* field, int v, int lo) {  // +10, past 100 back to the lowest
        handleSet(field, String(v >= 100 ? lo : (v / 10 + 1) * 10));
    };
    std::vector<Item> items;
    items.push_back({"เสียงวิทยุ / เพลง", [pct]() -> String { return pct(gSettings.get().volume); },
                     [step10]() { step10("volume", gSettings.get().volume, 0); }, nullptr});
    items.push_back({"เสียงผู้ช่วย", [pct]() -> String { return pct(gSettings.get().aiVolume); },
                     [step10]() { step10("aivolume", gSettings.get().aiVolume, 10); }, nullptr});
    items.push_back({"ความสว่างจอ", [pct]() -> String { return pct(gSettings.get().brightness); },
                     [step10]() { step10("brightness", gSettings.get().brightness, 10); }, nullptr});
    items.push_back({"ไมค์", []() -> String { return String(agent.micMuted() ? "ปิดอยู่" : "เปิดอยู่"); },
                     []() { agent.uiToggleMic(); }, nullptr});
    items.push_back({"ความไวไมค์", []() -> String { return String(gSettings.get().micGain) + " / 7"; },
                     []() { handleSet("micgain", String((gSettings.get().micGain + 1) % 8)); },
                     []() -> String { return String("ค่าเริ่มต้น 5 • มากไป = ได้ยินเสียงรบกวน"); }});
#if defined(LCD_SQUARE_PANEL)  // T259: the 320x240 face is always the eyes
    items.push_back({"หน้าหลัก", []() -> String { return String(faceThemeLabel(gSettings.get().faceTheme)); },
                     []() { handleSet("facetheme", String((gSettings.get().faceTheme + 1) % kFaceThemeCount)); }, nullptr});
#endif
    items.push_back({"คำปลุก",
                     []() -> String {
                         const wakewords::Word* w = wakewords::at(gSettings.get().wakeWord);
                         return String(w ? w->label : "-");
                     },
                     []() {  // the next word this board's model partition has
                         const size_t cur = gSettings.get().wakeWord;
                         for (size_t k = 1; k < 32; k++) {
                             const size_t i = (cur + k) % 32;
                             const wakewords::Word* w = wakewords::at(i);
                             if (w && agent.wakeWord().has(w->model)) {
                                 handleSet("wakeword", String(w->key));
                                 return;
                             }
                         }
                     },
                     nullptr});
    items.push_back({"ผู้ช่วย (ชุดตั้งค่า)",
                     []() -> String {
                         const SettingsData s = gSettings.get();
                         for (size_t i = 0; i < persona::kProfileCount; i++) {
                             if (!strcmp(s.profile, persona::kProfiles[i].id)) return String(persona::kProfiles[i].agentName);
                         }
                         return String(s.agentName) + " (กำหนดเอง)";
                     },
                     []() {
                         const SettingsData s = gSettings.get();
                         size_t cur = persona::kProfileCount - 1;
                         for (size_t i = 0; i < persona::kProfileCount; i++) {
                             if (!strcmp(s.profile, persona::kProfiles[i].id)) cur = i;
                         }
                         handleSet("profile", String(persona::kProfiles[(cur + 1) % persona::kProfileCount].id));
                     },
                     []() -> String { return String("เปลี่ยนชื่อ เสียง และนิสัยทั้งชุด"); }});
    items.push_back({"โมเดล AI", []() -> String { return String(liveModelLabel(gSettings.get().model)); },
                     []() { handleSet("model", String((gSettings.get().model + 1) % (int)LiveModel::Count)); },
                     nullptr});
    items.push_back({"ภาษาที่ผู้ช่วยพูด", []() -> String { return String(aiLanguageLabel(gSettings.get().language)); },
                     []() { handleSet("language", String((gSettings.get().language + 1) % (int)AiLanguage::Count)); },
                     nullptr});
    items.push_back({"พักหน้าจอหลัง",
                     []() -> String {
                         const int m = gSettings.get().clockMinutes;
                         return m ? String(m) + " นาที" : String("ไม่พักหน้าจอ");
                     },
                     []() {
                         static const int k[] = {1, 2, 3, 5, 10, 15, 30, 0};
                         const int m = gSettings.get().clockMinutes;
                         int next = k[0];
                         for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
                             if (k[i] == m) next = k[(i + 1) % (sizeof(k) / sizeof(k[0]))];
                         }
                         handleSet("clock", String(next));
                     },
                     nullptr});
    items.push_back({"ธีมนาฬิกาพักจอ", []() -> String { return String(clockThemeLabel(gSettings.get().clockTheme)); },
                     []() { handleSet("clocktheme", String((gSettings.get().clockTheme + 1) % kClockThemeCount)); },
                     nullptr});
    items.push_back({"หมุนจอ", []() -> String { return String(gSettings.get().rotation == 3 ? "กลับหัว 180°" : "ปกติ"); },
                     []() { handleSet("rotation", gSettings.get().rotation == 3 ? "1" : "3"); }, nullptr});
    // T255: firmware update from GitHub (the touch menu's อัปเดตเฟิร์มแวร์, system/OtaUpdater) - two presses check,
    // two presses on a new version arm it and two more within 8 s install it (settings and memory stay)
    static uint32_t otaArmedAt = 0;
    auto otaArmed = []() { return otaArmedAt && millis() - otaArmedAt < 8000; };
    items.push_back({"อัปเดตเฟิร์มแวร์",
                     [otaArmed]() -> String {
                         switch (gOta.state()) {
                             case OtaUpdater::State::Checking: return String("กำลังตรวจสอบ...");
                             case OtaUpdater::State::UpToDate: return String("ล่าสุดแล้ว v") + FIRMWARE_VERSION;
                             case OtaUpdater::State::Available:
                                 return (otaArmed() ? String("ติดตั้ง v") : String("มี v")) + gOta.latest();
                             case OtaUpdater::State::Downloading:
                                 return String("ดาวน์โหลด ") + (int)gOta.progress() + "%";
                             case OtaUpdater::State::Ready: return String("ติดตั้งแล้ว รีสตาร์ท...");
                             case OtaUpdater::State::Error: return String("ไม่สำเร็จ");
                             default: return String("v") + FIRMWARE_VERSION;
                         }
                     },
                     [otaArmed]() {
                         const OtaUpdater::State st = gOta.state();
                         if (st == OtaUpdater::State::Available) {
                             if (otaArmed()) {
                                 otaArmedAt = 0;
                                 gOta.requestInstall();
                             } else {
                                 otaArmedAt = millis() ? millis() : 1;
                             }
                         } else if (!gOta.busy()) {
                             gOta.requestCheck();
                         }
                     },
                     [otaArmed]() -> String {  // short: one line of 240 px
                         if (gOta.pendingVerify()) return String("ยืนยันเวอร์ชันใหม่ (1 นาที)");
                         switch (gOta.state()) {
                             case OtaUpdater::State::Available:
                                 return otaArmed() ? String("กด 2 อีกครั้งภายใน 8 วิ")
                                                   : String("ตอนนี้ v") + FIRMWARE_VERSION;
                             case OtaUpdater::State::Downloading:
                             case OtaUpdater::State::Ready: return String("ห้ามปิดเครื่อง");
                             case OtaUpdater::State::Error: return gOta.error();
                             default: return String("ตรวจเวอร์ชันใหม่จาก GitHub");
                         }
                     },
                     [otaArmed]() -> const char* {
                         switch (gOta.state()) {
                             case OtaUpdater::State::Available: return otaArmed() ? "ยืนยัน" : "ติดตั้ง";
                             case OtaUpdater::State::Checking:
                             case OtaUpdater::State::Downloading:
                             case OtaUpdater::State::Ready: return nullptr;
                             case OtaUpdater::State::Error: return "ลองใหม่";
                             default: return "ตรวจ";
                         }
                     }});
    items.push_back({"ข้อมูลเครื่อง",
                     []() -> String {
                         const char* ss = agent.wifiSsid();
                         return String(*ss ? ss : "ไม่ได้ต่อ Wi-Fi");
                     },
                     nullptr,
                     []() -> String {
                         return String("fw ") + FIRMWARE_VERSION + "  •  " +
                                (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("-"));
                     }});
    items.push_back({"ออก", []() -> String { return String("กลับหน้าหลัก"); },
                     []() {
                         UiCommand c{};
                         c.type = UiCommand::Home;
                         postUi(c);
                     },
                     nullptr});
    gKeySettings.setItems(std::move(items));
}
#endif

void setup() {
#if defined(BOARD_WATCHER)
    rtc_gpio_deinit((gpio_num_t)EXPANDER_INT);  // T233: woken from "off" on USB by the knob button (watcherPowerOff)
#endif
#if defined(BAT_LATCH_PIN)
    // T230 (Waveshare 1.54): release deep-sleep RTC hold (if waking from USB power-off) and hold the power latch HIGH
    // before anything else — on battery the PWR key only powers the board while held.
    rtc_gpio_hold_dis((gpio_num_t)BAT_LATCH_PIN);
#if defined(KEY_POWER)
    rtc_gpio_deinit((gpio_num_t)KEY_POWER);
#else
    rtc_gpio_deinit((gpio_num_t)BOOT_BUTTON);  // T244 (Spotpear 1.54): woken from "off" on USB by BOOT (sp154PowerOff)
#endif
    pinMode(BAT_LATCH_PIN, OUTPUT);
    digitalWrite(BAT_LATCH_PIN, HIGH);
#endif
    mbedtls_platform_set_calloc_free(tlsCalloc, heap_caps_free);  // before any TLS connection
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setRxBufferSize(kRxBuf);  // console lines with Thai JSON exceed the 256-byte default
    Serial.setTxBufferSize(4096);  // whole "<TAG> <json>" replies fit without blocking
    // a reading host drains the 4 KB buffer in milliseconds; a host that holds the port without reading
    // (ESP32-AI Studio busy/disconnected) made every log line wait 500 ms: the agent loop stalled 10 s and
    // 45 s right after a wake (T065). Now such lines are dropped instead.
    Serial.setTxTimeoutMs(20);
#else
    // T235 (Watcher): UART0 through the board's CH342 - the buffers are fixed once begin() runs, so the song-upload
    // size from the start; the UART always drains (no host = no flow control), a line never waits on the PC
    Serial.setRxBufferSize(kRxBufUpload);
    Serial.setTxBufferSize(4096);
#endif
    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.onEvent(ARDUINO_HW_CDC_TX_EVENT, onUsbHostRead);  // T238: serialTxGuard()
#endif
    const uint32_t t0 = millis();
    while (!Serial && millis() - t0 < 1500) delay(10);

    Serial.println("========================================");
    Serial.printf("  ESP32-AI Personal Assistant v%s\n", FIRMWARE_VERSION);
    Serial.println("  Board: " BOARD_LABEL " N16R8");
    Serial.println("  Board id: " BOARD_CHIP);  // T261: the Flasher's scan names the board by this (labels differ from its names)
    Serial.println("========================================");
    Serial.printf("[PSRAM] %u KB\n", ESP.getPsramSize() / 1024);

    uiQueue = xQueueCreate(8, sizeof(UiCommand*));
    WiFi.persistent(false);  // the driver must not keep its own plain-text copy of SSID + password in NVS
    gSettings.begin();       // secrets are sealed with SecretBox (and old plain copies wiped once)
    smarthome::begin();      // T254: the Tuya keys into RAM before any session declares smart_home
    const SettingsData cfg = gSettings.get();

#if defined(BOARD_WATCHER)
    // T233: the expander first - it switches on the rails of the screen, the codec, the SD card (xiaozhi's order)
    i2c.begin(BUS_SDA, BUS_SCL, BUS_I2C_FREQ);
    gExpander.begin(&i2c, EXPANDER_I2C_ADDR);
    pinMode(EXPANDER_INT, INPUT_PULLUP);
    i2cTouch.begin(TOUCH_SDA, TOUCH_SCL, TOUCH_I2C_FREQ, &Wire1);
#elif defined(BOARD_SP154)
    // T244: the ES8311 on I2C0 (15 / 14), the touch on its own bus (I2C1 11 / 7) - xiaozhi's two buses
    i2c.begin(ES8311_SDA, ES8311_SCL, 400000);
    i2cTouch.begin(TOUCH_SDA, TOUCH_SCL, TOUCH_I2C_FREQ, &Wire1);
#else
    i2c.begin(TOUCH_SDA, TOUCH_SCL, TOUCH_I2C_FREQ);
#endif
#if defined(BOARD_ZHENGCHEN)
    // T259: the expander before the screen - its P0 is the screen's CS (held low), the camera stays powered down;
    // the amplifier goes on after the codec (below)
    gExpander.begin(&i2c, PCA9557_I2C_ADDR, Pca9557::kCamOff);
#endif

    lcd.init();
    lcd.fillScreen(0x0000);
    gUi.begin(&lcd, cfg.rotation, &agent);
    gUi.setInvert(cfg.lcdInvert);
    gUi.setBrightness(cfg.brightness ? cfg.brightness : 10);  // T230: saved at 0 % (backlight off) - boot at 10 %
    gUi.setTouchTransform(cfg.touchMap);
    if (cfg.touchCal) {
        TouchCalibration cal;
        cal.valid = true;
        cal.xAxis = cfg.calXAxis;
        cal.yAxis = cfg.calYAxis;
        cal.xScale = cfg.calXs;
        cal.xOffset = cfg.calXo;
        cal.yScale = cfg.calYs;
        cal.yOffset = cfg.calYo;
        cal.rotation = cfg.calRot;
        gUi.setCalibration(cal);
    }
    gFace.begin([]() { settingsui::openMenu(); }, []() { gUi.push(&gRadioUi); });
    gFace.setOpenAlerts([]() { settingsui::openAlerts(); });  // T141: the bell
    gFace.setOpenWifi([]() { settingsui::openPage("wifi"); });  // T230: the Wi-Fi corner of the 240x240 face
#if !defined(LCD_SQUARE_PANEL)
    gFace.setOpenLanguage([]() { settingsui::openLanguageModes(0); });  // T238: the face's button
#endif
    gRadioUi.begin(&audio);
    gCard.begin();
    gSignalCard.begin();  // T190
    gUi.push(&gFace);
#if !defined(LCD_SQUARE_PANEL) && !defined(BOARD_NO_TOUCH)  // T230: the 240x240 board's touch is mapped exactly
    if (!cfg.touchCal) settingsui::openCalibration();  // first boot: fix the touch axes (T259: none without touch)
#endif
    gUi.frame(millis());

#if defined(BOARD_WATCHER)
    touch.begin(&i2cTouch, TOUCH_RST, TOUCH_INT);
    pinMode(KNOB_A, INPUT_PULLUP);
    pinMode(KNOB_B, INPUT_PULLUP);
    gKnobState = (uint8_t)((digitalRead(KNOB_A) << 1) | digitalRead(KNOB_B));
    attachInterrupt(KNOB_A, knobIsr, CHANGE);
    attachInterrupt(KNOB_B, knobIsr, CHANGE);
#elif defined(BOARD_SP154)
    gSpTouch = touch.begin(&i2cTouch, TOUCH_RST, TOUCH_INT, false) && touch.found();  // T244: units without touch
    agent.setNoTouch(!gSpTouch);
    gFace.setAlwaysShowStatus(!gSpTouch);  // no touch: keep status icons visible whenever AI is awake
    gLangUi.keyHints = !gSpTouch;  // T247: the interpreter's buttons name the BOOT presses
#elif defined(BOARD_NO_TOUCH)
    agent.setNoTouch(true);  // T259 (Zhengchen camera): set up through Studio / the Flasher app, the keys or by voice
    gLangUi.keyHints = true;  // the interpreter's buttons name the BOOT presses
#else
    touch.begin(&i2c, TOUCH_RST, TOUCH_INT);
#endif
    pinMode(BOOT_BUTTON, INPUT_PULLUP);
#if defined(BOARD_SP154)
    attachInterrupt(BOOT_BUTTON, bootEdgeIsr, CHANGE);
    pinMode(BAT_CHARGE_PIN, INPUT_PULLUP);  // (xiaozhi: input + pull-up, HIGH = charging)
#elif defined(BOARD_ZHENGCHEN)
    pinMode(KEY_VOL_UP, INPUT_PULLUP);
    pinMode(KEY_VOL_DOWN, INPUT_PULLUP);
    pinMode(BAT_CHARGE_PIN, INPUT);  // T259 (xiaozhi: no pull, HIGH = charging)
#elif defined(BOARD_CHDBOX)
    pinMode(BAT_CHARGE_PIN, INPUT_PULLUP);  // T260 (xiaozhi: pull-up, LOW = charging)
#endif
#if defined(BOARD_WS154)
    pinMode(KEY_VOL_UP, INPUT_PULLUP);
    pinMode(KEY_POWER, INPUT_PULLUP);
    for (uint8_t k = 0; k < 3; k++) attachInterruptArg(kKeyPins[k], keyEdgeIsr, (void*)(uintptr_t)k, CHANGE);
    pinMode(BAT_CHARGE_PIN, INPUT_PULLUP);
    imu.begin(&i2c, IMU_I2C_ADDR);
    gMotion.setTurn(gUi.turn());
#endif
#if RGB_LED_PIN >= 0
    rgbLed.begin();
    rgbLed.setBrightness(50);
    rgbLed.setPixelColor(0, rgbLed.Color(50, 50, 50));
    rgbLed.show();
#endif
    // T135: the clock survives a reset (RTC) but the zone did not - the clock face showed UTC until Wi-Fi was up
    setenv("TZ", TIME_TZ, 1);
    tzset();
    analogReadResolution(12);
    (void)analogReadMilliVolts(VBAT_ADC_PIN);  // attaches ADC channel cleanly at 11 dB without HAL warning

    storage.begin();
    // Wi-Fi password / API key: sealed on the SD card when there is one (else NVS);
    // also imports ai-setup.txt from the card root. Before agent.begin(), which reads the settings.
    gSettings.attachSecretStore(storage.kind() == StorageKind::SdCard ? "/sdcard" : nullptr);
    if (!audio.begin(&i2c)) gFace.setSystemText("ระบบเสียงผิดพลาด (ES8311 / I2S) ดู Serial log", 0);
#if defined(BOARD_ZHENGCHEN)
    audio.setPaHook([](bool on) { gExpander.set(Pca9557::kAmp, on); });  // T259: amp auto-off when silent
    gExpander.set(Pca9557::kAmp, false);
#elif defined(BOARD_WATCHER)
    audio.setPaHook([](bool on) { gExpander.set(Tca9555::kCodecPa, on); });  // T233: amp auto-off when silent
    gExpander.set(Tca9555::kCodecPa, false);
#endif
    gStations.begin(storage.kind() != StorageKind::None ? storage.agentDir() : "");  // radio_stations.json
    gRadio.begin(&audio);  // Internet radio task (idle until play_radio)
    gMusic.begin(storage.kind() == StorageKind::SdCard ? "/sdcard/music" : "");  // MP3 songs (T122)
    gPhone.begin();  // before the agent: a paired phone declares the `navigate` tool (wiki 18)
    agent.begin(&audio, &gFace, &storage);
    setupAssistantHooks();  // T248: the assistant's `screen` / `settings` tools
#if defined(BOARD_SP154) || defined(KEY_SETTINGS_WINDOW)
    setupKeySettings();  // T248: the one-key settings window (T259: the Zhengchen camera's key window)
#endif

    // Firmware updates from GitHub Releases: quiet the assistant for the download, restart through the
    // agent (clean Live close + memory flush), report on the face. Also confirms / reports a fresh update.
    gOta.onPrepare = []() {
        gRadio.stop();
        tvstream::setPaused(true);
        agent.requestSleepNow();
    };
    gOta.onFinish = []() { tvstream::setPaused(false); };
    gOta.onReboot = []() { agent.uiRestart(); };
    gOta.onNotice = [](const char* text, uint32_t holdMs) { gFace.setSystemText(text, holdMs); };
    gOta.begin();

    if (audio.i2sReady()) audio.startTasks();
    agent.startTask();
    // 1-hour soak: 7.4 of 10 KB never used; T113 (dash info page included): ~3 KB used of 8 -> 6 KB
    xTaskCreatePinnedToCore(uiTask, "ui", 6144, nullptr, 3, nullptr, 1);
#if RGB_LED_PIN >= 0
    xTaskCreatePinnedToCore(ledTask, "led", 3072, nullptr, 1, nullptr, 0);
#endif

    audio.playTone(660, 90, 3000);
    audio.playTone(990, 120, 3000);
    printStatus();
    Serial.println("[Setup] Complete - type 'help' for console commands");
}

void loop() {
    pollConsole();
    static uint32_t lastReport = 0;
    static size_t lastMin = SIZE_MAX;
    if (millis() - lastReport > 60000) {
        lastReport = millis();
        // T119: the largest free block too - TLS / esp-aes fail on a fragmented heap long before "free" reaches 0
        const size_t minFree = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
        Serial.printf("[Health] heap %u KB (min %u KB, largest %u KB), psram %u KB, state %d\n", ESP.getFreeHeap() / 1024,
                      (unsigned)(minFree / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
                      ESP.getFreePsram() / 1024, (int)agent.state());
        // a new low since boot under 16 KB: say what was running (the "min 10 KB / 15 KB" of T110 / T100 had no culprit)
        if (minFree < 16 * 1024 && minFree < lastMin) {
            Serial.printf("[Health] LOW internal RAM: min %u KB (state %d, radio %s, ota %s)\n", (unsigned)(minFree / 1024),
                          (int)agent.state(), gRadio.active() ? "on" : "off", gOta.busy() ? "busy" : "idle");
        }
        lastMin = minFree;
    }
    gMusic.uploadTick(millis());
    static bool uploadWas = false;
#if ARDUINO_USB_CDC_ON_BOOT
    if (uploadWas && !gMusic.uploading()) Serial.setRxBufferSize(kRxBuf);  // the 10 KB back (the PC now waits for OK)
#endif
    uploadWas = gMusic.uploading();
    // a song from ESP32-AI Studio comes 1 KB per console line, each waiting for its ACK: poll fast meanwhile
    vTaskDelay(pdMS_TO_TICKS(gMusic.uploading() ? 1 : 20));
}
