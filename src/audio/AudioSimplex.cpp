/**
 * @file AudioSimplex.cpp
 * @brief T221: audio for boards without a codec (AUDIO_SIMPLEX, the JC3248W535) - an I2S class-D amplifier on I2S0
 *        and an external I2S MEMS microphone on I2S1. The rest of AudioManager (buffers, capture, tones) is shared.
 *
 * Taken from the XH-S3E-AI's firmware-s3-mini/src/audio/AudioManager.cpp (our own code) with two changes:
 *   - the speaker gets 16-bit STEREO frames, the same sample in both slots: the JC3248W535's amplifier (U4, an NS4168
 *     or MAX98357 class part - its marking is not published) picks a channel by its CTRL / SD_MODE strap, so it
 *     plays whichever one it takes;
 *   - the mic's data pin has the pull-down on: the board has no microphone, and an empty I2S input then reads
 *     silence instead of noise (no false wake-ups); after 10 s of exact zeros it says where to connect one.
 * The echo reference is what the speaker was sent (downsampled to 16 kHz): exact, so it is always "on".
 */

#include "AudioManager.h"

#if defined(AUDIO_SIMPLEX)

#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <string.h>

#include "../app/AppConfig.h"
#include "pins_config.h"

namespace {
constexpr size_t kOutChunkSamples = 480;  // 20 ms @ 24 kHz
constexpr size_t kInChunkSamples = 320;   // 20 ms @ 16 kHz (the mic runs at the upload rate directly)

int16_t* samples16(size_t n) {
    void* p = heap_caps_malloc(n * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_malloc(n * sizeof(int16_t), MALLOC_CAP_8BIT);
    if (p) memset(p, 0, n * sizeof(int16_t));
    return (int16_t*)p;
}

int32_t* samples32(size_t n) {
    void* p = heap_caps_malloc(n * sizeof(int32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_malloc(n * sizeof(int32_t), MALLOC_CAP_8BIT);
    if (p) memset(p, 0, n * sizeof(int32_t));
    return (int32_t*)p;
}

float rmsOf(const int16_t* s, size_t n) {
    if (n == 0) return 0.0f;
    float acc = 0.0f;
    for (size_t i = 0; i < n; i++) {
        const float v = s[i] / 32768.0f;
        acc += v * v;
    }
    return sqrtf(acc / n);
}

/** 0-100 -> a digital gain (there is no codec volume): squared, so the low end is usable. */
float volumeScale(int vol) {
    if (vol <= 0) return 0.0f;
    if (vol >= 100) return 1.0f;
    const float x = vol / 100.0f;
    return x * x;
}
}  // namespace

bool AudioManager::begin(I2cBus*) {
    Serial.println("[Audio] Initializing (no codec: I2S amplifier + external I2S mic)...");
    if (!_playback.init(AUDIO_PLAYBACK_BUFFER) || !_capture.init(AUDIO_CAPTURE_BUFFER) || !_radio.init(AUDIO_RADIO_BUFFER) ||
        !_echoRefRing.init(16 * 1024)) {
        Serial.println("[Audio] ERROR: ring buffer allocation failed");
        return false;
    }
    if (PA_ENABLE >= 0) {
        pinMode(PA_ENABLE, OUTPUT);
        digitalWrite(PA_ENABLE, PA_ACTIVE_LEVEL == LOW ? HIGH : LOW);
    }
    _paOn = false;
    _i2sReady = initI2S();
    if (!_i2sReady) return false;
    _echoRef = true;  // the reference is what was sent to the speaker
    _micRight = false;
    setVolume(_volume);
    Serial.printf("[Audio] Ready: speaker I2S0 (BCLK %d, WS %d, DOUT %d) %d Hz | mic I2S1 (SCK %d, WS %d, SD %d) %d Hz\n",
                  SPK_BCLK, SPK_LRCK, SPK_DOUT, AUDIO_I2S_RATE, MIC_SCK, MIC_WS, MIC_DIN, AUDIO_UPLOAD_RATE);
    return true;
}

bool AudioManager::initI2S() {
    // 1. Speaker: I2S0 TX, Philips 16-bit stereo, no MCLK
    i2s_chan_config_t tx = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    tx.dma_desc_num = 8;
    tx.dma_frame_num = 240;
    tx.auto_clear = true;
    if (i2s_new_channel(&tx, &_tx, nullptr) != ESP_OK) {
        Serial.println("[Audio] i2s_new_channel TX (I2S0) failed");
        return false;
    }
    i2s_std_config_t txCfg = {};
    txCfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_I2S_RATE);
    txCfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    txCfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    txCfg.gpio_cfg.bclk = (gpio_num_t)SPK_BCLK;
    txCfg.gpio_cfg.ws = (gpio_num_t)SPK_LRCK;
    txCfg.gpio_cfg.dout = (gpio_num_t)SPK_DOUT;
    txCfg.gpio_cfg.din = I2S_GPIO_UNUSED;
    if (i2s_channel_init_std_mode(_tx, &txCfg) != ESP_OK || i2s_channel_enable(_tx) != ESP_OK) {
        Serial.println("[Audio] I2S0 TX init / enable failed");
        return false;
    }

    // 2. Microphone: I2S1 RX at 16 kHz, 32-bit mono left (INMP441 with L/R to GND)
    i2s_chan_config_t rx = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    rx.dma_desc_num = 6;
    rx.dma_frame_num = 320;
    rx.auto_clear = true;
    if (i2s_new_channel(&rx, nullptr, &_rx) != ESP_OK) {
        Serial.println("[Audio] i2s_new_channel RX (I2S1) failed");
        return false;
    }
    i2s_std_config_t rxCfg = {};
    rxCfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_UPLOAD_RATE);
    rxCfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
    rxCfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    rxCfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    rxCfg.gpio_cfg.bclk = (gpio_num_t)MIC_SCK;
    rxCfg.gpio_cfg.ws = (gpio_num_t)MIC_WS;
    rxCfg.gpio_cfg.dout = I2S_GPIO_UNUSED;
    rxCfg.gpio_cfg.din = (gpio_num_t)MIC_DIN;
    if (i2s_channel_init_std_mode(_rx, &rxCfg) != ESP_OK || i2s_channel_enable(_rx) != ESP_OK) {
        Serial.println("[Audio] I2S1 RX init / enable failed");
        return false;
    }
    gpio_pulldown_en((gpio_num_t)MIC_DIN);  // nothing connected = silence, not noise
    return true;
}

void AudioManager::outLoop() {
    static int16_t* const chunk = samples16(kOutChunkSamples);
    static int16_t* const radio = samples16(kOutChunkSamples);
    static int16_t* const mixed = samples16(kOutChunkSamples);
    static int16_t* const stereo = samples16(kOutChunkSamples * 2);
    static int16_t* const ref16 = samples16(Downsampler24to16::maxOutput(kOutChunkSamples));
    const size_t radioPrebufferBytes = (size_t)AUDIO_I2S_RATE * 2 * AUDIO_RADIO_PREBUFFER_MS / 1000;

    for (;;) {
        // ---- assistant voice: adaptive jitter buffer (as the codec boards) ----
        const size_t avail = _playback.available();
        voiceGate(avail);  // T238: shared with the codec boards (AudioManager.cpp)
        const size_t ravail = _radio.available();
        if (!_radioOn && ravail >= radioPrebufferBytes) _radioOn = true;
        if (_radioOn && ravail == 0) _radioOn = false;

        static uint32_t lastWrite = 0;
        static uint32_t idleSince = 0;
        if (!_playing && !_radioOn) {
            _playLevel *= 0.85f;
            lastWrite = 0;
            if (_paOn) {
                const uint32_t now = millis();
                if (!idleSince) idleSince = now ? now : 1;
                else if (now - idleSince >= 2000) setPa(false);
            }
            vTaskDelay(pdMS_TO_TICKS(_paOn ? 5 : 20));
            continue;
        }
        idleSince = 0;
        if (!_paOn) {
            setPa(true);
            vTaskDelay(pdMS_TO_TICKS(15));
        }

        size_t nv = 0, nr = 0;
        if (_playing) {
            nv = _playback.read((uint8_t*)chunk, kOutChunkSamples * sizeof(int16_t)) / 2;
            _playLevel = rmsOf(chunk, nv);
            if (_playLevel > 0.01f) _lastLoudMs = millis();  // T238
        } else {
            _playLevel *= 0.85f;
        }
        if (_radioOn) nr = _radio.read((uint8_t*)radio, kOutChunkSamples * sizeof(int16_t)) / 2;
        const size_t n = nv > nr ? nv : (nr ? nr : nv);
        for (size_t i = nv; i < n; i++) chunk[i] = 0;

        const float vGain = volumeScale(_volume);
        const float target = _radioTarget * _radioVolume;
        const float step = (target - _radioGain) / (float)(n ? n : 1) * 0.25f;
        float radioEnergy = 0.0f;
        for (size_t i = 0; i < n; i++) {
            int32_t v = (int32_t)lroundf(chunk[i] * vGain);
            if (i < nr) {
                _radioGain += step;
                const float r = radio[i] * _radioGain;
                radioEnergy += r * r;
                v += (int32_t)r;
            }
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            mixed[i] = (int16_t)v;
            stereo[2 * i] = (int16_t)v;
            stereo[2 * i + 1] = (int16_t)v;
        }
        if (!nr) _radioGain = target;
        _radioLevel = nr ? sqrtf(radioEnergy / (float)nr) / 32768.0f : 0.0f;

        const size_t refN = _refResampler.process(mixed, n, ref16);  // the echo reference, 16 kHz
        _echoRefRing.write((const uint8_t*)ref16, refN * sizeof(int16_t));

        size_t written = 0;
        const uint32_t t = millis();
        if (lastWrite && t - lastWrite > _maxOutGapMs) _maxOutGapMs = t - lastWrite;
        if (nv && lastWrite && t - lastWrite > _replyOutGap) _replyOutGap = t - lastWrite;
        i2s_channel_write(_tx, stereo, n * 4, &written, portMAX_DELAY);  // paced by the DMA
        lastWrite = millis();
        if (nv) _lastPlayMs = millis();
    }
}

void AudioManager::inLoop() {
    static int32_t* const rx32 = samples32(kInChunkSamples);
    static int16_t* const ref16 = samples16(kInChunkSamples);
    static int16_t* const pairs = samples16(kInChunkSamples * 2);
    float prevX = 0.0f, prevY = 0.0f;
    uint32_t silentBlocks = 0;
    bool told = false;

    for (;;) {
        size_t bytesRead = 0;
        if (i2s_channel_read(_rx, rx32, kInChunkSamples * sizeof(int32_t), &bytesRead, portMAX_DELAY) != ESP_OK || bytesRead == 0) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        const size_t m = bytesRead / sizeof(int32_t);
        _inBlocks = _inBlocks + 1;
        if (!_captureOn && told) {
            if (_echoRefRing.available() > 0) _echoRefRing.clear();
            _micLevel = 0.0f;
            continue;
        }
        const size_t refGot = _echoRefRing.read((uint8_t*)ref16, m * sizeof(int16_t)) / sizeof(int16_t);
        if (refGot < m) memset(ref16 + refGot, 0, (m - refGot) * sizeof(int16_t));

        // software mic gain: step 5 = >> 12 (the XH-S3E-AI's nominal), 6 dB a step
        const int shift = constrain(12 - ((int)_micGain - 5), 8, 16);
        bool allZero = true;
        float sl = 0.0f, sr = 0.0f;
        for (size_t i = 0; i < m; i++) {
            allZero = allZero && rx32[i] == 0;
            const float x = (float)(rx32[i] >> shift);
            const float y = x - prevX + 0.995f * prevY;  // DC block
            prevX = x;
            prevY = y;
            int32_t s = (int32_t)lroundf(y);
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            pairs[2 * i] = (int16_t)s;
            pairs[2 * i + 1] = ref16[i];
            const float fn = s / 32768.0f, fr = ref16[i] / 32768.0f;
            sl += fn * fn;
            sr += fr * fr;
        }
        silentBlocks = allZero ? silentBlocks + 1 : 0;
        if (!told && silentBlocks >= 500) {  // 10 s of exact zeros: no microphone on the pins
            told = true;
            Serial.printf("[Audio] mic: no signal - this board has no microphone of its own: connect an I2S MEMS mic "
                          "(INMP441: SCK IO%d, WS IO%d, SD IO%d, L/R GND, VDD 3V3)\n", MIC_SCK, MIC_WS, MIC_DIN);
        }
        _rmsLeft = m ? sqrtf(sl / m) : 0.0f;
        _rmsRight = m ? sqrtf(sr / m) : 0.0f;
        _micLevel = _rmsLeft;
        if (_captureOn && _capture.freeSpace() >= m * 4) _capture.write((const uint8_t*)pairs, m * 4);
    }
}

bool AudioManager::setVolume(int volume) {
    _volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
    return true;  // applied digitally in outLoop()
}

void AudioManager::setRadioVolume(int volume) {
    _radioVolumeSetting = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
    _radioVolume = volumeScale(_radioVolumeSetting);
}

#endif  // AUDIO_SIMPLEX
