/**
 * @file WakeWord.h
 * @brief Offline wake word with ESP-SR: AFE (AEC on the DAC loopback) + WakeNet (wiki 14, phase 2)
 * @see wiki/14-AEC-WakeWord-Plan.md
 *
 * Input "MR": the mic and the ES8311 DAC loopback (reg 0x44 = 0x50), sample-aligned, 16 kHz - exactly the
 * pairs AudioManager already captures. The AFE removes the speaker (radio, the assistant's voice) and
 * WakeNet listens for one word (audio/WakeWordCatalog.h; the first WakeNet found if that one is missing).
 *
 * Threads: feed() (agent task, asleep only) never blocks - it queues into a PSRAM stream buffer and drops
 * audio when the AFE falls behind. A `wakefeed` task hands frames to the AFE (whose feed() blocks when its
 * ring is full: in the agent task that held the agent loop 1.3 s), a `wakeword` task blocks in fetch().
 * select() swaps the word while running (T145): each task holds its own lock around every AFE call, so
 * select() takes both, rebuilds the AFE with the other model and lets them go on.
 * Needs the "model" partition (partitions_sr.csv + srmodels.bin): without it begin() returns false and
 * the assistant wakes on loudness as before.
 */

#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>

struct esp_afe_sr_data_t;  // esp-sr (opaque)

class WakeWord {
public:
    /** Load the models and start the AFE. False = no model partition / no WakeNet / out of memory. */
    // model: WakeNet model name ("wn9_hiesp"; the first one in the partition if missing). ownAec: feed() gets
    // the mic after the agent's echo removal (input "M"); false: raw mic + reference ("MR", the AFE's own AEC)
    bool begin(const char* model, bool ownAec = true);
    /** Listen for another word from now on (no reboot). False = not in the partition / no memory (the old word
     *  is kept when it can be). */
    bool select(const char* model);
    /** The model partition has this WakeNet (works before begin() succeeded too: false then). */
    bool has(const char* model) const;
    /** The model that made the last detection ("wn9_hiesp", "wn9_jarvis_tts"). */
    const char* lastWord() const { return _lastWord; }
    /** Level of the frame that made the last detection, dBFS. */
    float lastDetectDb() const { return _lastDetectDb; }
    /** feed() expects the echo already removed (ref ignored). */
    bool ownAec() const { return _channels == 1; }
    bool ready() const { return _afe != nullptr; }
    /** Name of the wake word model in use ("wn9_jarvis_tts", "wn9_hiesp", ...). */
    const char* model() const { return _model; }

    /** n mic samples + the n reference samples played meanwhile (16 kHz). Never blocks. */
    void feed(const int16_t* mic, const int16_t* ref, size_t n);
    /** Log every loud sound that was not the word (asleep: not the AI's own echo during a barge-in watch). */
    void logSounds(bool on) {
        if (!on) _soundOn = false;
        _soundLog = on;
    }
    /** Drop what is queued (call when it starts listening again, so old audio cannot trigger). */
    void reset();
    /** True once per detection. */
    bool takeDetection();

    // diagnostics
    uint32_t detections() const { return _detections; }
    float lastVolumeDb() const { return _lastVolume; }
    /** Samples dropped because the AFE could not keep up (should stay 0). */
    uint32_t dropped() const { return _dropped; }
    /** Loudest frame WakeNet got since the last call, dBFS (speech near the board: about -35 to -20). */
    float takePeakDb();
    /** WakeNet detection threshold 0.4-0.9999 (model default ~0.63; lower = wakes more easily). */
    bool setThreshold(float t);
    float threshold() const { return _threshold; }

private:
    static void fetchEntry(void* self);
    static void feedEntry(void* self);
    void fetchLoop();
    void feedLoop();
    /** A new AFE listening for `model`, or nullptr. */
    esp_afe_sr_data_t* createAfe(const char* model);

    static constexpr size_t kMaxIn = 1024;          // samples per feed() call (the agent sends 640)
    static constexpr size_t kQueueBytes = 32 * 1024;  // 0.5 s of mic + reference

    esp_afe_sr_data_t* _afe = nullptr;
    const void* _iface = nullptr;   // const esp_afe_sr_iface_t* (an anonymous struct: no forward declaration)
    void* _models = nullptr;        // srmodel_list_t* of the model partition (kept for select())
    SemaphoreHandle_t _feedLock = nullptr;   // held by the feed task around AFE feed / reset
    SemaphoreHandle_t _fetchLock = nullptr;  // held by the fetch task around AFE fetch
    char _model[24] = "";          // WakeNet model in use
    char _lastWord[24] = "";       // written by the fetch task, read after takeDetection()
    float _lastDetectDb = -100.0f;
    int16_t* _frame = nullptr;     // interleaved M,R x _chunk (feed task)
    int16_t* _inter = nullptr;     // interleaved M,R x kMaxIn (agent task)
    int _chunk = 0;                // samples per channel per AFE feed
    int _channels = 2;             // 1 = "M" (our echo removal), 2 = "MR"
    StreamBufferHandle_t _queue = nullptr;
    StaticStreamBuffer_t _queueCtl{};
    volatile bool _flush = false;
    volatile bool _detected = false;
    volatile uint32_t _detections = 0;
    uint32_t _lastDetect = 0;  // fetch task only
    volatile uint32_t _dropped = 0;
    volatile float _lastVolume = 0.0f;
    volatile float _peakVolume = -100.0f;
    // T146: every loud sound gets a log line - the word heard or not, how loud, how many samples clipped -
    // so a test at different distances shows why a call was missed (feed() side, the agent task)
    void trackSound(const int16_t* mic, size_t n);
    bool _soundLog = false, _soundOn = false;
    uint32_t _soundMs = 0, _quietMs = 0, _soundClip = 0;
    int _soundPeak = 0;
    // the last ~2.5 s per chunk (peak, clipped samples): what the detection line reports
    static constexpr size_t kRecent = 64;
    int16_t _recentPeak[kRecent] = {};
    uint16_t _recentClip[kRecent] = {};
    size_t _recentPos = 0;
    volatile bool _soundHeard = false;  // set by the fetch task on a detection
    float _threshold = 0.0f;  // 0 = the model's own
    volatile bool _thresholdDirty = false;  // setThreshold() -> applied by the fetch task
};
