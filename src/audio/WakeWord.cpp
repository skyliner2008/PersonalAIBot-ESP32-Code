/**
 * @file WakeWord.cpp
 * @brief ESP-SR AFE ("MR": AEC) + WakeNet - see WakeWord.h
 */

#include "WakeWord.h"

#include <esp_heap_caps.h>
#include <math.h>
#include <string.h>

#include "../system/PsramTask.h"
#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "model_path.h"

namespace {
constexpr size_t kMinInternalLeft = 50 * 1024;  // after the AFE is created (boot, before Wi-Fi / TLS)
constexpr uint32_t kRefractoryMs = 2000;          // detections closer than this are the same call
// AFE + feed + fetch tasks share core 1 with the agent (priority 4): at 5 they starved it for a steady
// 1.34 s on every wake (the AFE working through its ring at once) - the agent loop must come first
constexpr UBaseType_t kTaskPriority = 3;
// the fetch task wakes this often without audio, so select() never waits long for its lock
constexpr TickType_t kFetchWait = pdMS_TO_TICKS(100);
// T146 sound log: louder than the quiet room (-55 to -60 dBFS at micgain 5), ended by 1.2 s of quiet
constexpr float kSoundDb = -48.0f;
constexpr uint32_t kSoundEndMs = 1200;
constexpr uint32_t kSoundMinMs = 150;
constexpr int kClipSample = 32000;  // |sample| this high = the ADC is at full scale
constexpr uint32_t kRate = 16000;
const esp_afe_sr_iface_t* iface(const void* p) { return static_cast<const esp_afe_sr_iface_t*>(p); }
srmodel_list_t* modelList(void* p) { return static_cast<srmodel_list_t*>(p); }
}  // namespace

bool WakeWord::has(const char* model) const {
    srmodel_list_t* models = modelList(_models);
    if (!models || !model) return false;
    for (int i = 0; i < models->num; i++) {
        if (models->model_name[i] && !strcmp(models->model_name[i], model)) return true;
    }
    return false;
}

esp_afe_sr_data_t* WakeWord::createAfe(const char* model) {
    srmodel_list_t* models = modelList(_models);
    // ownAec: the agent feeds the mic after its own echo removal (util/EchoCanceller.h: relearns the moment a
    // stream starts, 20-30 dB) - the AFE's AEC needed about a minute of radio before "Hi ESP" got through (T064).
    // Otherwise "MR": raw mic + DAC loopback, the AFE removes the speaker itself.
    const bool ownAec = _channels == 1;
    afe_config_t* cfg = afe_config_init(ownAec ? "M" : "MR", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (!cfg) return nullptr;
    cfg->wakenet_init = true;
    cfg->wakenet_model_name = const_cast<char*>(model);
    cfg->wakenet_model_name_2 = nullptr;  // one word at a time (T145): a second one cost ~15 KB of internal RAM
    cfg->aec_init = !ownAec;  // the speaker (radio, the assistant) out of the mic before WakeNet
    cfg->se_init = false;    // one mic: no beamforming
    cfg->ns_init = false;    // WakeNet is trained on unprocessed speech; NS costs CPU
    cfg->vad_init = false;   // the agent keeps its own VAD (wake only, phase 2a)
    cfg->agc_init = false;
    cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;  // internal RAM is the scarce resource (wiki 14)
    cfg->afe_perferred_core = 1;  // asleep, core 1 is nearly idle; core 0 has the radio decoder + audio + Wi-Fi
    cfg->afe_perferred_priority = kTaskPriority;  // below the agent (4) on core 1, see kTaskPriority
    cfg = afe_config_check(cfg);
    const esp_afe_sr_iface_t* h = esp_afe_handle_from_config(cfg);
    esp_afe_sr_data_t* afe = h ? h->create_from_config(cfg) : nullptr;
    afe_config_free(cfg);
    if (afe) _iface = h;
    return afe;
}

bool WakeWord::begin(const char* prefer, bool ownAec) {
    if (_afe) return true;  // one AFE only: a second one took another ~30 KB of internal RAM (Wi-Fi then failed)
    srmodel_list_t* models = esp_srmodel_init("model");
    if (!models || models->num <= 0) {
        Serial.println("[Wake] No model partition - wake word off (loudness wakes it, as before)");
        return false;
    }
    _models = models;
    // the chosen word (Settings::wakeWord), else any WakeNet in the partition
    const char* name = has(prefer) ? prefer : esp_srmodel_filter(models, ESP_WN_PREFIX, nullptr);
    if (!name) {
        Serial.println("[Wake] The model partition has no WakeNet - wake word off");
        return false;
    }
    if (prefer && strcmp(name, prefer)) Serial.printf("[Wake] %s is not in the model partition - using %s\n", prefer, name);
    const size_t internal0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    _channels = ownAec ? 1 : 2;
    esp_afe_sr_data_t* afe = createAfe(name);
    if (!afe) {
        Serial.println("[Wake] AFE could not start (memory?) - wake word off");
        return false;
    }
    const esp_afe_sr_iface_t* h = iface(_iface);
    // Wi-Fi + 2-3 TLS links need ~30-40 KB of internal RAM at peak: never trade that for the wake word
    // (a duplicated AFE once left 7 KB - no Wi-Fi, blank screen)
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < kMinInternalLeft) {
        Serial.printf("[Wake] only %u KB internal RAM left with the AFE - wake word off\n",
                      (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
        h->destroy(afe);
        return false;
    }
    _chunk = h->get_feed_chunksize(afe);
    const int ch = h->get_feed_channel_num(afe);
    const size_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    _frame = (int16_t*)heap_caps_malloc((size_t)_chunk * 2 * sizeof(int16_t), caps);
    _inter = (int16_t*)heap_caps_malloc(kMaxIn * 2 * sizeof(int16_t), caps);
    uint8_t* qmem = (uint8_t*)heap_caps_malloc(kQueueBytes + 1, caps);
    if (qmem && _frame) {
        _queue = xStreamBufferCreateStatic(kQueueBytes, (size_t)_chunk * _channels * sizeof(int16_t), qmem, &_queueCtl);
    }
    _feedLock = xSemaphoreCreateMutex();
    _fetchLock = xSemaphoreCreateMutex();
    if (ch != _channels || !_frame || !_inter || !_queue || !_feedLock || !_fetchLock) {
        Serial.printf("[Wake] AFE feed: %d channels / no buffers - wake word off\n", ch);
        h->destroy(afe);
        return false;
    }
    strncpy(_model, name, sizeof(_model) - 1);
    _afe = afe;
    // both tasks only block (in the AFE / the queue) and never touch the flash: PSRAM stacks
    if (!startPsramTask(feedEntry, "wakefeed", 4096, this, kTaskPriority, nullptr, 1) ||
        !startPsramTask(fetchEntry, "wakeword", 6144, this, kTaskPriority, nullptr, 1)) {
        Serial.println("[Wake] no task");  // (a started task would use a freed AFE: never seen, keep it simple)
        _afe = nullptr;
        return false;
    }
    Serial.printf("[Wake] %s ready: AFE \"%s\" (%s), %d samples/frame, internal RAM %u KB\n", _model,
                  ownAec ? "M" : "MR", ownAec ? "WakeNet after our echo removal" : "AEC + WakeNet", _chunk,
                  (unsigned)((internal0 - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)) / 1024));
    h->print_pipeline(afe);
    return true;
}

bool WakeWord::select(const char* model) {
    if (!_afe || !model || !strcmp(model, _model)) return _afe && model && !strcmp(model, _model);
    if (!has(model)) {
        Serial.printf("[Wake] %s is not in the model partition (a board updated over the air keeps its old pack)\n", model);
        return false;
    }
    // both tasks out of the AFE: the feed task first (its feed() can wait for the fetch task to make room)
    xSemaphoreTake(_feedLock, portMAX_DELAY);
    xSemaphoreTake(_fetchLock, portMAX_DELAY);
    const uint32_t t0 = millis();
    const size_t internal0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    iface(_iface)->destroy(_afe);  // first: the same-size AFE goes back into the space this one leaves
    _afe = nullptr;
    esp_afe_sr_data_t* afe = createAfe(model);
    bool ok = afe && iface(_iface)->get_feed_chunksize(afe) == _chunk;
    if (afe && !ok) iface(_iface)->destroy(afe);
    if (!ok) {
        Serial.printf("[Wake] %s could not start - back to %s\n", model, _model);
        afe = createAfe(_model);  // the old word, if the memory is still there
    } else {
        strncpy(_model, model, sizeof(_model) - 1);
    }
    if (afe) {
        _afe = afe;
        if (_threshold > 0.0f) iface(_iface)->set_wakenet_threshold(_afe, 1, _threshold);  // the user's sensitivity
        Serial.printf("[Wake] now listening for %s (%u ms, internal RAM %d KB)\n", _model, (unsigned)(millis() - t0),
                      (int)((int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) - (int)internal0) / 1024);
    } else {
        Serial.println("[Wake] no AFE - wake word off until the next boot (loudness / a tap wakes it)");
    }
    _flush = true;  // nothing heard by the old word counts
    _detected = false;
    xSemaphoreGive(_fetchLock);
    xSemaphoreGive(_feedLock);
    return ok;
}

void WakeWord::trackSound(const int16_t* mic, size_t n) {
    int peak = 0;
    uint32_t clip = 0;
    float acc = 0.0f;
    for (size_t i = 0; i < n; i++) {
        const int a = mic[i] < 0 ? -(int)mic[i] : mic[i];
        if (a > peak) peak = a;
        if (a >= kClipSample) clip++;
        acc += (float)mic[i] * mic[i];
    }
    _recentPeak[_recentPos] = (int16_t)(peak > 32767 ? 32767 : peak);
    _recentClip[_recentPos] = (uint16_t)(clip > 65535 ? 65535 : clip);
    _recentPos = (_recentPos + 1) % kRecent;
    const float db = 20.0f * log10f(sqrtf(acc / (n ? n : 1)) / 32768.0f + 1e-9f);
    const uint32_t ms = (uint32_t)(n * 1000 / kRate);
    if (db > kSoundDb) {
        if (!_soundOn) {
            _soundOn = true;
            _soundHeard = false;
            _soundMs = _soundClip = 0;
            _soundPeak = 0;
        }
        _soundMs += ms;
        _quietMs = 0;
        if (peak > _soundPeak) _soundPeak = peak;
        _soundClip += clip;
        return;
    }
    if (!_soundOn || (_quietMs += ms) < kSoundEndMs) return;
    _soundOn = false;
    if (_soundHeard || _soundMs < kSoundMinMs) return;  // a detection logged it already / a click
    Serial.printf("[Wake] ได้ยินเสียง %lu ms (ดังสุด %.0f dBFS%s) - ไม่ใช่คำปลุก %s\n", (unsigned long)_soundMs,
                  20.0f * log10f(_soundPeak / 32768.0f + 1e-9f),
                  _soundClip ? (String(", เสียงแตก ") + _soundClip + " sample").c_str() : "", _model);
}

void WakeWord::feed(const int16_t* mic, const int16_t* ref, size_t n) {
    if (!_afe) return;
    if (n > kMaxIn) n = kMaxIn;
    if (_soundLog) trackSound(mic, n);
    if (_channels == 1) {
        memcpy(_inter, mic, n * sizeof(int16_t));
    } else {
        for (size_t i = 0; i < n; i++) {
            _inter[2 * i] = mic[i];
            _inter[2 * i + 1] = ref ? ref[i] : 0;
        }
    }
    const size_t bytes = n * _channels * sizeof(int16_t);
    // all or nothing (a partial write would shift mic/reference pairs); one writer, so the check holds
    if (xStreamBufferSpacesAvailable(_queue) < bytes) {
        _dropped = _dropped + n;
        return;
    }
    xStreamBufferSend(_queue, _inter, bytes, 0);
}

void WakeWord::reset() {
    if (!_afe) return;
    _soundOn = false;  // a sound cut off by waking up is not "missed"
    memset(_recentPeak, 0, sizeof(_recentPeak));
    memset(_recentClip, 0, sizeof(_recentClip));
    _flush = true;  // the feed task empties the queue and the AFE (a stream buffer cannot be reset while read)
    _detected = false;
}

float WakeWord::takePeakDb() {
    const float p = _peakVolume;
    _peakVolume = -100.0f;
    return p;
}

bool WakeWord::setThreshold(float t) {
    if (!_afe || t < 0.4f || t > 0.9999f) return false;
    // the fetch task applies it between two fetches: taking its lock from here hung the console for good - the
    // fetch task (priority 3) holds it while it waits for audio and takes it back the moment it lets go, so the
    // loop task (priority 1) never got it (T145)
    _threshold = t;
    _thresholdDirty = true;
    return true;
}

bool WakeWord::takeDetection() {
    if (!_detected) return false;
    _detected = false;
    __sync_synchronize();  // lastWord() / lastDetectDb() are read after this
    return true;
}

void WakeWord::feedEntry(void* self) { static_cast<WakeWord*>(self)->feedLoop(); }
void WakeWord::fetchEntry(void* self) { static_cast<WakeWord*>(self)->fetchLoop(); }

void WakeWord::feedLoop() {
    const size_t frameBytes = (size_t)_chunk * _channels * sizeof(int16_t);
    size_t got = 0;
    for (;;) {
        got += xStreamBufferReceive(_queue, (uint8_t*)_frame + got, frameBytes - got, pdMS_TO_TICKS(200));
        if (_flush) {
            _flush = false;
            uint8_t sink[256];
            while (xStreamBufferReceive(_queue, sink, sizeof(sink), 0) > 0) {
            }
            got = 0;
            xSemaphoreTake(_feedLock, portMAX_DELAY);
            if (_afe) iface(_iface)->reset_buffer(_afe);
            xSemaphoreGive(_feedLock);
            continue;
        }
        if (got < frameBytes) continue;
        got = 0;
        xSemaphoreTake(_feedLock, portMAX_DELAY);
        if (_afe) iface(_iface)->feed(_afe, _frame);  // may block while the AFE catches up - only this task waits
        xSemaphoreGive(_feedLock);
    }
}

void WakeWord::fetchLoop() {
    for (;;) {
        xSemaphoreTake(_fetchLock, portMAX_DELAY);
        if (_thresholdDirty && _afe) {
            _thresholdDirty = false;
            iface(_iface)->set_wakenet_threshold(_afe, 1, _threshold);
        }
        afe_fetch_result_t* r = _afe ? iface(_iface)->fetch_with_delay(_afe, kFetchWait) : nullptr;
        // copy what is needed before select() may free the AFE that owns the result
        const bool ok = r && r->ret_value != ESP_FAIL;
        const float volume = ok ? r->data_volume : 0.0f;
        const bool heard = ok && r->wakeup_state == WAKENET_DETECTED;
        const int index = ok ? r->wake_word_index : 0;
        xSemaphoreGive(_fetchLock);
        // a moment without the lock: it would be taken back at once, and select() (the agent, above this task)
        // only gets it on the release - this keeps that from depending on priorities
        vTaskDelay(1);
        if (!ok) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        _lastVolume = volume;
        if (volume > _peakVolume) _peakVolume = volume;
        if (heard) {
            // one call = one wake: at 0.5 the same "Hi ESP" fired up to 4 times (neighbouring frames + the
            // 0.5 s still queued) - ignore 2 s after a detection and drop what is queued
            const uint32_t now = millis();
            if (_detections && now - _lastDetect < kRefractoryMs) continue;
            _lastDetect = now;
            _flush = true;
            _detections = _detections + 1;
            strncpy(_lastWord, _model, sizeof(_lastWord) - 1);
            _lastDetectDb = volume;
            // the flag last: the agent (higher priority, same core) may run right after it and judges a
            // barge-in by the word and its level - set first, it could read the previous detection's (T069)
            __sync_synchronize();
            _detected = true;
            _soundHeard = true;  // the sound log skips this one
            int peak = 0;
            unsigned long clip = 0;
            for (size_t i = 0; i < kRecent; i++) {  // written by the agent task: a rough, harmless read
                if (_recentPeak[i] > peak) peak = _recentPeak[i];
                clip += _recentClip[i];
            }
            Serial.printf("[Wake] heard \"%s\" (word %d, %.0f dBFS; ดังสุด %.0f dBFS, เสียงแตก %lu sample)\n", _lastWord,
                          index, volume, 20.0f * log10f(peak / 32768.0f + 1e-9f), clip);
        }
    }
}
