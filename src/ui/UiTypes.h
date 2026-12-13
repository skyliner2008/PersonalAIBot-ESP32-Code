/**
 * @file UiTypes.h
 * @brief Types shared between the agent and the touch UI
 */

#pragma once

#include <string>
#include <vector>

#include <Arduino.h>
#include <stdint.h>

enum AvatarState : uint8_t {
    AVATAR_BOOT,
    AVATAR_CONNECTING,
    AVATAR_IDLE,
    AVATAR_LISTENING,
    AVATAR_THINKING,
    AVATAR_SPEAKING,
    AVATAR_ERROR,
    AVATAR_SLEEP,
    AVATAR_SETUP  // Wi-Fi / API key missing
};

/** Snapshot the agent publishes for the status bar (copied under a lock). */
struct UiStatus {
    bool wifi = false;
    int rssi = 0;
    int battery = -1;          // -1 = USB / no battery
    bool charging = false;     // battery % shown while on USB (a bolt beside it, T170)
    bool muted = false;
    bool configured = true;    // Wi-Fi + API key present
    uint32_t memories = 0;
    uint16_t reminders = 0;
    uint16_t openTasks = 0;
    uint32_t tokensPerMin = 0;
    char clock[6] = "";
    char radio[160] = "";      // "station - now playing" while the Internet radio is on
    // Weather snapshot for screensaver clock themes
    bool wxValid = false;
    float wxTemp = 0.0f;
    int16_t wxHumidity = 0;
    int16_t wxPm25 = -1;
    int8_t wxCode = 0;
    bool wxIsDay = true;
    char wxCity[48] = "";
    uint16_t priceAlerts = 0;   // T141: stored price alerts
    uint16_t anticWatches = 0;  // T187: active market_anticipation watches
};

/** T141/T187: one alert or watch on the alerts screen (a copy the agent publishes: the UI never touches the scheduler). */
struct UiAlert {
    enum Kind : uint8_t { Reminder, Timer, Price, AnticWatch };
    Kind kind = Reminder;
    uint32_t id = 0;
    uint32_t due = 0;     // reminder / timer: unix epoch; AnticWatch: lastWakeEpoch
    uint8_t repeat = 0;   // sched::Repeat; AnticWatch: checkMinutes
    char label[96] = "";  // reminder text / price alert name / antic watch name
    double target = 0;    // price alert: the price it waits for (RSI alert: the level)
    bool above = true;    // price alert: rises to (true) / falls to; AnticWatch: direct (true) / ai (false)
    char what[64] = "";   // T143: indicator condition ("MACD 4 ชั่วโมง ตัดขึ้น") or AnticWatch symbol
    char sub[64] = "";    // T187: AnticWatch subtitle ("M15 • ทุก 1 นาที • AI (0/4)")
    bool editable = true; // the target can be changed (not on a cross or AnticWatch)
};

/** T187: one recorded market anticipation evaluation from antic_views.json (newest first). */
struct UiAnticView {
    uint32_t epoch = 0;
    char symbol[40] = "";
    char name[48] = "";
    char timeframe[8] = "";
    bool notify = false;
    int8_t bias = 0;        // +1 BUY, -1 SELL, 0 NEUTRAL
    uint8_t confidence = 0; // 0..100
    double price = 0;
    double sl = 0;
    double tp = 0;
    uint8_t status = 0;     // 0 Open, 1 Tp, 2 Sl, 3 Expired, 4 Horizon
    double resultR = 0;     // TP / SL / Expired: in R (1R = the distance to the SL)
    double move = 0;        // Closed (no SL/TP to follow): how far price went after 12 bars, in ATR
    int bars = 0;
    char reason[304] = "";  // T218: as kept (300 bytes; 180 cut the card's Thai reason after ~60 characters)
};

/** T190: a market_anticipation NOTIFY as the pop-up signal card shows it (filled by the web task, the prices as text
 *  the way the board says them). */
struct SignalCardData {
    char name[48] = "";       // "ทองคำ"
    char symbol[32] = "";     // "OANDA:XAUUSD"
    char timeframe[8] = "";   // "M15"
    int8_t bias = 0;          // +1 BUY, -1 SELL
    int8_t confidence = -1;   // %, -1 = not given
    char entry[24] = "", tp[24] = "", sl[24] = "";
    float tpPct = 0, slPct = 0;  // from the entry, in %
    float rr = 0;             // reward : risk
    char summary[300] = "";   // the AI's one-line summary (the system's notes cut off)
    uint32_t epoch = 0;
};

/** T141: a change made on the alerts screen, done by the agent task. */
struct UiAlertEdit {
    enum Op : uint8_t { Remove, Update };
    Op op = Remove;
    UiAlert::Kind kind = UiAlert::Reminder;
    uint32_t id = 0;
    uint32_t due = 0;     // Update reminder: 0 = keep
    uint8_t repeat = 0;
    char label[96] = "";  // Update reminder: "" = keep; Remove AnticWatch: symbol
    double target = 0;    // Update price alert
};

/** T238: the language modes as the language screen shows them (a copy the agent publishes every 250 ms). */
struct UiLiveState {
    enum Mode : uint8_t { None, Interpreter, Meeting, Drill };
    enum Voice : uint8_t { Connecting, Listening, UserTalking, Waiting, Speaking };
    Mode mode = None;
    bool pending = false;       // asked: starts once the assistant's reply is over
    Voice voice = Connecting;   // the interpreter: who is talking now
    char from[12] = "th";       // the interpreter: the speaker's language (the other side after a swap)
    char target[12] = "en";     //   ... and the one it says
    uint32_t seconds = 0;       // since the mode started
    uint32_t chars = 0;         // meeting notes: characters written
    char heard[240] = "";       // the end of what was heard (interpreter / drill: the speaker; meeting: the notes)
    char said[240] = "";        // the interpreter: the end of its translation
    char lessonLang[8] = "";    // a language lesson with the assistant is on ("" = none)
    char lastLesson[8] = "";    // the language learned last (the lesson page's default)
    uint16_t lessonMinutes = 0;
};

/** T238: what the language screen asks for (done by the agent task). */
struct UiLiveCmd {
    enum Op : uint8_t { StartInterpreter, Swap, Stop, StartMeeting };
    Op op = Stop;
    char from[12] = "";
    char target[12] = "";
};

/** T241: one saved meeting on the language screen's list (newest first). */
struct UiMeeting {
    char name[40] = "";      // the file ("20261128-0019.txt")
    char when[24] = "";      // "28/11/2026 00:19"
    uint32_t bytes = 0;
    bool recording = false;  // being written now (not deleted)
};

/** Actions the UI asks the agent to perform (implemented by AgentController). */
class UiHost {
public:
    virtual ~UiHost() = default;
    virtual void uiTap() = 0;           // stop speaking / toggle mic / wake up / retry
    virtual void uiToggleMic() = 0;     // mic shortcut button
    virtual void uiApiTest() = 0;       // API-key self-test (result shown on the face)
    virtual void uiRestart() = 0;       // close the Live session cleanly, save, reboot
    virtual void uiLongPress() = 0;     // fresh session
    virtual void uiNewSession() = 0;
    virtual void uiClearMemory() = 0;   // facts + graph
    virtual void uiClearHistory() = 0;  // episodic log
    virtual void uiSystemInfo(String& out) = 0;
    virtual AvatarState uiState() = 0;
    virtual void uiActivity() {}        // touch on a non-face screen (radio player): delay the power-save clock
    virtual void uiPowerSave() {}       // preview power-save clock screen now
    virtual bool uiHasWakeWord(const char* model) { (void)model; return false; }  // in the model partition (T145)
    /** T141/T187: the alerts (reminders, timers, price alerts, anticipation watches) as last published; returns their version. */
    virtual uint32_t uiAlerts(std::vector<UiAlert>& out) {
        out.clear();
        return 0;
    }
    virtual uint32_t uiAlertsVersion() { return 0; }
    virtual void uiAlertEdit(const UiAlertEdit& e) { (void)e; }
    /** T187: past market anticipation views (newest first) and clearing them. */
    virtual size_t uiAnticViews(std::vector<UiAnticView>& out) {
        out.clear();
        return 0;
    }
    /** T218: changes when the views change - uiAnticViews reads the SD card, so a screen calls it only then. */
    virtual uint32_t uiAnticViewsRev() { return 0; }
    virtual bool uiClearAnticViews() { return false; }
    /** T238: the language screen - the modes' state, its buttons, and a typed request to the assistant (lessons). */
    virtual void uiLiveState(UiLiveState& out) { out = UiLiveState(); }
    virtual void uiLiveCommand(const UiLiveCmd& c) { (void)c; }
    virtual bool uiAsk(const char* text) { (void)text; return false; }
    /** T241: the saved meeting notes (read from the card: call on opening the list, not every frame), one as text
     *  (at most maxBytes; returns the file's size, -1 = cannot read), and deleting one (nullptr = done, else why). */
    virtual size_t uiMeetings(std::vector<UiMeeting>& out) {
        out.clear();
        return 0;
    }
    virtual long uiMeetingText(const char* name, std::string& out, size_t maxBytes) {
        (void)name, (void)maxBytes;
        out.clear();
        return -1;
    }
    virtual const char* uiDeleteMeeting(const char* name) {
        (void)name;
        return "not available";
    }
};
