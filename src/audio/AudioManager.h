/**
 * @file AudioManager.h
 * @brief Full-duplex audio: ES8311 codec + I2S @24 kHz + PSRAM ring buffers
 * @see wiki/04-System-Architecture.md
 *
 *   Speaker:  Gemini PCM 24 kHz -> playback ring (1 MB PSRAM) -> audioOutTask -> I2S TX
 *   Mic:      I2S RX 24 kHz -> audioInTask -> resample 16 kHz -> capture ring -> agent
 *             (left slot = mic, right slot = DAC loopback when AUDIO_ECHO_REF: stored as pairs)
 *
 * The I2S bus runs at 24 kHz in both directions because the ES8311 ADC and
 * DAC share one LRCK. Mic audio is converted to 16 kHz for Gemini.
 * FM8002E amplifier enable (GPIO 1) is ACTIVE LOW.
 */

#pragma once

#include <Arduino.h>
#include <driver/i2s_std.h>  // the channel driver (IDF 5+); the legacy driver/i2s.h goes away in IDF 6
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "../app/AppConfig.h"
#include "../system/I2cBus.h"
#include "ES8311.h"
#include "Resampler.h"

#if defined(BOARD_WS154) || defined(BOARD_ZHENGCHEN) || defined(BOARD_CHDBOX)
// T230: the ES8311 plays, an ES7210 records (T259 / T260: the two xiaozhi camera boards the same way, MIC1) (MIC1 = the mic). The board has no speaker loopback into the ES7210
// (MIC3 stays silent while the speaker plays, measured): the echo reference is what the speaker was sent, as on
// the codec-less boards
#include "ES7210.h"
#define AUDIO_ES7210 1
#endif

#if defined(BOARD_WATCHER)
// T233: the ES8311 plays, an ES7243E records (16-bit stereo, the mic on the right slot as xiaozhi reads it - inLoop
// still picks the louder slot while the speaker is quiet). No loopback: the echo reference is what the speaker was sent
#include "ES7243E.h"
#define AUDIO_ES7243E 1
#endif

#if defined(BOARD_SP154)
// T246 (Spotpear 1.54, the user: "20 % only with an ear on the speaker, 50 % faint at 30 cm, 70-100 % all as loud as
// 70 %"): the codec volume mapped 0-100 % on 0.5 dB steps from -95 to +32 dB (20 % = -70.5 dB, 50 % = -32 dB, 85 %+
// clips digitally), and the radio was capped at the voice's codec volume. Here the codec stays at
// AUDIO_SOFT_VOLUME_FULL_DB and both volumes are gains in the mix on one taper, (p / 100) ^ AUDIO_SOFT_VOLUME_TAPER:
// 20 % = -18 dB, 50 % = -8 dB, 70 % = -4 dB under the full level - the radio no longer stops at the voice's volume.
// The DAC loopback (the echo reference) carries the gains, so echo removal needs no rescaling (echoVolume())
#define AUDIO_SOFT_VOLUME 1
#define AUDIO_SOFT_VOLUME_FULL_DB (-4.0f)  // xiaozhi's board: 100 % ~ 0 dB less 3.6 dB (5 V amp / 3.3 V codec)
#define AUDIO_SOFT_VOLUME_TAPER 1.3f
#endif

#if defined(AUDIO_ES7210) || defined(AUDIO_ES7243E)
#define AUDIO_SOFT_ECHO_REF 1  // the echo reference = a ring of what outLoop() sent, read by inLoop() next to the mic
#endif

#if defined(BOARD_JC3248W535)
// T221: no codec - an I2S amplifier on I2S0 (TX) and an external I2S MEMS mic on I2S1 (RX), the echo reference is
// what the speaker was sent (AudioSimplex.cpp, from the XH-S3E-AI's firmware-s3-mini audio). ES8311 stays a member
// that is never started (console "codec" commands find no bus and do nothing).
#define AUDIO_SIMPLEX 1
#endif

/** Thread-safe byte ring buffer in PSRAM (one producer, one consumer). */
class RingBuffer {
public:
    bool init(size_t capacity);
    size_t write(const uint8_t* data, size_t len);  // returns bytes stored (drops overflow)
    size_t read(uint8_t* data, size_t len);
    size_t available() const { return _count; }
    size_t freeSpace() const { return _capacity - _count; }
    void clear();

private:
    uint8_t* _buf = nullptr;
    size_t _capacity = 0;
    size_t _head = 0;
    size_t _tail = 0;
    volatile size_t _count = 0;
    SemaphoreHandle_t _mutex = nullptr;
};

class AudioManager {
public:
    /** Codec + I2S + buffers. Returns false if the codec or I2S failed. */
    bool begin(I2cBus* bus);

    /** Start the I2S worker tasks (core 0). */
    void startTasks();

    // ---- Playback (24 kHz, 16-bit mono PCM) ----
    size_t writePlayback(const uint8_t* pcm, size_t bytes);
    /** The assistant's voice: more is on its way, so an end-of-turn flag left by a tone (playTone
     *  flushes) no longer holds - else the reply started below the jitter buffer and stuttered. */
    size_t writeVoice(const uint8_t* pcm, size_t bytes) {
        _flush = false;
        _voiceWriteAt = millis();  // T223: a tail nothing more comes for is played out (outLoop)
        return writePlayback(pcm, bytes);
    }
    void clearPlayback();
    /** No more audio for this turn: play the remaining tail even below the prebuffer. */
    void flushPlayback() { _flush = true; }
    /** T238: the interpreter's voice - a fixed AUDIO_LIVE_PREBUFFER_MS jitter buffer (the pauses between its phrases
     *  are not network gaps: the adaptive one grew to 3 s on them, and flushing every chunk instead played each
     *  network hiccup as a cut in the voice), a phrase's tail played after 0.4 s without more.
     *  The stream runs dry only when the network stalls (its silence plays too): +250 ms a gap, up to
     *  AUDIO_LIVE_PREBUFFER_MAX_MS, -50 ms per 20 s without one - kept for the boot (the network stays the same). */
    void setLivePlayback(bool on) { _livePlay = on; }
    uint32_t livePrebufferMs() const { return _livePrebufMs; }
    /** T238: hold the voice that came in (not started yet) while the user is still talking - the interpreter speaks
     *  after them (consecutive interpreting, the mic shut while it speaks). What already plays is not stopped. */
    void setPlaybackHold(bool hold) { _hold = hold; }
    bool isPlaying() const { return _playing || _playback.available() > 0; }
    /** T238: the speaker is sounding the voice now (isPlaying() is also true for a held / buffering voice). */
    bool isSounding() const { return _playing; }
    /** T238: the interpreter's voice in the log - held, the end-of-turn flag, the last writeVoice() */
    bool playbackHeld() const { return _hold; }
    bool flushPending() const { return _flush; }
    uint32_t msSinceVoiceWrite() const { return millis() - _voiceWriteAt; }
    /** T238: since the speaker last sounded a voice - the interpreter's stream plays its silence too. */
    uint32_t msSinceLoud() const { return millis() - _lastLoudMs; }
    size_t playbackFree() const { return _playback.freeSpace(); }
    /** Bytes waiting to be played (T210: written - this = where the speaker is in the reply). */
    size_t playbackBuffered() const { return _playback.available(); }
    uint32_t msSincePlayback() const { return millis() - _lastPlayMs; }
    float playbackLevel() const { return _playLevel; }
    size_t playbackDropped() const { return _droppedBytes; }
    size_t takePlaybackDropped() {
        const size_t d = _droppedBytes;
        _droppedBytes = 0;
        return d;
    }
    /** Mid-reply gaps: the voice ran dry and resumed (network / agent task late). */
    uint32_t voiceUnderruns() const { return _underruns; }
    uint32_t lastGapMs() const { return _lastGapMs; }
    /** Current jitter buffer (grows after a gap, shrinks back after clean replies). */
    uint32_t prebufferMs() const { return _prebufMs; }
    /** Longest pause of the output loop between DMA writes while sounding (> ~60 ms = DMA ran dry). */
    uint32_t maxOutGapMs() const { return _maxOutGapMs; }
    void resetAudioStats() { _maxOutGapMs = 0; }
    /** Per reply (read and reset by the agent when a reply has finished playing). */
    struct ReplyStats {
        uint32_t gaps, longestGapMs, outGapMaxMs, prebufferMs;
    };
    /** After a reply: neededMs = buffer that reply would have needed (from its arrival rate). */
    void tunePrebuffer(uint32_t neededMs, bool hadGap);
    ReplyStats takeReplyStats() {
        ReplyStats r{_replyGaps, _replyLongestGap, _replyOutGap, _prebufMs};
        _replyGaps = 0;
        _replyLongestGap = 0;
        _replyOutGap = 0;
        return r;
    }

    // ---- Internet radio: a second mono 24 kHz source mixed under the assistant's voice ----
    size_t writeRadio(const int16_t* pcm, size_t samples) {
        return _radio.write((const uint8_t*)pcm, samples * 2) / 2;
    }
    size_t radioFree() const { return _radio.freeSpace() / 2; }
    size_t radioBuffered() const { return _radio.available() / 2; }
    void clearRadio() {
        _radio.clear();
        _radioOn = false;
    }
    /** 1.0 = full, ~0.12 = ducked under the assistant; ramps smoothly (~200 ms). */
    void setRadioGain(float g) { _radioTarget = g; }
    bool radioSounding() const { return _radioOn; }
    /** RMS (0-1) of the radio as sent to the speaker, after the duck gain: the echo reference. */
    float radioOutLevel() const { return _radioLevel; }

    // ---- Capture (16 kHz, 16-bit mono PCM + the echo reference of the same samples) ----
    void setCaptureEnabled(bool on);
    bool captureEnabled() const { return _captureOn; }
    /** Mic samples waiting (each stored with its echo-reference sample). */
    size_t captureSamples() const { return _capture.available() / 4; }
    /**
     * Up to n mic samples into `mic`; `refRms` = RMS (0-1) of what the speaker played during exactly
     * those samples (DAC loopback, before the codec volume; 0 without AUDIO_ECHO_REF). Single reader.
     */
    size_t readCapture(int16_t* mic, size_t n, float& refRms, int16_t* refOut = nullptr);
    /** The right slot carries the DAC loopback (ES8311 reg 0x44 = 0x50). */
    bool hasEchoRef() const { return _echoRef; }
    float micLevel() const { return _micLevel; }

    // ---- Diagnostics ----
    float rawLevelLeft() const { return _rmsLeft; }
    float rawLevelRight() const { return _rmsRight; }
    bool micOnRight() const { return _micRight; }
    uint32_t inBlocks() const { return _inBlocks; }

    // ---- Control ----
    /** Codec (speaker) volume 0-100: the assistant's voice and tones play at this level. */
    bool setVolume(int volume);
    int volume() const { return _volume; }
    /** The codec volume the echo reference is taken before - AgentMic rescales what its echo filters learned when it
     *  moves. T246 soft volume: the codec stays put and the reference carries the gains - a constant. */
#if defined(AUDIO_SOFT_VOLUME)
    int echoVolume() const { return 100; }
#else
    int echoVolume() const { return _volume; }
#endif
    /**
     * Radio level 0-100 on the same scale, applied digitally in the mix (0.5 dB a step like the codec,
     * relative to the codec volume, never above it): turning the radio down leaves the voice as it is.
     * The echo reference is taken after the mix, so echo removal follows it by itself.
     */
    void setRadioVolume(int volume);
    int radioVolume() const { return _radioVolumeSetting; }
    bool setMicGain(uint8_t step) {
        _micGain = step > 7 ? 7 : step;
#if defined(AUDIO_SIMPLEX)
        return true;  // a software gain in inLoop()
#elif defined(AUDIO_ES7210)
        return _adc.setMicGainStep(_micGain);
#elif defined(AUDIO_ES7243E)
        return _mic.setMicGainStep(_micGain);
#else
        return _codec.setMicGain(_micGain);
#endif
    }
    /** ES8311 ADC gain step 0-7 (6 dB each): the echo canceller rescales when it changes. */
    int micGain() const { return _micGain; }
#if defined(AUDIO_SIMPLEX)
    bool codecReady() const { return _i2sReady; }
#elif defined(AUDIO_ES7210)
    bool codecReady() const { return _codec.ready() && _adc.ready(); }
    ES7210& adc() { return _adc; }
    /** T230: ~0.5 s RMS of the four ES7210 inputs as they arrive: MIC1 / MIC2 / MIC3 / MIC4 (console "audio"). */
    float halfRms(int k) const { return _halfRms[k & 3]; }
#elif defined(AUDIO_ES7243E)
    bool codecReady() const { return _codec.ready() && _mic.ready(); }
    ES7243E& micAdc() { return _mic; }
#else
    bool codecReady() const { return _codec.ready(); }
#endif
    bool i2sReady() const { return _i2sReady; }

    ES8311& codec() { return _codec; }

    /** Queue a sine tone (self-test / feedback beep). */
    void playTone(uint16_t freqHz, uint16_t ms, int16_t amplitude = 6000);

    /** Power down amplifier, codec and mic ADC (before power off / deep sleep). */
    void sleep();

    /** Optional hook for boards whose speaker amplifier sits on an I/O expander (Watcher / Zhengchen). */
    void setPaHook(void (*fn)(bool)) { _paHook = fn; }
    bool paEnabled() const { return _paOn; }

private:
    void endVoiceTurn();
    void setPa(bool on);

    ES8311 _codec;
#if defined(AUDIO_ES7210)
    ES7210 _adc;
    volatile float _halfRms[4] = {0, 0, 0, 0};
#endif
#if defined(AUDIO_ES7243E)
    ES7243E _mic;
#endif
    RingBuffer _playback;
    RingBuffer _capture;
    RingBuffer _radio;
    volatile float _radioTarget = 1.0f;
    float _radioGain = 1.0f;
    volatile float _radioVolume = 1.0f;  // setRadioVolume(): linear gain on the radio, applied with the duck
    int _radioVolumeSetting = 100;
    volatile bool _radioOn = false;
    volatile float _radioLevel = 0.0f;
    Downsampler24to16 _resampler;
    Downsampler24to16 _refResampler;  // same filter as the mic: the pair stays sample-aligned
    bool _echoRef = false;
#if defined(AUDIO_SIMPLEX) || defined(AUDIO_SOFT_ECHO_REF)
    // what the speaker was sent, read by inLoop() next to the mic (AUDIO_SIMPLEX: 16 kHz; AUDIO_ES7210: 24 kHz)
    RingBuffer _echoRefRing;
#endif

    bool _i2sReady = false;
    i2s_chan_handle_t _tx = nullptr;  // one full-duplex port: TX and RX share MCLK / BCLK / WS
    i2s_chan_handle_t _rx = nullptr;
    volatile bool _playing = false;
    volatile bool _flush = false;
    volatile bool _livePlay = false;  // T238: the interpreter's jitter buffer (not the reply's adaptive one)
    volatile uint32_t _livePrebufMs = AUDIO_LIVE_PREBUFFER_MS;  // T238: grows on its stream's gaps
    uint32_t _liveCleanAt = 0;                                  // T238: the last gap / the last step down
    volatile bool _hold = false;      // T238: the voice waits (the user is talking)
    volatile bool _captureOn = false;
    volatile uint32_t _lastPlayMs = 0;
    volatile float _playLevel = 0.0f;
    volatile float _micLevel = 0.0f;
    volatile float _rmsLeft = 0.0f;
    volatile float _rmsRight = 0.0f;
    volatile bool _micRight = false;
    volatile uint32_t _inBlocks = 0;
    volatile size_t _droppedBytes = 0;
    volatile uint32_t _underruns = 0, _lastGapMs = 0, _maxOutGapMs = 0;
    volatile uint32_t _prebufMs = AUDIO_PREBUFFER_MS;
    volatile uint32_t _voiceWriteAt = 0;  // T223: the last writeVoice()
    volatile uint32_t _lastLoudMs = 0;    // T238: the last chunk played that was a voice (not silence)
    volatile uint32_t _replyGaps = 0, _replyLongestGap = 0, _replyOutGap = 0;
    bool _starved = false;        // voice ran dry before the end-of-turn flag
    bool _gapThisTurn = false;
    uint32_t _starvedAt = 0;
    int _volume = 70;
#if defined(AUDIO_SOFT_VOLUME)
    volatile float _voiceGain = 1.0f;  // T246: the voice's volume as a gain in the mix (the codec stays put)
#endif
    volatile int _micGain = AUDIO_MIC_GAIN;
    volatile bool _paOn = false;
    void (*_paHook)(bool) = nullptr;

    bool initI2S();
    static void outTaskEntry(void* self);
    static void inTaskEntry(void* self);
    void outLoop();
    void inLoop();
    /** The assistant's voice starts / stops (the jitter buffer) - both output loops (codec and AUDIO_SIMPLEX). */
    void voiceGate(size_t avail);
};
