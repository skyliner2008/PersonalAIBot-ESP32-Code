/**
 * @file AgentController.h
 * @brief The personal-assistant "brain" (agent task, core 1)
 * @see wiki/04-System-Architecture.md
 * @see wiki/09-Assistant-Profiles-and-Tools.md
 *
 *   - Wi-Fi / NTP / Gemini Live session lifecycle with automatic model fallback
 *   - setup message from Settings: persona (name, voice, gender, personality),
 *     core memories, recent turns, open tasks, tools per model
 *   - audio routing: Gemini -> speaker, mic -> local VAD -> Gemini (half duplex)
 *   - sleep after silence (session closed, no tokens) and wake on voice / touch
 *   - timers & reminders that ring and are announced by the assistant
 *   - tool execution, episodic logging, background memory consolidation
 *   - derived state + status for the eyes UI and the LED
 */

#pragma once

#include <Arduino.h>
#include <esp_timer.h>

#include <atomic>
#include <functional>
#include <vector>

#include "../ai/GeminiLiveClient.h"
#include "../ai/ModelFallback.h"
#include "../ai/TextModelClient.h"
#include "../app/AppConfig.h"
#include "../app/Settings.h"
#include "../audio/AudioManager.h"
#include "../audio/WakeWord.h"
#include "../memory/AsyncFileSink.h"
#include "../memory/EpisodicLog.h"
#include "../memory/MemoryStore.h"
#include "../system/Storage.h"
#include "../ui/UiTypes.h"
#include "../util/Deadline.h"
#include "../util/EchoCanceller.h"
#include "../util/EchoWakeGate.h"
#include "../util/JsonAlloc.h"
#include "../util/NoiseFloor.h"
#include "../util/SpeechPacer.h"
#include "AgentTools.h"
#include "Consolidation.h"
#include "Scheduler.h"
#include "SearchGate.h"
#include "TaskList.h"
#include "WebTools.h"

class FaceScreen;
struct LessonState;  // T214 (AgentLessons.cpp)

class AgentController : public GeminiListener, public DeviceOps, public UiHost {
public:
    AgentController();

    bool begin(AudioManager* audio, FaceScreen* face, Storage* storage);
    void startTask();

    /** Run a tool inside the agent task (serial console). */
    bool runTool(const char* name, const char* argsJson, String& resultJson, uint32_t timeoutMs = 5000);
    void requestWake();
    void requestRetry() { post(CMD_RETRY); }  // reconnect now (after a pause / auth error)
    /** Offer Google Search again now (it is dropped for 6 h after a grounding-quota error). */
    void retrySearch() { post(CMD_SEARCH_RETRY); }
    /** Console / test: sleep now and switch to the dim clock face. */
    void requestPowerSave() { post(CMD_POWER_SAVE); }
    /** Firmware update: sleep now (Live session closed) so the download has the link to itself. */
    void requestSleepNow() { post(CMD_SLEEP); }
    bool powerSave() const { return _powerSave; }
    /** Send a typed message to the assistant (serial "ask" / PC app chat). Thread-safe. */
    bool ask(const char* text);
    /** The ESP-SR wake word engine (console `wakeword`: status, threshold). */
    WakeWord& wakeWord() { return _wakeWord; }
    /** Self-test: for `ms` the wake word hears the speaker too (no half duplex, no echo reference). */
    void wakeWordTest(uint32_t ms) {
        _wordTestUntil = millis() + ms;
        _wordTest = true;
        _wakeWord.reset();
    }
    /** Diagnostic: how the Live client passes the key (URL ?key= or x-goog-api-key header). */
    void setKeyInHeader(bool on) { post(on ? CMD_KEY_HEADER : CMD_KEY_QUERY); }
    /** Diagnostic: 0 = full setup, 1 = without Google Search, 2 = minimal (model + audio only). */
    void setSetupMode(uint8_t mode) {
        _requestedSetupMode = mode;
        post(CMD_SETUP_MODE);
    }
    /** Function declarations as JSON (serial console / PC app). */
    void describeTools(String& out);
    /** Diagnostic (console `trace`): log every Live API event and client message (not saved). */
    void setTrace(bool on) { _gemini.setTrace(on); }
    bool trace() const { return _gemini.trace(); }

    // ---- Read-only status for other tasks ----
    AvatarState state() const { return (AvatarState)_state.load(); }
    bool micMuted() const { return _muted; }
    bool wifiConnected() const { return _wifiUp; }
    const char* wifiSsid() const { return _wifiUp ? _wifiTarget : ""; }
    bool sleeping() const { return _sleeping; }
    /** T250: an alarm / reminder is ringing (a press stops it - the Spotpear's BOOT key does that at once). */
    bool ringing() const { return _ringing; }
    bool ledOverride(uint32_t& rgb) const;
    /** T244: no touch panel (a Spotpear 1.54 without one) - the "not set up" hint names Studio, not the gear icon. */
    void setNoTouch(bool v) { _noTouch = v; }
    /** T247: how to swap / stop the interpreter here - the screen, or the BOOT key on a board without touch. */
    const char* interpHowTo() const {
#if defined(BOARD_ZHENGCHEN)  // T259: BOOT = swap, held = stop
        return "กด BOOT = สลับ • กดค้าง = หยุด";
#else
        return _noTouch ? "กด BOOT = สลับ • กด 2 ครั้ง = หยุด" : "แตะจอ = สลับ • พูด \"หยุดแปล\" หรือเรียกชื่อ = ออก";
#endif
    }
    void setBattery(int percent, bool charging = false) {
        _battery = percent;
        _batteryCharging = charging;
    }

    // ---- GeminiListener ----
    void buildSetup(JsonObject setup) override;
    void onSetupComplete() override;
    void onDisconnected(bool wasReady) override;
    void onServerClose(int code, const char* reason) override;
    void onAudio(const int16_t* pcm, size_t samples) override;
    void onInputTranscript(const char* text) override;
    void onInterimTranscript(const char* text) override;  // T212
    void onOutputTranscript(const char* text) override;
    void onInterrupted() override;
    void onGenerationComplete() override;
    void onTurnComplete() override;
    void onToolCall(JsonArrayConst calls) override;
    void onToolCallCancellation(JsonArrayConst ids) override;
    void onSessionHandle(const char* handle, bool resumable) override;
    void onGoAway(uint32_t msLeft) override;
    void onUsage(uint32_t totalTokens) override;
    bool canAcceptAudio() const override {
        return _dropAudio || _liveDrop || !_audio || !_audio->isPlaying() || _audio->playbackFree() >= 32768;
    }

    // ---- DeviceOps (tools) ----
    uint32_t nowEpoch() override;
    bool setLedColor(const char* color) override;
    int setVolume(int level) override;
    int setBrightness(int level) override;
    int volume() override;
    int brightness() override;
    int micGain() override;
    void configureDevice(const DeviceChange& change, JsonObject result) override;
    void fillStatus(JsonObject out) override;
    bool setExpression(const char* emotion) override;
    void requestSleep() override { _sleepPending = true; }
    void requestMicMute() override { _mutePending = true; }
    bool stopRadio() override;
    const char* playRadio(const char* station, JsonObject result) override;
    const char* playMusic(const char* query, JsonObject result) override;
    bool applyAssistantChange(const AssistantChange& change, JsonObject result) override;
    void describeAssistant(JsonObject out) override;
    void describeBoard(JsonObject out) override;
    // T248: the screen and every setting - main.cpp owns them (the UI task, the console's `config` / `set`)
    struct UiHooks {
        std::function<void(JsonObject)> screenStatus;
        std::function<const char*(const char* action, const char* target, JsonObject result)> screenAction;
        std::function<void(JsonObject)> readSettings;
        std::function<const char*(const char* field, const char* value, JsonObject result)> writeSetting;
    };
    void setUiHooks(const UiHooks& h) { _uiHooks = h; }
    void screenStatus(JsonObject out) override {
        if (_uiHooks.screenStatus) _uiHooks.screenStatus(out);
        else out["showing"] = "unknown";
    }
    const char* screenAction(const char* action, const char* target, JsonObject result) override {
        return _uiHooks.screenAction ? _uiHooks.screenAction(action, target, result) : "not available on this device";
    }
    void readSettings(JsonObject out) override {
        if (_uiHooks.readSettings) _uiHooks.readSettings(out);
    }
    const char* writeSetting(const char* field, const char* value, JsonObject result) override {
        return _uiHooks.writeSetting ? _uiHooks.writeSetting(field, value, result) : "not available on this device";
    }
    const char* micOnHint() override {
#if defined(BOARD_ZHENGCHEN)  // T259
        return "holding the VOL- key 1.5 s turns it back on (this board has no touch screen)";
#endif
        return _noTouch ? "holding the BOOT key 1.5 s turns it back on (this board has no touch screen)"
                        : "only the mic button on the screen turns it back on";
    }
    int deviceCount() override;
    void listDevices(JsonArray out) override;
    const char* deviceAction(const char* action, const char* name, JsonVariantConst value, JsonObject result) override;
    bool phonePaired() override;
    bool clockHearsVoice() override;
    const char* navigateAction(const char* action, const char* to, JsonObject result) override;
    // T212: Gemini Live Translate / Transcribe sessions (AgentLiveModes.cpp)
    const char* startTranslate(const char* target, const char* from, JsonObject result) override;
    const char* meetingNotes(const char* action, int id, int part, const char* words, JsonObject result) override;
    // T214: language lessons (AgentLessons.cpp)
    const char* languageLesson(const LessonArgs& a, JsonObject result) override;
    /** Console `live stop` / `live swap` (thread-safe). */
    void liveCommand(bool stop) { post(stop ? CMD_LIVE_STOP : CMD_LIVE_SWAP); }
    /** Console `live heard <text>` (T214): the mode gets it as a final transcript - the drill tested without a voice. */
    void liveHeard(const char* text) {
        portENTER_CRITICAL(&_liveTestLock);
        snprintf(_liveTestText, sizeof(_liveTestText), "%s", text);
        portEXIT_CRITICAL(&_liveTestLock);
        post(CMD_LIVE_HEARD);
    }
    /** Console `live said <text>` (T251): a reply as if the assistant had said it - its claim check, without the model. */
    void liveSaid(const char* text) {
        portENTER_CRITICAL(&_liveTestLock);
        snprintf(_liveTestText, sizeof(_liveTestText), "%s", text);
        portEXIT_CRITICAL(&_liveTestLock);
        post(CMD_LIVE_SAID);
    }
    /** Re-read agent/devices.json (console `devices reload`); the next session sees the new list. */
    void reloadDevices();

    // ---- UiHost (touch UI) ----
    void uiTap() override { post(CMD_TAP); }
    void uiToggleMic() override { post(CMD_TOGGLE_MIC); }
    void uiApiTest() override { post(CMD_API_TEST); }  // API-key self-test (menu / console / PC app)
    void uiRestart() override { post(CMD_RESTART); }
    /** Cleanly close Live session and flush pending memory writes before cutting power / entering deep sleep. */
    void requestShutdown() {
        _shutdownReady = false;
        post(CMD_SHUTDOWN);
    }
    bool shutdownReady() const { return _shutdownReady; }
    /** Record what the mic sends to Gemini (after AGC) for `sec` seconds; dumped as RECINFO + RECORD. */
    void requestRecording(uint8_t sec, bool withReference = false) {
        _recRequestSec = sec;
        _recRequestPairs = withReference;  // "recref": raw mic + echo reference pairs (RECPAIRS), for AEC work
        post(CMD_RECORD);
    }
    void uiLongPress() override { post(CMD_NEW_SESSION); }
    void uiNewSession() override { post(CMD_NEW_SESSION); }
    void uiClearMemory() override { post(CMD_CLEAR_MEMORY); }
    void uiClearHistory() override { post(CMD_CLEAR_HISTORY); }
    void uiSystemInfo(String& out) override;
    AvatarState uiState() override { return state(); }
    // a touch on any screen (T190; before: the radio player only): restart the clock-face timer, undim a dimmed menu
    void uiActivity() override {
        _sleepSince = millis();
        _uiTouched = true;
    }
    void uiPowerSave() override { post(CMD_POWER_SAVE); }
    bool uiHasWakeWord(const char* model) override { return _wakeWord.has(model); }
    uint32_t uiAlerts(std::vector<UiAlert>& out) override;
    uint32_t uiAlertsVersion() override { return _alertsVer; }
    void uiAlertEdit(const UiAlertEdit& e) override;
    size_t uiAnticViews(std::vector<UiAnticView>& out) override;
    uint32_t uiAnticViewsRev() override;
    bool uiClearAnticViews() override;
    // T238: the language screen (AgentLiveModes.cpp)
    void uiLiveState(UiLiveState& out) override;
    void uiLiveCommand(const UiLiveCmd& c) override;
    bool uiAsk(const char* text) override { return ask(text); }
    size_t uiMeetings(std::vector<UiMeeting>& out) override;                            // T241
    long uiMeetingText(const char* name, std::string& out, size_t maxBytes) override;  // T241
    const char* uiDeleteMeeting(const char* name) override;                            // T241

private:
    enum Command : uint8_t {
        CMD_TAP,
        CMD_TOGGLE_MIC,
        CMD_NEW_SESSION,
        CMD_CLEAR_MEMORY,
        CMD_CLEAR_HISTORY,
        CMD_SLEEP,
        CMD_WAKE,
        CMD_RETRY,
        CMD_API_TEST,
        CMD_KEY_QUERY,
        CMD_KEY_HEADER,
        CMD_SETUP_MODE,
        CMD_RESTART,
        CMD_SHUTDOWN,
        CMD_RECORD,
        CMD_SEARCH_RETRY,
        CMD_POWER_SAVE,
        CMD_LIVE_STOP,  // T212
        CMD_LIVE_SWAP,
        CMD_LIVE_HEARD,  // T214
        CMD_UI_LIVE,     // T238: the language screen's button (_uiCmd)
        CMD_LIVE_SAID    // T251
    };
    char _liveTestText[200] = "";  // console `live heard`: a transcript as if spoken (tests the drill)
    portMUX_TYPE _liveTestLock = portMUX_INITIALIZER_UNLOCKED;
    // ---- T212: a Gemini 3.5 Live Translate / Transcribe session in place of the assistant's (AgentLiveModes.cpp) ----
    enum class LiveMode : uint8_t { Off, Translate, Meeting, Drill };  // Drill: T214, the lesson's pronunciation test
    LiveMode _liveMode = LiveMode::Off;     // the session open now is that model's
    LiveMode _livePending = LiveMode::Off;  // asked by a tool: starts once its reply is over
    bool _livePendingUi = false;            // T238: ...or tapped on the screen: no reply to wait for
    uint32_t _livePendingAt = 0;
    bool _liveStopPending = false;
    bool _liveStopFailed = false;           // ... because its session could not start
    char _liveStopWhy[96] = "";
    char _liveTarget[12] = "en";            // translate: spoken out
    char _liveFrom[12] = "th";              // translate: the other side (a tap swaps them)
    uint32_t _liveSince = 0, _liveHeardAt = 0, _liveSessionAt = 0, _liveVoiceAt = 0;
    uint32_t _liveWaitAt = 0;               // T238: since when the interpreter's voice waits for the user
    uint32_t _liveLeftAt = 0;               // T251: when a mode ended (its words about that are not a new claim)
    // T257: a swap of the interpreter's direction - what the old direction's session still sends (the inbox holds up to
    // 96 messages = seconds of its voice once the speaker was held) is dropped until the new session is ready, and
    // nothing more goes up to it; the new session starts once the swaps stop (several quick presses = one restart)
    static constexpr uint32_t kLiveSwapSettleMs = 400;  // after the last swap press
    bool _liveDrop = false;
    uint32_t _liveRestartAt = 0;            // when the new direction's session starts (0 = none waiting)
    uint32_t _liveDropped = 0;              // old-session messages dropped since the swap (the log)
    uint32_t _liveSwapLink = 0;             // GeminiLiveClient::connections() when the restart was asked
    bool liveUplink() const { return _gemini.isReady() && !_liveDrop; }  // the mode's session may get the mic
    bool _liveHalfRate = false;             // T238: the interpreter's mic at 8 kHz (the uplink could not keep up)
    bool _liveLinkSlow = false;             // T238: ...once this boot: the next interpreter starts at 8 kHz
    uint32_t _liveSlowSince = 0;            // T238: since when the send queue has been low (8 kHz after 1 s)
    // T238: the user talking over the translation (echo removed, the residual well above the echo just removed):
    // votes of the last 8 chunks, those chunks (sent when it counts), what the check saw (the [Live] talk-over log)
    uint8_t _overVotes = 0;
    uint8_t _overPreN = 0;
    uint8_t _overPreHead = 0;
    float _overMaxRatio = 0.0f;
    float _overMaxLevel = 0.0f;
    float _overMaxEcho = 0.0f;
    uint16_t _talkOvers = 0;
    uint8_t _ownTail = 0;     // T238: chunks left of its own voice's tail (the speaker reference went quiet)
    uint32_t _ownLeaks = 0;   // T238: chunks of its voice the old timing rule would have sent to the model
    // T238: the language screen - its state (published with the status) and its last button (agent task does it)
    UiLiveState _uiLive;
    UiLiveCmd _uiCmd;
    portMUX_TYPE _uiLiveLock = portMUX_INITIALIZER_UNLOCKED;
    void publishLiveState();
    void doUiLiveCommand();
    bool _liveStreamEnded = true;           // meeting: audioStreamEnd sent for the last pause
    uint8_t _liveVoiced = 0;                // T269: voiced chunks since last pause (skip audioStreamEnd on < 3-chunk noise blips)
    uint8_t _liveFails = 0;                 // setups refused in a row
    bool _liveTranslateTried = false;       // T266/T269: true once gemini-4-live-translate setup was actually sent
    bool _liveTranslateFallback = false;    // T266/T269: gemini-4-live-translate unavailable -> fall back to 3.5 translate
    PsString _liveHeard;                    // the last words heard (the phrases that end the mode)
    PsString _liveSaid;                     // T238: the last words of the translation ("Stop translating")
    PsString _meetPath;                    // the meeting's file ("" = no storage: _meetText only)
    PsString _meetText;                     // the meeting's paragraphs before the one open (also when there is no storage)
    PsString _meetWords;                    // customVocabulary
    PsString _meetInterim;
    uint32_t _meetChars = 0;
    // T241: SMART sends the paragraph so far each time (util/LiveText.h): the one open is rewritten in place
    PsString _meetPara;                     // the paragraph open now ("" = none)
    char _meetParaStamp[12] = "";           // its "[HH:MM] " (when it began)
    long _meetParaOff = 0;                  // where it begins in the file
    long _meetFileEnd = 0;                  // the file's length
    uint32_t _meetDoneChars = 0;            // the characters of the paragraphs before it
    char _meetFile[40] = "";                // the file's name (the screen does not delete it; under _uiLiveLock)
    bool _meetTruncWarned = false;
    std::vector<String> _meetDeleted;       // T241: deleted in the last seconds - the ids of one turn's deletes stay
    uint32_t _meetDeletedAt = 0;
    // T241: the interpreter's captions - a new line where a sentence ended (util/LiveText.h)
    uint32_t _liveResumeAt = 0;             // the speaker talks again after a pause (0 = no pause since the last piece)
    uint32_t _liveSaidAt = 0;               // the translation's last piece
    void handleLiveModes(uint32_t now);
    void enterLiveMode();
    void leaveLiveMode(const char* why, bool failed = false);
    void checkInterpreterClaim();  // T251: the reply said the interpreter is on without live_translate - turn it on
    void buildLiveSetup(JsonObject setup);
    void liveOnInput(const char* text);
    void liveOnOutput(const char* text);    // T238
    void liveStop(const char* why);         // T238: end the mode from the loop (once)
    void liveCaption();
    void meetingAppend(const char* text);
    void meetingClosePara();                // T241: the paragraph open is done (a new one starts)
    void meetingFlush();                    // T241: a transcribe session ends: its interim words, then the paragraph is done
    void meetingWritePara();
    void meetingCaption(PsString& out, size_t keep);  // the end of the notes for the screen (no times)
    bool liveActive() const { return _liveMode != LiveMode::Off; }
    // ---- T214: language lessons (AgentLessons.cpp): the learner's profile, words and the pronunciation drill ----
    LessonState* _lesson = nullptr;         // PSRAM, made by the first lesson
    LessonState& lesson();
    bool lessonOpen(const char* code);      // load agent/lang/<code>.json as the lesson's language
    void lessonSave();
    bool lessonHidesCaptions();             // listening practice: the assistant's words are not shown
    void lessonCaptionsOn();
    // T223: the lesson's rules are in the system prompt while it is on - the sliding window (little room for talk
    // above the prompt + tools) dropped the tool result that carried them a few minutes in, and the assistant stopped
    // teaching. A start / stop asks for a resumed session (same conversation) with the new prompt.
    void lessonPrompt(PsString& p);
    void lessonEndQuietly();                // asleep: the lesson is over (its minutes kept)
    void lessonUiInfo(UiLiveState& st);     // T238: the lesson on / the last one, for the language screen
    bool _promptRefresh = false;            // a fresh session for the new system prompt, once the reply is over
    uint32_t _promptRefreshAt = 0;          // T224: when it was asked (the reply to that tool call goes first)
    void wantPromptRefresh() { _promptRefresh = true; _promptRefreshAt = millis(); }
    void drillEnter();
    void drillTick(uint32_t now);
    void drillHeard(const char* text);
    void drillInterim(const char* text);
    void drillSkip();
    void drillLeave(PsString& msg, const char* why, bool failed);
    void drillCard(bool listening);
    const char* drillTranscribeCode() const;
    // diagnostic setup variants; SearchOnly = Minimal + googleSearch (is Search itself refused? T048)
    enum class SetupMode : uint8_t { Full, NoSearch, Minimal, SearchOnly, OneTool };  // OneTool: calculate only (T108)

    struct ToolRequest {
        const char* name;
        const char* args;
        String* result;
        SemaphoreHandle_t done;
    };

    /** Small PCM ring for pre-roll / wake buffering. */
    struct PcmRing {
        PsVector<int16_t> buf;
        size_t head = 0, count = 0;
        void init(size_t capacity) { buf.assign(capacity, 0); }
        void clear() { head = count = 0; }
        void push(const int16_t* s, size_t n);
        void trimTo(size_t maxSamples);
        size_t pop(int16_t* out, size_t n);
    };

    AudioManager* _audio = nullptr;
    FaceScreen* _face = nullptr;
    Storage* _storage = nullptr;

    ltm::MemoryStore _memory;
    ltm::EpisodicLog _episodes;
    sched::Scheduler _scheduler;
    todo::TaskList _tasks;
    AsyncFileSink _sink;
    AgentTools* _tools = nullptr;
    GeminiLiveClient _gemini;
    TextModelClient _text;
    webtools::WebTools _web;
    uint32_t _sessionGen = 1;                       // +1 per setupComplete (web-tool answers are per session)
    static constexpr uint32_t kConsoleTag = 0;      // web-tool call from the serial console / PC app
    fallback::ModelSelector _liveSel{(size_t)LiveModel::Count};
    fallback::ModelSelector _textSel{2};
    consolidate::RateLimiter _consolidateLimit;
    QueueHandle_t _commands = nullptr;
    QueueHandle_t _toolRequests = nullptr;
    QueueHandle_t _askQueue = nullptr;  // char* (PSRAM) typed messages
    SemaphoreHandle_t _infoLock = nullptr;
    String _info;
    // T141: the alerts screen - a copy of the reminders / timers / price alerts (under _infoLock) and its edits
    std::vector<UiAlert> _alerts;
    volatile uint32_t _alertsVer = 0;
    uint32_t _alertsSig = 0;          // the scheduler as last copied (ids + times)
    bool _priceAlertsDirty = true;    // alerts.json / antic.json changed (boot, the tool, a fired alert, the screen)
    size_t _priceAlertCount = 0;
    size_t _anticWatchCount = 0;
    QueueHandle_t _alertEdits = nullptr;  // UiAlertEdit, PSRAM
    void refreshAlerts();
    void applyAlertEdits();

    // Settings
    SettingsData _cfg;
    uint32_t _cfgVersion = 0;
    bool _configOk = false;
    bool _noTouch = false;  // T244
    UiHooks _uiHooks;       // T248

    // Connectivity / session
    bool _wifiStarted = false;
    volatile bool _wifiUp = false;
    uint32_t _wifiBeginAt = 0;
    uint32_t _wifiRetryMs = 3000;
    uint8_t _wifiFailures = 0;
    // the network being joined: the configured one, or a remembered one in range when that fails (T099)
    char _wifiTarget[33] = "";
    char _wifiTargetPass[65] = "";
    bool _wifiScanning = false;  // looking for remembered networks (async scan)
    uint32_t _wifiScanAt = 0;
    void wifiBegin(const char* ssid, const char* pass);
    void wifiScanDone(int16_t found);
    bool wifiStartScan(uint32_t now);
    bool _wifiErrorShown = false;
    bool _wifiPowerSave = false;   // Wi-Fi modem sleep active while asleep & idle
    uint32_t _cpuMhz = 240;        // current CPU frequency (240 awake, 160/80 in power save)
    uint32_t _storageFreeMb = 0;   // cached free MB (avoids LittleFS.usedBytes() flash walk every second)
    uint32_t _nextStorageStat = 0;
    bool _timeStarted = false, _timeValidSeen = false;
    uint8_t _activeModel = 0;
    String _resumeHandle;
    bool _freshPending = false;  // startFreshSession: ignore resumption handles until the new session is ready
    uint8_t _failedResumes = 0;
    bool _reconnectPending = false;  // goAway: resume after the current reply
    bool _restartPending = false;    // persona/model changed: fresh session after the reply
    uint32_t _restartAt = 0;         // ... and once the settings stopped changing (PC app sends several)
    bool _sleepPending = false;      // go_to_sleep: after the reply
    bool _fatalError = false;
    String _errorText;
    uint32_t _holdUntil = 0;  // monoSec: every live model failed, wait before reconnecting
    bool _closeSeen = false;  // this connection ended with a server close frame
    String _lastClose;        // "1011 quota: You exceeded ..." for the info screen
    String _lastProbe;        // summary of the last API-key self-test
    SetupMode _setupMode = SetupMode::Full;
    volatile uint8_t _requestedSetupMode = 0;
    bool _searchInSetup = false;     // the current/last setup offered googleSearch
    bool _vadTuningInSetup = false;  // ... and realtimeInputConfig.automaticActivityDetection
    bool _vadTuningRejected = false; // a model refused it: leave it out from now on (until reboot)
    search::Gate _search;            // Google Search grounding: suspect / confirmed quota (SearchGate.h)

    // Conversation
    volatile bool _muted = false;
    volatile bool _sleeping = false;
    volatile bool _powerSave = false;   // asleep + clock face + dimmed backlight
    bool _powerSaveAtFace = false;      // T242: it began over the face (another screen over it = bright again)
    volatile bool _shutdownReady = false;  // set once CMD_SHUTDOWN finishes closing Live + flushing SD memory
    volatile bool _uiTouched = false;   // T190: uiActivity() since the agent loop last looked
    bool _powerSaveAfterSleep = false;   // configure_device power_save_now
    volatile bool _mutePending = false;  // mute_microphone: after the current reply
    uint32_t _sleepSince = 0;
    uint32_t _loopMaxMs = 0;
    bool _replyAudio = false;          // audio of the current reply has started
    bool _awaitToolAnswer = false;     // a web tool result was sent: the model owes an answer (T107)
    uint32_t _toolAnswerAt = 0;        // ... sent at (a "let me check" already playing then is not that answer, T110)
    uint8_t _webPending = 0;           // web tool calls of this session still running (T110: no "unanswered" nudge)
    char _cancelledToolIds[8][64] = {};  // T168: toolCallCancellation ids whose toolResponse must not be sent
    uint8_t _cancelledToolPos = 0;
    void noteCancelledToolId(const char* id);
    bool takeCancelledToolId(const char* id);
    // T210: the reply's words go to the screen when the speaker says them (bubble + the card they are about)
    uint32_t _voiceBytes = 0;  // voice bytes written to the speaker so far (wraps)
    SpeechPacer _speechPacer;
    void releaseSpeech();
    char _boxedToolIds[8][64] = {};  // T209: web jobs started by use_tool - answered under that name
    uint8_t _boxedToolPos = 0;
    void noteBoxedToolId(const char* id);
    bool takeBoxedToolId(const char* id);
    // T110: web results held until the last running one is in, then sent as one toolResponse - one at a time made
    // the model answer once per result (the news + baht rate, then the baht rate again)
    JsonDocument _toolBatch{JsonPsramAllocator::instance()};
    uint32_t _toolBatchAt = 0;         // first result held at
    PsString _textTurn;                // typed / announced text sent to the model, until its turn completes (T110)
    // T111: a turn that ended empty is often only a set_expression - the model goes on by itself ~0.8 s later. The
    // nudge (T107 / T109 / T110) waits this long and is dropped once the model does anything (cost a whole turn)
    static constexpr uint32_t kNudgeDelayMs = 2000;
    uint32_t _nudgeAt = 0;             // empty turn at, 0 = no nudge pending
    PsString _nudgeText;
    const char* _nudgeWhy = "";
    void cancelNudge();
    void autoExpression();  // T140: the eyes follow the words of the reply
    uint32_t _reasoningAt = 0;         // turnComplete IN_PROGRESS (Extended Thinking reasoning on) at, 0 = idle (T108)
    bool _replyReportPending = false;  // print the per-reply audio line once playback ends
    uint32_t _replyT0 = 0, _replyLastMs = 0, _replyBytes0 = 0, _replyNeedMs = 0;
    float _replyRate = 0.0f;  // audio received / wall time for the last reply (1.0 = real time)  // longest agent-loop pass (diag; reset on read)
    bool _dropAudio = false;
    uint32_t _dropSince = 0;
    bool _awaitingReply = false;
    uint32_t _lastUserSpeech = 0, _lastVoice = 0, _lastActivity = 0, _lastAgentAudio = 0;
    deadline::Timer _toolBusy;  // a tool is running: show "thinking"
    PsString _userTurn, _agentTurn;
    size_t _cueFrom = 0;  // T140: _agentTurn up to here was read for the eyes (autoExpression)
    uint32_t _userTurnTs = 0, _agentTurnTs = 0;

    // Mic path
    bool _gateAllowed = false;
    bool _replyHeld = false;  // half duplex: the AI's reply (+ echo tail) is playing - its edges end / follow a sentence
    bool _vadOpen = false;
    uint8_t _onset = 0, _wakeVotes = 0;
    uint8_t _wakeHistory = 0;  // radio + echo removal: one bit per chunk, wake on AEC_WAKE_VOTES of the last 8
    // echo removal on the DAC loopback (util/EchoCanceller.h): ~5 KB, allocated in PSRAM by begin()
    echo::Canceller* _aec = nullptr;
    uint32_t _aecMaxUs = 0, _aecDoubleTalk = 0;  // diag (reset on read)
    // offline wake word (ESP-SR AFE + WakeNet, audio/WakeWord.h): fed the raw mic + reference while asleep
    WakeWord _wakeWord;
    bool _wordFeeding = false;
    volatile bool _wordTest = false;  // wakeWordTest()
    volatile uint32_t _wordTestUntil = 0;
    // radio echo estimate for waking by voice over music without the loopback (util/EchoWakeGate.h)
    echo::WakeGate _echoGate{echo::WakeGate::Params{RADIO_WAKE_FACTOR, RADIO_WAKE_MIN_LEVEL, ECHO_REVERB_DECAY, 0.003f}};
    deadline::Timer _radioSettle;  // the radio (re)started or the volume changed: relearn its echo first
    vad::NoiseFloor _noise{0.002f, AGENT_VAD_MIN_LEVEL, AGENT_VAD_NOISE_FACTOR,
                           AGENT_VAD_NOISE_RISE_MS / AUDIO_MIC_CHUNK_MS};
    float _threshold = AGENT_VAD_MIN_LEVEL;
    bool _wakeBuffering = false;
    bool _prerollDraining = false;    // the wake-up backlog is going out as fast as the send queue drains
    static constexpr size_t kOutboxReserve = 4;  // send-queue slots kept free for toolResponse / stream end
    static constexpr size_t kMaxBacklog = AUDIO_UPLOAD_RATE * 6;  // at most 6 s behind real time (slow uplink;
                                                                  // 2 s cut the command off a call made while connecting)
    size_t _backlogDropped = 0;      // samples dropped from the backlog during this utterance
    uint32_t _uttTx0 = 0;            // uplink bytes at the start of the utterance
    int _aecMicGain = -1;            // ADC gain step the echo filter was learned at
    uint8_t _wakeVoiced = 0;        // voiced chunks in the wake buffer (added to the sentence when it is sent)
    bool _wakeHeard = false;       // voice in the wake buffer (a tap wake with silence sends nothing)
    bool _wokeByWord = false;      // T124: the wake word woke it (nothing said after it by "ready" = greet the user)
    bool _radioWasSounding = false;   // asleep: the radio (re)started -> relearn its echo before waking
    bool _radioSessionWas = false;    // asleep: the radio stopped / changed station -> its tail is not a voice
    int _wakeVolume = -1;             // speaker volume the radio echo was learned at
    PcmRing _preroll;
    float _agcGain = 1.0f;
    deadline::Timer _followUp;  // after a reply: stream without waiting for an onset
    // per-utterance stats for the [Mic] log
    uint32_t _uttStart = 0, _uttChunks = 0, _uttVoiced = 0;
    float _uttPeak = 0;
    bool _uttFollowUp = false;
    uint8_t _blipChunks = 0;
    float _blipPeak = 0;
    uint32_t _lastBlipLog = 0;
    uint32_t _replyWatchAt = 0;  // speech sent at; cleared by any answer
    bool _heardSinceSend = false;
    // diagnostic recording ("rec" console command / PC app)
    PsVector<int16_t> _rec;
    PsVector<uint8_t> _recFlags;  // per 40-ms chunk: bit0 voice, bit1 sent to Gemini
    size_t _recLen = 0;
    bool _recActive = false;
    uint32_t _recDeadline = 0;
    volatile uint8_t _recRequestSec = 0;
    volatile bool _recRequestPairs = false;
    PsVector<int16_t> _pairRec;  // recref: interleaved mic, reference (16 kHz)
    size_t _pairRecLen = 0;
    bool _pairRecActive = false;

    // Reminders
    // Text turns for the model (reminders, alerts, devices, typed messages). Bounded and short-lived: offline for
    // hours (no API key / no internet) they used to pile up and were all read out one by one on reconnect.
    struct Announcement {
        PsString text;
        uint32_t at;
    };
    static constexpr size_t kMaxAnnouncements = 8;
    static constexpr uint32_t kAnnouncementTtlMs = 15 * 60 * 1000;
    std::vector<Announcement> _announcements;
    void announce(const PsString& text);
    PsString _navSay;  // the next turn: goes before the other announcements, dropped once it is too late
    uint32_t _navSayAt = 0;
    bool _ringing = false;
    uint32_t _ringUntil = 0, _nextChime = 0, _nextSchedulerCheck = 0;

    // Consolidation
    uint32_t _turnsSinceConsolidation = 0;
    uint32_t _consolidatedUntil = 0, _pendingUntil = 0;
    uint8_t _consolidateModel = 0;

    // Token usage (6 x 10-s buckets)
    uint32_t _tokBucket[6] = {};
    uint32_t _tokBucketAt = 0;

    // Shared with other tasks
    std::atomic<uint8_t> _state{AVATAR_BOOT};
    std::atomic<uint32_t> _ledRgb{0};
    std::atomic<bool> _ledOverride{false};
    volatile int _battery = -1;
    volatile bool _batteryCharging = false;  // on USB with a cell fitted (T170)
    uint32_t _nextStatus = 0, _nextInfo = 0, _nextAlerts = 0;

    static void taskEntry(void* self);
    void loop();
    void post(Command c);

    void applySettings(bool initial);
    void handleCommands();
    void handleAsks();
    void handleWebResults();
    void handleToolRequests();
    void handleConnectivity();
    void updatePowerState();
    void handleAudioInput();
    void handleScheduler(uint32_t now);
    void handleSleepAndRestarts(uint32_t now);
    void handleConsolidation(uint32_t now);
    void deliverAnnouncements();
    void updateState(uint32_t now);
    void publishStatus();
    void updateInfo();

    void enterSleep();
    void enterPowerSave();
    void leavePowerSave();

    void handleRadio(uint32_t now, bool busy);
    bool _radioWasOn = false;
    void wake(bool byVoice);
    void startFreshSession(const char* hint);
    void enterHold(uint32_t sec);
    void retryNow();
    void toggleMic();
    void fillDiagnostics(JsonObject out);
    void startApiTest();
    bool searchAvailable() const;
    void handleSearchGate();                                       // expiry / late save of the Search pause
    static void saveSearchState(uint32_t epoch, uint8_t strikes);  // NVS "rt": srchoff, srchn (0 = remove)
    void handleProbeResult(int status, const PsString* report);
    void flushUserTurn();
    void flushAgentTurn(bool interrupted);
    void buildSystemPrompt(PsString& out);
    void sendPreroll();
    void drainPreroll();
    void sendMic(const int16_t* pcm, size_t n);  // AGC + upload
    void updateAgc(float level);
    void beginUtterance(uint32_t now, float level, bool followUp);
    void endUtterance(uint32_t now);
    void noteBlip(uint32_t now, bool voice, float level);
    void checkNoReply(uint32_t now);
    void bargeInNow(uint32_t now);  // the wake word while the AI talks: stop the reply, listen
    void handleDevices(uint32_t now);  // inputs with "notify" -> an announcement
    void handleNavigation(uint32_t now);  // the next turn from Google Maps on the phone -> said (wiki 18)
    void markAnswered() { _replyWatchAt = 0; }
    void startRecording(uint8_t sec);
    void recordPairs(const int16_t* mic, const int16_t* ref, size_t n);
    void recordChunk(const int16_t* pcm, size_t n, bool voice, bool sent);
    void finishRecording();
    uint32_t tokensPerMinute() const;
    void noteActivity() { _lastActivity = millis(); }
    void reportReply();
    // 64-bit µs timer: millis() / 1000 jumped back to 0 after 49.7 days and froze every cool-down and
    // pause that was running (_holdUntil, ModelSelector, search::Gate compare plain seconds)
    static uint32_t monoSec() { return (uint32_t)(esp_timer_get_time() / 1000000LL); }
    /** ms from t to now, 0 if t is later than now (stamped after `now` was sampled). */
    static uint32_t sinceMs(uint32_t now, uint32_t t) { return deadline::elapsed(now, t); }
};
