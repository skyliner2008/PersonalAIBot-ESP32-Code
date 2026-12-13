/**
 * @file AudioManager.cpp
 * @brief ES8311 + I2S full-duplex audio with PSRAM ring buffers
 * @see wiki/01-Hardware-ES3C28P-Pinout.md
 */

#include "AudioManager.h"

#include <esp_heap_caps.h>
#include <math.h>
#include <string.h>

#include "../app/AppConfig.h"
#include "pins_config.h"

namespace {
constexpr i2s_port_t kPort = I2S_NUM_0;
constexpr int kDmaBufCount = 8;  // 80 ms: rides out short stalls of the output task (Wi-Fi bursts)
constexpr int kDmaBufLen = 240;  // frames per DMA buffer = 10 ms @ 24 kHz
constexpr size_t kOutChunkSamples = 480;  // 20 ms
constexpr size_t kInChunkSamples = 480;   // 20 ms @ 24 kHz -> 320 samples @ 16 kHz
constexpr uint32_t kPaIdleOffMs = 2000;   // turn speaker amplifier off after this much silence (saves quiescent draw)

/** A work buffer of the audio loops, in PSRAM (T113: ~13 KB of internal RAM back for TLS / Bluetooth). The I2S driver
 *  copies between its own internal DMA buffers and these with the CPU, so they need not be DMA-capable. */
int16_t* psramSamples(size_t n) {
    void* p = heap_caps_malloc(n * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = heap_caps_malloc(n * sizeof(int16_t), MALLOC_CAP_8BIT);
    return (int16_t*)p;
}

// The bus runs as 16-bit STEREO frames: mono playback is duplicated to L/R, and
// the mic channel is picked automatically (which slot the ES8311 ADC data lands
// in differs between setups).

float rms(const int16_t* s, size_t n) {
    if (n == 0) return 0.0f;
    uint64_t acc = 0;
    for (size_t i = 0; i < n; i++) {
        const int32_t v = s[i];
        acc += (uint64_t)(v * v);
    }
    return sqrtf((float)acc / (float)n) * (1.0f / 32768.0f);
}
}  // namespace

// ============================================================
// RingBuffer
// ============================================================

bool RingBuffer::init(size_t capacity) {
    _buf = (uint8_t*)heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!_buf) _buf = (uint8_t*)malloc(capacity);
    if (!_buf) return false;
    _capacity = capacity;
    _head = _tail = _count = 0;
    _mutex = xSemaphoreCreateMutex();
    return _mutex != nullptr;
}

size_t RingBuffer::write(const uint8_t* data, size_t len) {
    if (!_buf || !data || len == 0) return 0;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    const size_t n = len < (_capacity - _count) ? len : (_capacity - _count);
    const size_t first = n < (_capacity - _head) ? n : (_capacity - _head);
    memcpy(_buf + _head, data, first);
    memcpy(_buf, data + first, n - first);
    _head = (_head + n) % _capacity;
    _count += n;
    xSemaphoreGive(_mutex);
    return n;
}

size_t RingBuffer::read(uint8_t* data, size_t len) {
    if (!_buf || !data || len == 0) return 0;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    const size_t n = len < _count ? len : _count;
    const size_t first = n < (_capacity - _tail) ? n : (_capacity - _tail);
    memcpy(data, _buf + _tail, first);
    memcpy(data + first, _buf, n - first);
    _tail = (_tail + n) % _capacity;
    _count -= n;
    xSemaphoreGive(_mutex);
    return n;
}

void RingBuffer::clear() {
    if (!_mutex) return;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    _head = _tail = _count = 0;
    xSemaphoreGive(_mutex);
}

// ============================================================
// AudioManager
// ============================================================

#if !defined(AUDIO_SIMPLEX)  // T221: the codec-less boards have begin / initI2S / the loops / volume in AudioSimplex.cpp
bool AudioManager::begin(I2cBus* bus) {
    Serial.println("[Audio] Initializing...");
    if (!_playback.init(AUDIO_PLAYBACK_BUFFER) || !_capture.init(AUDIO_CAPTURE_BUFFER) || !_radio.init(AUDIO_RADIO_BUFFER)) {
        Serial.println("[Audio] ERROR: ring buffer allocation failed");
        return false;
    }

    // Amplifier off while the codec is configured (avoids pops). Active LOW on the ES3C28P / ES3C35P.
#if PA_ENABLE >= 0  // T233: the SenseCAP Watcher's amplifier is on its I/O expander (main.cpp)
    pinMode(PA_ENABLE, OUTPUT);
    digitalWrite(PA_ENABLE, PA_ACTIVE_LEVEL == LOW ? HIGH : LOW);
#endif

    // I2S first: the codec needs MCLK running when its clock tree is set up
    _i2sReady = initI2S();
    if (!_i2sReady) return false;

    if (!_codec.begin(bus, AUDIO_I2S_RATE)) {
        Serial.println("[Audio] ERROR: ES8311 init failed");
        return false;
    }
    _codec.setMicGain(AUDIO_MIC_GAIN);
    setVolume(_volume);
#if defined(AUDIO_ES7210)
    // T230: the microphone is the ES7210's MIC1 (the ES8311's ADC output is not wired); setMicGain() moves MIC1.
    // No speaker loopback reaches the ES7210 on this board: the reference is what outLoop() sends (_echoRefRing)
    if (!_adc.begin(bus, 30.0f)) Serial.println("[Audio] ERROR: ES7210 init failed (no microphone)");
    _adc.setMicGainStep(_micGain);
    _echoRef = _echoRefRing.init(32 * 1024);
    _micRight = false;
    Serial.printf("[Audio] Echo reference %s (what the speaker is sent; mic = ES7210 MIC1)\n", _echoRef ? "on" : "FAILED");
#elif defined(AUDIO_ES7243E)
    // T233: the microphone is the ES7243E's (right slot); the ES8311's ADC output is not wired. setMicGain() moves it
    if (!_mic.begin(bus, 27.0f)) Serial.println("[Audio] ERROR: ES7243E init failed (no microphone)");
    _mic.setMicGainStep(_micGain);
    _echoRef = _echoRefRing.init(32 * 1024);
    _micRight = true;
    Serial.printf("[Audio] Echo reference %s (what the speaker is sent; mic = ES7243E)\n", _echoRef ? "on" : "FAILED");
#elif AUDIO_ECHO_REF
    // ADCDAT = mic on the left slot, DAC loopback on the right (measured: wiki 01): the echo reference
    // for waking by voice over the radio now, for AEC later (wiki 14)
    _echoRef = _codec.write(0x44, 0x50);
    _micRight = false;
    Serial.printf("[Audio] Echo reference %s (ES8311 reg 0x44 = 0x50: L mic, R DAC loopback)\n", _echoRef ? "on" : "FAILED");
#endif

    // Speaker amplifier stays OFF until audio actually plays (outLoop turns it on and shuts it down after kPaIdleOffMs)
    _paOn = false;
    Serial.printf("[Audio] Ready: I2S %d Hz, playback buffer %u KB, mic -> %d Hz\n", AUDIO_I2S_RATE,
                  (unsigned)(AUDIO_PLAYBACK_BUFFER / 1024), AUDIO_UPLOAD_RATE);
    return true;
}

// Same bus as the legacy driver had (T074): master, Philips 16-bit stereo (16-bit slots: BCLK = 32 fs),
// MCLK = 256 fs (the ES8311 coefficients assume it), 8 x 240-frame DMA buffers each way, silence on underrun
bool AudioManager::initI2S() {
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(kPort, I2S_ROLE_MASTER);
    chan.dma_desc_num = kDmaBufCount;
    chan.dma_frame_num = kDmaBufLen;
    chan.auto_clear = true;  // TX sends zeros when nothing new was written (was tx_desc_auto_clear)
    esp_err_t err = i2s_new_channel(&chan, &_tx, &_rx);
    if (err != ESP_OK) {
        Serial.printf("[Audio] i2s_new_channel failed: %d\n", err);
        return false;
    }
    i2s_std_config_t cfg = {};
    cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_I2S_RATE);  // PLL source (the ESP32-S3 has no APLL), MCLK 256 fs
    cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    cfg.gpio_cfg.mclk = (gpio_num_t)I2S_MCLK;
    cfg.gpio_cfg.bclk = (gpio_num_t)I2S_BCLK;
    cfg.gpio_cfg.ws = (gpio_num_t)I2S_LRCK;
    cfg.gpio_cfg.dout = (gpio_num_t)I2S_DOUT;
    cfg.gpio_cfg.din = (gpio_num_t)I2S_DIN;
#if defined(AUDIO_ES7210)
    // T230: 32-bit slots both ways (BCLK 64 fs). The ES7210 in its 1xFS TDM sends 16-bit inputs back to back: the
    // left 32-bit word = MIC1 (the mic) over MIC2, the right one MIC3 / MIC4 (measured on the board with each
    // input's gain turned down). RX reads whole words (inLoop splits them); TX sends 16-bit samples in 32-bit slots
    // (the ES8311 takes the first 16 bits). A 4-slot TDM RX next to the standard TX never got a block on this IDF.
    cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    i2s_std_config_t rxCfg = cfg;
    rxCfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
    if ((err = i2s_channel_init_std_mode(_tx, &cfg)) != ESP_OK || (err = i2s_channel_init_std_mode(_rx, &rxCfg)) != ESP_OK) {
#else
    if ((err = i2s_channel_init_std_mode(_tx, &cfg)) != ESP_OK || (err = i2s_channel_init_std_mode(_rx, &cfg)) != ESP_OK) {
#endif
        Serial.printf("[Audio] i2s_channel_init_std_mode failed: %d\n", err);
        return false;
    }
    // the clocks run from here on: the codec needs MCLK while its clock tree is set up (begin())
    if ((err = i2s_channel_enable(_tx)) != ESP_OK || (err = i2s_channel_enable(_rx)) != ESP_OK) {
        Serial.printf("[Audio] i2s_channel_enable failed: %d\n", err);
        return false;
    }
    return true;
}
#endif  // !AUDIO_SIMPLEX

void AudioManager::startTasks() {
    xTaskCreatePinnedToCore(outTaskEntry, "audioOut", 4096, this, 6, nullptr, 0);
    // T113: ~0.9 KB of it was ever used (the work buffers moved to PSRAM): 3 KB of internal RAM back
    xTaskCreatePinnedToCore(inTaskEntry, "audioIn", 3072, this, 6, nullptr, 0);
}

void AudioManager::outTaskEntry(void* self) { static_cast<AudioManager*>(self)->outLoop(); }
void AudioManager::inTaskEntry(void* self) { static_cast<AudioManager*>(self)->inLoop(); }

#if !defined(AUDIO_SIMPLEX)
void AudioManager::outLoop() {
    static int16_t* const chunk = psramSamples(kOutChunkSamples);
    static int16_t* const radio = psramSamples(kOutChunkSamples);
    static int16_t* const stereo = psramSamples(kOutChunkSamples * 2);
#if defined(AUDIO_SOFT_ECHO_REF)
    static int16_t* const sent = psramSamples(kOutChunkSamples);  // T230: the echo reference (24 kHz mono)
#endif
    const size_t radioPrebufferBytes = (size_t)AUDIO_I2S_RATE * 2 * AUDIO_RADIO_PREBUFFER_MS / 1000;

    for (;;) {
        // ---- assistant voice: adaptive jitter buffer ----
        const size_t avail = _playback.available();
        voiceGate(avail);
        // ---- radio: sounds once a second is queued, stops when the stream runs dry ----
        const size_t ravail = _radio.available();
        if (!_radioOn && ravail >= radioPrebufferBytes) _radioOn = true;
        if (_radioOn && ravail == 0) _radioOn = false;

        static uint32_t lastWrite = 0;
        static uint32_t idleSince = 0;
        if (!_playing && !_radioOn) {
            _playLevel *= 0.85f;
            lastWrite = 0;
#if defined(AUDIO_SOFT_ECHO_REF)
            // After TX DMA has finished draining (~100 ms of silence), drop any leftover echo-ref samples so the next
            // reply starts sample-aligned with the speaker.
            if (_echoRef && _echoRefRing.available() > 0 && msSincePlayback() > 120) _echoRefRing.clear();
#endif
            if (_paOn) {
                const uint32_t now = millis();
                if (!idleSince) idleSince = now ? now : 1;
                else if (now - idleSince >= kPaIdleOffMs) setPa(false);
            }
            vTaskDelay(pdMS_TO_TICKS(_paOn ? 5 : 20));
            continue;
        }
        idleSince = 0;
        if (!_paOn) {
            setPa(true);
            vTaskDelay(pdMS_TO_TICKS(15));  // let the amplifier power up cleanly before the first sample
        }

        size_t nv = 0, nr = 0;
        if (_playing) {
            nv = _playback.read((uint8_t*)chunk, kOutChunkSamples * sizeof(int16_t)) / 2;
            _playLevel = rms(chunk, nv);  // speaking animation: the assistant only
            if (_playLevel > 0.01f) _lastLoudMs = millis();  // T238: a voice, not the interpreter's silence
        } else {
            _playLevel *= 0.85f;
        }
        if (_radioOn) nr = _radio.read((uint8_t*)radio, kOutChunkSamples * sizeof(int16_t)) / 2;
        const size_t n = nv > nr ? nv : (nr ? nr : nv);
        for (size_t i = nv; i < n; i++) chunk[i] = 0;

        // radio gain ramps toward the target within the chunk (no clicks when ducking)
        const float target = _radioTarget * _radioVolume;  // the duck and the radio's own volume, ramped together
        const float step = (target - _radioGain) / (float)(n ? n : 1) * 0.25f;  // ~80 ms to settle
        float radioEnergy = 0.0f;
#if defined(AUDIO_SOFT_VOLUME)
        const float voiceGain = _voiceGain;  // T246: the voice's volume in the mix (the codec stays put)
#endif
        for (size_t i = 0; i < n; i++) {
#if defined(AUDIO_SOFT_VOLUME)
            int32_t v = (int32_t)(chunk[i] * voiceGain);
#else
            int32_t v = chunk[i];
#endif
            if (i < nr) {
                _radioGain += step;
                const float r = radio[i] * _radioGain;
                radioEnergy += r * r;
                v += (int32_t)r;
            }
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            stereo[2 * i] = (int16_t)v;
            stereo[2 * i + 1] = (int16_t)v;
        }
        if (!nr) _radioGain = target;
        _radioLevel = nr ? sqrtf(radioEnergy / (float)nr) / 32768.0f : 0.0f;
#if defined(AUDIO_SOFT_ECHO_REF)
        for (size_t i = 0; i < n; i++) sent[i] = stereo[2 * i];
        _echoRefRing.write((const uint8_t*)sent, n * sizeof(int16_t));
#endif
        size_t written = 0;
        const uint32_t t = millis();
        if (lastWrite && t - lastWrite > _maxOutGapMs) _maxOutGapMs = t - lastWrite;  // loop held up?
        if (nv && lastWrite && t - lastWrite > _replyOutGap) _replyOutGap = t - lastWrite;
        i2s_channel_write(_tx, stereo, n * 4, &written, portMAX_DELAY);  // paced by the DMA
        lastWrite = millis();
        if (nv) _lastPlayMs = millis();  // "speaker busy" = the assistant, not the radio
    }
}

void AudioManager::inLoop() {
    constexpr size_t kSlots = 2;  // L/R (T230 ES7210: MIC1 the mic, software echo reference from _echoRefRing)
    uint8_t refSilentBlocks = 4;  // once the ref resampler has flushed with zeros, skip redundant FIR work while idle
    bool wasCapturing = false;
#if defined(AUDIO_ES7210)
    static int32_t* const words = (int32_t*)psramSamples(kInChunkSamples * 4);  // L / R 32-bit words
#else
    static int16_t* const frames = psramSamples(kInChunkSamples * kSlots);  // interleaved slots
    float energyL = 0.0f, energyR = 0.0f;  // slow averages to choose the mic slot
#endif
    static int16_t* const mono = psramSamples(kInChunkSamples);
    static int16_t* const ref = psramSamples(kInChunkSamples);
    static int16_t* const out16 = psramSamples(Downsampler24to16::maxOutput(kInChunkSamples));
    static int16_t* const ref16 = psramSamples(Downsampler24to16::maxOutput(kInChunkSamples));
    // capture ring: mic, ref, mic, ref ...
    static int16_t* const pairs = psramSamples(Downsampler24to16::maxOutput(kInChunkSamples) * 2);

    for (;;) {
        size_t bytesRead = 0;
        const bool cap = _captureOn;
        if (cap && !wasCapturing) {
            _resampler.reset();
            _refResampler.reset();
            refSilentBlocks = 4;
        }
        wasCapturing = cap;
#if defined(AUDIO_ES7210)
        // T230: single-pass integer unpack from 32-bit TDM words -> mono + 4-ch RMS (saves ~10%+ CPU vs float/PSRAM
        // multi-pass on Core 0). Left high half = MIC1, reference = _echoRefRing (24 kHz mono).
        if (i2s_channel_read(_rx, words, kInChunkSamples * 2 * sizeof(int32_t), &bytesRead, portMAX_DELAY) != ESP_OK ||
            bytesRead == 0) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        const size_t n = bytesRead / 8;
        _inBlocks++;
        if (!cap) {
            if (_echoRef && _echoRefRing.available() > 0) _echoRefRing.clear();
            _micLevel = 0.0f;
            if ((_inBlocks % 10) == 0 && n > 0) {  // ~5 Hz telemetry for console "audio" while muted
                uint64_t e0 = 0;
                for (size_t i = 0; i < n; i++) {
                    const int32_t m1 = (int16_t)((uint32_t)words[2 * i] >> 16);
                    e0 += (uint64_t)(m1 * m1);
                }
                _rmsLeft = sqrtf((float)e0 / (float)n) * (1.0f / 32768.0f);
                _rmsRight = 0.0f;
            }
            continue;
        }
        const size_t got = _echoRefRing.read((uint8_t*)ref, n * sizeof(int16_t)) / sizeof(int16_t);
        if (got < n) memset(ref + got, 0, (n - got) * sizeof(int16_t));
        uint64_t e4[4] = {0, 0, 0, 0}, eRef = 0;
        for (size_t i = 0; i < n; i++) {
            const uint32_t l = (uint32_t)words[2 * i], r = (uint32_t)words[2 * i + 1];
            const int32_t m1 = (int16_t)(l >> 16);
            const int32_t m2 = (int16_t)(l & 0xFFFF);
            const int32_t m3 = (int16_t)(r >> 16);
            const int32_t m4 = (int16_t)(r & 0xFFFF);
            const int32_t rf = ref[i];
            mono[i] = (int16_t)m1;
            e4[0] += (uint64_t)(m1 * m1);
            e4[1] += (uint64_t)(m2 * m2);
            e4[2] += (uint64_t)(m3 * m3);
            e4[3] += (uint64_t)(m4 * m4);
            eRef += (uint64_t)(rf * rf);
        }
        constexpr float kInv32768 = 1.0f / 32768.0f;
        const float invN = n ? 1.0f / (float)n : 0.0f;
        for (int k = 0; k < 4; k++) {  // ~0.5 s average of each 16-bit half (console "audio")
            const float v = sqrtf((float)e4[k] * invN) * kInv32768;
            _halfRms[k] = _halfRms[k] * 0.96f + v * 0.04f;
        }
        _rmsLeft = sqrtf((float)e4[0] * invN) * kInv32768;
        _rmsRight = sqrtf((float)eRef * invN) * kInv32768;

        const size_t m = _resampler.process(mono, n, out16);
        if (_echoRef) {
            if (got > 0) {
                refSilentBlocks = 0;
                _refResampler.process(ref, n, ref16);  // same filter, same count: stays aligned with the mic
            } else if (refSilentBlocks < 4) {
                refSilentBlocks++;
                _refResampler.process(ref, n, ref16);
            } else {
                memset(ref16, 0, m * sizeof(int16_t));
            }
        }
#else
        if (i2s_channel_read(_rx, frames, kInChunkSamples * kSlots * sizeof(int16_t), &bytesRead, portMAX_DELAY) != ESP_OK ||
            bytesRead == 0) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        const size_t n = bytesRead / (2 * kSlots);
        _inBlocks++;
        if (!cap) {
            // Mic muted / capture disabled: skip heavy 24->16 kHz FIR resampling (~18-20% Core 0 saved!)
#if defined(AUDIO_ES7243E)
            if (_echoRef && _echoRefRing.available() > 0) _echoRefRing.clear();
#endif
            _micLevel = 0.0f;
            if ((_inBlocks % 10) == 0 && n > 0) {  // ~5 Hz telemetry for console "audio"
                uint64_t sl = 0, sr = 0;
                for (size_t i = 0; i < n; i++) {
                    const int32_t l = frames[kSlots * i];
                    const int32_t r = frames[kSlots * i + 1];
                    sl += (uint64_t)(l * l);
                    sr += (uint64_t)(r * r);
                }
                _rmsLeft = sqrtf((float)sl / (float)n) * (1.0f / 32768.0f);
                _rmsRight = sqrtf((float)sr / (float)n) * (1.0f / 32768.0f);
            }
            continue;
        }
        uint64_t sl = 0, sr = 0;
        for (size_t i = 0; i < n; i++) {
            const int32_t l = frames[kSlots * i];
            const int32_t r = frames[kSlots * i + 1];
            sl += (uint64_t)(l * l);
            sr += (uint64_t)(r * r);
        }
        _rmsLeft = n ? sqrtf((float)sl / (float)n) * (1.0f / 32768.0f) : 0.0f;
        _rmsRight = n ? sqrtf((float)sr / (float)n) * (1.0f / 32768.0f) : 0.0f;
        // Choose the mic slot only while the speaker is quiet: if the other slot carries the DAC
        // loopback, playback would win the comparison and the first ~0.7 s the user says after
        // each reply would be read from the wrong slot.
#if defined(AUDIO_ES7243E)
        constexpr bool kSlotIsRef = false;  // T233: the reference is not in a slot - both slots are microphone inputs
#else
        const bool kSlotIsRef = _echoRef;
#endif
        if (!kSlotIsRef && msSincePlayback() > 1500 && !_radioOn) {  // the radio would win the comparison too
            energyL = energyL * 0.95f + _rmsLeft * 0.05f;
            energyR = energyR * 0.95f + _rmsRight * 0.05f;
            _micRight = energyR > energyL * 1.5f;
        }
        const size_t off = _micRight ? 1 : 0;
        for (size_t i = 0; i < n; i++) mono[i] = frames[kSlots * i + off];

        const size_t m = _resampler.process(mono, n, out16);
        if (_echoRef) {
#if defined(AUDIO_ES7243E)
            // T233: what the speaker was sent (24 kHz mono), sample for sample next to the mic
            const size_t got = _echoRefRing.read((uint8_t*)ref, n * sizeof(int16_t)) / sizeof(int16_t);
            if (got < n) memset(ref + got, 0, (n - got) * sizeof(int16_t));
            const bool spkActive = got > 0;
#else
            const bool spkActive = _playing || _radioOn || msSincePlayback() <= 120 || sr > 0;
            if (spkActive || refSilentBlocks < 4) {
                for (size_t i = 0; i < n; i++) ref[i] = frames[kSlots * i + 1];
            }
#endif
            if (spkActive) {
                refSilentBlocks = 0;
                _refResampler.process(ref, n, ref16);  // same filter, same count: stays aligned with the mic
            } else if (refSilentBlocks < 4) {
                refSilentBlocks++;
                _refResampler.process(ref, n, ref16);
            } else {
                memset(ref16, 0, m * sizeof(int16_t));
            }
        }
#endif
        _micLevel = rms(out16, m);
        // whole pairs only: a partial write would shift every later mic/ref pair
        if (_captureOn && _capture.freeSpace() >= m * 4) {
            for (size_t i = 0; i < m; i++) {
                pairs[2 * i] = out16[i];
                pairs[2 * i + 1] = _echoRef ? ref16[i] : 0;
            }
            _capture.write((const uint8_t*)pairs, m * 4);
        }
    }
}
#endif  // !AUDIO_SIMPLEX

size_t AudioManager::readCapture(int16_t* mic, size_t n, float& refRms, int16_t* refOut) {
    constexpr size_t kMax = AUDIO_UPLOAD_RATE * AUDIO_MIC_CHUNK_MS / 1000;  // one agent chunk (640): internal RAM is scarce
    static int16_t* const pairs = psramSamples(2 * kMax);
    if (n > kMax) n = kMax;
    const size_t got = _capture.read((uint8_t*)pairs, n * 4) / 4;
    float acc = 0.0f;
    for (size_t i = 0; i < got; i++) {
        mic[i] = pairs[2 * i];
        if (refOut) refOut[i] = pairs[2 * i + 1];
        const float r = pairs[2 * i + 1] / 32768.0f;
        acc += r * r;
    }
    refRms = got ? sqrtf(acc / (float)got) : 0.0f;
    return got;
}

size_t AudioManager::writePlayback(const uint8_t* pcm, size_t bytes) {
    const size_t n = _playback.write(pcm, bytes);
    if (n < bytes) _droppedBytes += bytes - n;
    return n;
}

void AudioManager::voiceGate(size_t avail) {
    const bool live = _livePlay;
    if (live && _hold && _playing) {  // T238: the user talks - the interpreter's stream pauses (not a gap)
        _playing = false;
        return;
    }
    if (live && _playing && _livePrebufMs > AUDIO_LIVE_PREBUFFER_MS && millis() - _liveCleanAt > 20000) {
        _livePrebufMs = _livePrebufMs - 50 < AUDIO_LIVE_PREBUFFER_MS ? AUDIO_LIVE_PREBUFFER_MS : _livePrebufMs - 50;
        _liveCleanAt = millis();
    }
    const size_t prebufferBytes = (size_t)AUDIO_I2S_RATE * 2 * (live ? _livePrebufMs : _prebufMs) / 1000;
    if (!_playing && avail == 0 && _flush) {
        // the end-of-turn flag came after the last sample had already played: clear it, or the
        // next reply would start with no buffer at all and stutter
        _starved = false;
        endVoiceTurn();
    }
    // T223: a tail below the jitter buffer with no end-of-turn flag (a session switched mid-reply: the
    // interpreter's last words after it was left) sat there for good - "speaking", the mic shut (half duplex),
    // nothing sent until the server closed the session for inactivity. Nothing more came for it: play it out.
    // T238: the interpreter's phrases end like that all the time - 0.4 s
    if (!_playing && avail > 0 && avail < prebufferBytes && !_flush && millis() - _voiceWriteAt > (live ? 400u : 1500u)) {
        _flush = true;
    }
    if (!_playing && !_hold && (avail >= prebufferBytes || (avail > 0 && _flush))) {
        _playing = true;
        // more speech soon after running dry mid-reply = a real gap: buffer more from now on
        // (seconds later it was a new reply after one that ended without the flag)
        if (_starved && millis() - _starvedAt < 3000) {
            _underruns = _underruns + 1;
            _lastGapMs = millis() - _starvedAt;
            _replyGaps = _replyGaps + 1;
            if (_lastGapMs > _replyLongestGap) _replyLongestGap = _lastGapMs;
            _gapThisTurn = true;
            if (live) {
                // T238: its stream (silence included) ran dry = the network stalled - a phone hotspot gave 205 gaps of
                // ~440 ms (empty, then refilled to 0.45 s) in one user test: the voice came out word by word
                const uint32_t grown = _livePrebufMs + 250;
                _livePrebufMs = grown > AUDIO_LIVE_PREBUFFER_MAX_MS ? AUDIO_LIVE_PREBUFFER_MAX_MS : grown;
                _liveCleanAt = millis();
            } else if (_prebufMs < AUDIO_PREBUFFER_MAX_MS) {
                _prebufMs = _prebufMs * 2 > AUDIO_PREBUFFER_MAX_MS ? AUDIO_PREBUFFER_MAX_MS : _prebufMs * 2;
            }
        }
        _starved = false;
    }
    if (_playing && avail == 0) {  // turn finished (or network underrun)
        _playing = false;
        if (_flush) {
            endVoiceTurn();
        } else {
            _starved = true;  // a gap - unless the end-of-turn flag follows (then it was the end)
            _starvedAt = millis();
        }
    }
}

void AudioManager::endVoiceTurn() {
    _flush = false;
    _gapThisTurn = false;
}

void AudioManager::tunePrebuffer(uint32_t neededMs, bool hadGap) {
    uint32_t want = neededMs < AUDIO_PREBUFFER_MS ? AUDIO_PREBUFFER_MS : neededMs;
    if (want > AUDIO_PREBUFFER_MAX_MS) want = AUDIO_PREBUFFER_MAX_MS;
    if (want > _prebufMs) {
        _prebufMs = want;  // slow link: start the next reply further ahead
    } else if (!hadGap) {
        const uint32_t eased = _prebufMs * 4 / 5;  // fast enough again: give the latency back
        _prebufMs = eased > want ? eased : want;
    }
}

void AudioManager::clearPlayback() {
    _playback.clear();
    _flush = false;
    _starved = false;  // interrupted on purpose: not a gap
#if defined(AUDIO_SIMPLEX) || defined(AUDIO_SOFT_ECHO_REF)
    // Drop queued software echo-reference samples when the reply is cut short (DMA still drains <= 80 ms)
    if (!_radioOn) _echoRefRing.clear();
#endif
    // what is already in the TX DMA buffers (<= 80 ms) still plays out: the channel driver cannot zero them
    // in place, and stopping the TX channel would also stop the clocks the mic (RX) and the ES8311 run on
}

void AudioManager::setPa(bool on) {
    if (on == _paOn) return;
    _paOn = on;
#if PA_ENABLE >= 0
    digitalWrite(PA_ENABLE, on ? PA_ACTIVE_LEVEL : (PA_ACTIVE_LEVEL == LOW ? HIGH : LOW));
#endif
    if (_paHook) _paHook(on);
}

void AudioManager::sleep() {
    clearPlayback();
    clearRadio();
    setCaptureEnabled(false);
    setPa(false);
#if PA_ENABLE >= 0
    digitalWrite(PA_ENABLE, PA_ACTIVE_LEVEL == LOW ? HIGH : LOW);
#endif
#if !defined(AUDIO_SIMPLEX)
    _codec.sleep();
#endif
#if defined(AUDIO_ES7210)
    _adc.sleep();
#endif
#if defined(AUDIO_ES7243E)
    _mic.sleep();
#endif
}

void AudioManager::setCaptureEnabled(bool on) {
    if (on == _captureOn) return;
    if (!on) _capture.clear();
    _captureOn = on;
}

#if defined(AUDIO_SOFT_VOLUME)
// T246: the codec at its full level, the voice and the radio each a gain in the mix on the same taper
static float softVolumeGain(int v) { return v <= 0 ? 0.0f : (v >= 100 ? 1.0f : powf(v / 100.0f, AUDIO_SOFT_VOLUME_TAPER)); }

bool AudioManager::setVolume(int volume) {
    _volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
    _voiceGain = softVolumeGain(_volume);
    return _codec.setVolumeDb(AUDIO_SOFT_VOLUME_FULL_DB);
}

void AudioManager::setRadioVolume(int volume) {
    _radioVolumeSetting = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
    _radioVolume = softVolumeGain(_radioVolumeSetting);  // its own level: no longer capped at the voice's
}
#elif !defined(AUDIO_SIMPLEX)
bool AudioManager::setVolume(int volume) {
    _volume = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
    const bool ok = _codec.setVolume(_volume);
    setRadioVolume(_radioVolumeSetting);  // the radio's gain is relative to the codec volume
    return ok;
}

void AudioManager::setRadioVolume(int volume) {
    _radioVolumeSetting = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
    const float db = ES8311::volumeDb(_radioVolumeSetting) - ES8311::volumeDb(_volume);
    _radioVolume = _radioVolumeSetting == 0 ? 0.0f : (db >= 0.0f ? 1.0f : powf(10.0f, db / 20.0f));
}
#endif  // AUDIO_SOFT_VOLUME / !AUDIO_SIMPLEX

void AudioManager::playTone(uint16_t freqHz, uint16_t ms, int16_t amplitude) {
    const size_t samples = (size_t)AUDIO_I2S_RATE * ms / 1000;
    int16_t block[240];
    size_t done = 0;
    while (done < samples) {
        const size_t n = (samples - done) < 240 ? (samples - done) : 240;
        for (size_t i = 0; i < n; i++) {
            const size_t k = done + i;
            // 5 ms fade in/out to avoid clicks
            const size_t fade = AUDIO_I2S_RATE / 200;
            float env = 1.0f;
            if (k < fade) env = (float)k / fade;
            else if (samples - k < fade) env = (float)(samples - k) / fade;
            block[i] = (int16_t)(amplitude * env * sinf(2.0f * (float)M_PI * freqHz * k / AUDIO_I2S_RATE));
        }
        writePlayback((const uint8_t*)block, n * 2);
        done += n;
    }
    flushPlayback();
}
