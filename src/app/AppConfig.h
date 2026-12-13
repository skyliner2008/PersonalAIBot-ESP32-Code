/**
 * @file AppConfig.h
 * @brief Compile-time tunables of the ESP32-AI agent
 * @see wiki/04-System-Architecture.md
 *
 * User-facing settings (Wi-Fi, API key, names, voice, personality, model, ...)
 * live in NVS and are edited from the touch menu: see src/app/Settings.h.
 * include/secrets.h only provides first-boot defaults.
 */

#pragma once

#define FIRMWARE_VERSION        "4.9.37"
#define OTA_REPO                "skyliner2008/PersonalAIBot-ESP32"  // GitHub Releases the board updates from
#if defined(BOARD_WATCHER)  // T233: same source, env watcher
#define OTA_ASSET_VARIANT       "-watcher"
#define BOARD_CHIP              "watcher"
#define BOARD_LABEL             "Seeed SenseCAP Watcher (ESP32-S3, 1.45\" round)"
#elif defined(BOARD_WS154)  // T230: same source, env ws154
#define OTA_ASSET_VARIANT       "-ws154"
#define BOARD_CHIP              "ws154"
#define BOARD_LABEL             "Waveshare ESP32-S3-Touch-LCD-1.54"
#elif defined(BOARD_SP154)  // T244: same source, env sp154
#define OTA_ASSET_VARIANT       "-sp154"
#define BOARD_CHIP              "sp154"
#define BOARD_LABEL             "Spotpear ESP32-S3-LCD-1.54 (muma)"
#elif defined(BOARD_ZHENGCHEN)  // T259: same source, env zhengchen
#define OTA_ASSET_VARIANT       "-zhengchen"
#define BOARD_CHIP              "zhengchen"
#define BOARD_LABEL             "Zhengchen AI camera (ESP32-S3, 320x240)"
#elif defined(BOARD_CHDBOX)  // T260: same source, env chdbox
#define OTA_ASSET_VARIANT       "-chdbox"
#define BOARD_CHIP              "chdbox"
#define BOARD_LABEL             "CHD ESP32-S3-BOX (ESP32-S3, 2.8\")"
#elif defined(BOARD_JC3248W535)  // T221: same source, env jc3248w535
#define OTA_ASSET_VARIANT       "-jc3248w535"
#define BOARD_CHIP              "jc3248w535"
#define BOARD_LABEL             "JC3248W535 (ESP32-S3, 3.5\" AXS15231B)"
#elif defined(BOARD_ES3C35P)  // T205: same source, env es3c35p
#define OTA_ASSET_VARIANT       "-es3c35p"  // its files in a release: ...-app-es3c35p.bin (never the ES3C28P's -app.bin)
#define BOARD_CHIP              "es3c35p"   // `config` -> ESP32-AI Studio / the phone app pick this board's files
#define BOARD_LABEL             "ES3C35P (ESP32-S3, 3.5\")"
#else
#define OTA_ASSET_VARIANT       ""
#define BOARD_CHIP              "esp32s3"  // `config` -> ESP32-AI Studio / the phone app pick this board's files
#define BOARD_LABEL             "ES3C28P (ESP32-S3)"
#endif

// ============================================================
// Prompt labels
// ============================================================
#define AGENT_USER_LABEL        "ผู้ใช้"           // speaker labels in the recent-context prompt
#define AGENT_SELF_LABEL        "ผู้ช่วย"

// ============================================================
// Time
// ============================================================
#define TIME_TZ                 "ICT-7"           // POSIX TZ for Asia/Bangkok
#define TIME_UTC_OFFSET_SEC     (7 * 3600)
#define TIME_NTP_1              "pool.ntp.org"
#define TIME_NTP_2              "time.google.com"
#define TIME_NTP_3              "time.cloudflare.com"

// ============================================================
// Audio
// ============================================================
#define AUDIO_I2S_RATE          24000   // one clock for mic + speaker (Gemini output rate)
#define AUDIO_UPLOAD_RATE       16000   // Gemini Live input rate (mic is resampled 3:2)
#define AUDIO_MIC_CHUNK_MS      40      // size of each realtimeInput audio message
#define AUDIO_PLAYBACK_BUFFER   (3584 * 1024)   // PSRAM, ~76.5 s of buffered 24 kHz speech (2.5-3.5 min reply at 1.5x arrival)
#define AUDIO_CAPTURE_BUFFER    (512 * 1024)    // PSRAM, ~8 s of 16 kHz mic + echo reference pairs: the agent loop can stall ~1.7 s
                                                // while the Live TLS handshake runs (wake-up = when people talk)
#define AUDIO_RADIO_BUFFER      (192 * 1024)    // PSRAM, ~4 s of 24 kHz mono radio (absorbs network jitter)
#define AUDIO_RADIO_PREBUFFER_MS 1000           // radio starts sounding once this much is queued
#if defined(BOARD_SP154)
// T245 (Spotpear 1.54): the speaker sits next to the mic in the small box - measured: the radio ducked to 0.12 still
// read 0.58 (full radio 0.9, clipped) on the mic, and a clipped chunk with the radio on is never voice (AgentMic
// echoUnreliable), so the assistant woke but heard nothing. The radio pauses while the assistant listens / talks
#define RADIO_DUCK_GAIN         0.0f
// the wake word cannot be heard over the radio here (the mic clips): BOOT is the way in - its press woke the assistant,
// the session was ready 2 s later and closed 4 s after that (6 s from the press) before the user had said anything
#define RADIO_RESUME_MS         10000
// T247: the radio itself said "Hi ESP" once (the user's log: the mic clipped 7912 samples of the word) - the wake word
// cannot be heard over the radio here anyway: it is not taken while a station plays (BOOT wakes the assistant)
#define AGENT_NO_WAKE_WORD_OVER_RADIO 1
#else
#define RADIO_DUCK_GAIN         0.12f           // radio level while the assistant listens / talks
#define RADIO_RESUME_MS         6000            // idle this long with the radio on -> back to sleep, radio up
#endif
// Echo reference: ES8311 reg 0x44 = 0x50 puts the DAC data (everything played, before the codec volume)
// on the right I2S slot next to the mic (left) - sample-aligned with what the mic hears (wiki 01, 14).
#define AUDIO_ECHO_REF          1
#define AEC_WAKE_MIN_LEVEL      0.006f          // radio on: after echo removal, wake on residual at least this loud
                                                // (0.012 needed micgain 6 for 20-30 cm, where the radio clips the ADC;
                                                // the echo ratio + votes below keep the radio out at micgain 5)
#define AEC_WAKE_ECHO_RATIO     0.8f            // ... and above this share of the echo removed from the same chunk
                                                // (with the 250 Hz high-pass the radio leaves 0.03-0.1 of it, rare chunks
                                                // 0.7: at 0.4 one false wake in 5.5 min, at 0.8 none; a caller ~1+)
#define AEC_WAKE_VOTES          6               // radio on: voiced residual in this many of the last 8 chunks
#define WAKE_WORD_OWN_AEC       1               // ESP-SR WakeNet gets our echo removal's output ("M"); 0 = the AFE's AEC ("MR", T064)
#define ECHO_REVERB_DECAY       0.6f          // per 40-ms chunk: the room keeps sounding ~0.3 s after the music drops
#define RADIO_WAKE_FACTOR       3.0f            // while the radio plays, wake on sound this many times the expected radio echo
#define RADIO_WAKE_MIN_LEVEL    0.02f           // ... and at least this loud (mic RMS; speech ~0.05-0.12, radio leak ~0.005-0.01)
// Jitter buffer for the assistant's voice. Gemini streams 24 kHz PCM as base64 (~64 KB/s); the
// framework's lwIP has a 5.7 KB TCP window, so over a phone hotspot (RTT ~100 ms) audio can arrive
// SLOWER than it plays. The buffer starts at AUDIO_PREBUFFER_MS, doubles after a gap mid-reply,
// and after each reply is set from the measured arrival rate (what that reply would have needed
// to play without a gap); it eases back down after clean replies. Ceiling AUDIO_PREBUFFER_MAX_MS.
#define AUDIO_PREBUFFER_MS      200
#define AUDIO_PREBUFFER_MAX_MS  3000
#define AUDIO_LIVE_PREBUFFER_MS 450   // T238: the interpreter's stream: 2 of its 250 ms chunks before it plays, then one stream
#define AUDIO_LIVE_PREBUFFER_MAX_MS 1500  // T238: +250 ms a gap (a phone hotspot stalls), -50 ms per 20 s without one
#define AUDIO_DEFAULT_VOLUME    70      // 0-100 (ES8311 DAC)
#define AUDIO_MIC_GAIN          5       // boot value of the ES8311 ADC scale (0-7, x6 dB); NVS "micgain" overrides

// Echo control: speaker and mic are centimetres apart and there is no AEC, so
// the mic is NOT streamed while the assistant speaks (+ a short tail).
// Tap the screen (or BOOT) to stop the assistant instead of talking over it.
#define AGENT_HALF_DUPLEX       1
#define AGENT_ECHO_TAIL_MS      350
// T238: the interpreter speaks after the user: its voice waits until they have been quiet this long, at most MAX
#define AGENT_INTERP_HOLD_MS     1200   // T238: 800 ended a live speaker's turn at a pause to think (recordings: none)
#define AGENT_INTERP_HOLD_MAX_MS 15000
#define AGENT_INTERP_TAIL_MS     500    // T238: the mic sends again this long after the last loud translation
// T238: the user talking over the translation: the residual after the echo removal at least this loud and this many
// times the echo it removed, in AEC_WAKE_VOTES of 8 chunks. The radio's 0.8 fired on its own voice (the filter
// removes little of it: 1.0-1.5x measured) and sent it to the model - "แต่" -> "But"
// T238: its own voice, chunk by chunk: the DAC loopback of the very samples the mic took (the board's silence ~0.00003)
#define AGENT_INTERP_REF_LEVEL   0.003f
#define AGENT_INTERP_OVER_MIN    0.01f
#define AGENT_INTERP_OVER_RATIO  2.5f
#define AGENT_BARGE_IN_WORD     1       // phase 3: while the AI talks the mic stays on for the wake word only -
                                        // "Hi ESP" / "Jarvis" stops the reply and listens (needs the wake word)
#define AGENT_BARGE_IN_MIN_DBFS (-50.0f)  // a barge-in must be this loud: the AI's own leftover echo fired at -63

// Local voice activity detection ("hybrid VAD" as recommended for the Live API): the device
// decides when to start streaming and sends audioStreamEnd when speech ends, the server VAD
// finds the exact start inside the pre-roll. Silence is not streamed on a 65k TPM budget,
// except for a short follow-up window after each reply (users answer quickly and softly).
#define AGENT_LOCAL_VAD         1
#define AGENT_VAD_MIN_LEVEL     0.004f  // RMS 0-1; adaptive threshold never goes below this (v3.1: 0.006)
#define AGENT_VAD_NOISE_FACTOR  2.5f    // speech = level > noise floor x factor (v3.1: 3.0)
#define AGENT_VAD_NOISE_RISE_MS 10000   // above the threshold this long without a pause = background, not speech
#define AGENT_VAD_HANGOVER_MS   1500   // keep streaming this long after the last voiced chunk (Thai pauses)
#define AGENT_VAD_PREROLL_MS    600     // audio sent from before the detected onset (was 320: clipped words)
#define AGENT_VAD_ONSET_CHUNKS  2       // voiced 40-ms chunks in a row that open the stream
#define AGENT_FOLLOWUP_MS       6000    // after a reply, stream the mic this long without waiting for onset
#define AGENT_NO_REPLY_WARN_MS  8000    // log a warning if speech was sent but nothing came back
#define AGENT_NO_REPLY_SEARCH_MS 25000  // ... when it heard us and may be running Google Search (server side, often 10-20 s)
#define AGENT_WAKE_CHUNKS       4       // voiced 40-ms chunks needed to wake from sleep
#define AGENT_SERVER_VAD_TUNING 1       // realtimeInputConfig.automaticActivityDetection in the setup

// Mic AGC: quiet speech (far from the board) is lifted towards a target level before upload.
#define AGENT_AGC_TARGET        0.08f   // speech RMS aimed for (about -22 dBFS)
#define AGENT_AGC_MAX_GAIN      8.0f    // at most +18 dB
#define AGENT_MIC_RECORD_MAX_S  8       // "rec" console command: longest diagnostic recording

// ============================================================
// Gemini Live session (token budget: 65k tokens / minute)
// ============================================================
// System prompt + tools are ~7.6k tokens (a new session's first turn, board T111; 6.9k before T110). The trigger caps
// what each turn costs - a turn with a BLOCKING tool round trip bills the context twice, a background lookup is two
// turns (the "let me check" + the answer) - against 65k tokens / minute. The target must leave the conversation room
// above the setup: at 8000 a compression went down to 7,910 and dropped the user's question with it - the model
// answered a baht-rate result with "สวัสดีค่ะบอส" (T111). 10000 keeps ~2.4k (the last few turns).
#define AGENT_CTX_TRIGGER_TOKENS  15500  // compress the context above this ... (T223: a session starts at ~10k now)
#define AGENT_CTX_TARGET_TOKENS   12500  // ... down to this (system prompt + tools stay; ~2.5k of talk left)
#define AGENT_EXPRESSION_HOLD_MS  6000   // set_expression lasts this long

// ============================================================
// Long-term memory (standalone, on SD card or internal flash)
// ============================================================
#define MEMORY_DIR_NAME         "agent"
#define MEMORY_MAX_RECORDS      2000
#define MEMORY_CORE_PROMPT_BYTES   1500  // core facts injected into each new session
#define MEMORY_RECENT_TURNS        6     // previous-conversation turns for a new session
#define MEMORY_RECENT_PROMPT_BYTES 1200
#define MEMORY_EPISODE_KEEP_DAYS_SD     365
#define MEMORY_EPISODE_KEEP_DAYS_FLASH  30

// Background consolidation with Gemini Flash-Lite (15 RPM / 500 RPD on this account)
#define CONSOLIDATE_MIN_TURNS        4     // new turns before a run is worth it
#define CONSOLIDATE_IDLE_MS          45000 // run only after the conversation went quiet
#define CONSOLIDATE_MIN_INTERVAL_SEC 300   // at most one call every 5 minutes
#define CONSOLIDATE_MAX_PER_DAY      150   // well below 500 RPD
