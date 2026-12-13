/**
 * @file AgentTools.h
 * @brief Function-calling tools of the personal assistant (memory, time, tasks, persona, device)
 * @see wiki/09-Assistant-Profiles-and-Tools.md
 * @see wiki/08-Long-Term-Memory-GraphRAG.md
 *
 * Declarations are sent in every setup message and are billed on every turn,
 * so descriptions are short and in English (cheaper to tokenize than Thai).
 *
 * Tool behaviour depends on the Live model:
 *   gemini-4-live, gemini-3.8-live     -> BLOCKING (silent / background tools NON_BLOCKING + SILENT / WHEN_IDLE);
 *                                         4 Live sends no thinkingConfig = MINIMAL, where BLOCKING is allowed
 *   4 Live Thinking (thinkingLevel low / medium / high), gemini-3.8-live-extended-thinking
 *                                      -> NON_BLOCKING only, no "scheduling" (either is a hard error - T272)
 *   gemini-3.1-flash-live-preview      -> field omitted (sequential calls only)
 */

#pragma once

#include <ArduinoJson.h>
#include <stdint.h>

#include "../memory/EpisodicLog.h"
#include "../util/PsramAlloc.h"
#include "../memory/MemoryStore.h"
#include "Scheduler.h"
#include "TaskList.h"

enum class ToolBehavior : uint8_t { Blocking, NonBlocking, Unspecified };

/** Validated request to change the assistant (all fields optional). */
struct AssistantChange {
    const char* profile = nullptr;      // preset id
    const char* voice = nullptr;        // Gemini voice name
    int personality = -1;               // index in persona::kPersonalities
    int gender = -1;                    // persona::Gender
    const char* agentName = nullptr;
    const char* userName = nullptr;
    int eyeColor = -1;                  // index in persona::kEyeColors
    bool any() const {
        return profile || voice || personality >= 0 || gender >= 0 || agentName || userName || eyeColor >= 0;
    }
};

/** Validated device settings change from configure_device (-1 / false = unchanged). */
struct DeviceChange {
    int micGain = -1;          // ES8311 mic sensitivity 0-7
    int sleepMinutes = -1;     // silence before sleeping (0 = never)
    int clockMinutes = -1;     // asleep this long -> clock face + dim screen (0 = never)
    int dimBrightness = -1;    // brightness % in power save
    bool powerSaveNow = false; // go to sleep after this reply and show the clock right away
    bool any() const {
        return micGain >= 0 || sleepMinutes >= 0 || clockMinutes >= 0 || dimBrightness >= 0 || powerSaveNow;
    }
};

/** T214: language_lesson's arguments (strings never null: "" = not given; -1 = a flag not given). */
struct LessonArgs {
    const char* action = "";
    const char* lang = "";
    const char* text = "";
    const char* reading = "";
    const char* meaning = "";
    const char* items = "";
    const char* level = "";
    int8_t save = -1, correct = -1, on = -1;
};

/** Hardware / app actions the tools can trigger (implemented by the firmware, mocked in tests). */
class DeviceOps {
public:
    virtual ~DeviceOps() = default;
    virtual uint32_t nowEpoch() = 0;                // 0 if the clock is not synced
    virtual bool setLedColor(const char* color) = 0;
    virtual int setVolume(int level) = 0;           // returns the applied level
    virtual int setBrightness(int level) = 0;       // returns the applied level
    virtual int volume() = 0;                       // current speaker volume 0-100
    virtual int brightness() = 0;                   // current screen brightness 5-100
    virtual int micGain() = 0;                      // current mic sensitivity 0-7
    /** Apply a validated change; fills `result` with the new values. */
    virtual void configureDevice(const DeviceChange& change, JsonObject result) = 0;
    virtual void fillStatus(JsonObject out) = 0;    // battery, Wi-Fi, storage, ...
    virtual bool setExpression(const char* emotion) = 0;
    virtual void requestSleep() = 0;                // after the current reply
    virtual void requestMicMute() = 0;              // mic off after the current reply (only the screen turns it on)
    /** The rest-screen clock listens for the wake word (wake mode word / both + a model); else only a tap wakes it. */
    virtual bool clockHearsVoice() { return true; }
    virtual bool stopRadio() = 0;                   // true if the Internet radio was on
    /** Play from the station list: number, name or genre ("" = last station). nullptr = ok, else why not. */
    virtual const char* playRadio(const char* station, JsonObject result) = 0;
    /** Play songs from the SD card: words of a song / artist, "" or "*" = carry on (T122). nullptr = ok. */
    virtual const char* playMusic(const char* query, JsonObject result) = 0;
    virtual bool applyAssistantChange(const AssistantChange& change, JsonObject result) = 0;
    virtual void describeAssistant(JsonObject out) = 0;
    /** The device itself for about_me: firmware version, hardware (no secrets). */
    virtual void describeBoard(JsonObject out) { (void)out; }
    // ---- devices the user wired to the free ports (agent/devices.json, wiki 15) ----
    virtual int deviceCount() { return 0; }  // 0 = the `device` tool is not declared at all
    virtual void listDevices(JsonArray out) { (void)out; }
    /** action "read" / "set" on one device. nullptr = ok, else why not. */
    virtual const char* deviceAction(const char* action, const char* name, JsonVariantConst value, JsonObject result) {
        (void)action, (void)name, (void)value, (void)result;
        return "no devices are configured";
    }
    // ---- the phone app: GPS + Google Maps (wiki 18) ----
    virtual bool phonePaired() { return false; }  // false = the `navigate` tool is not declared at all
    /** action "go" (to = destination) / "stop" / "status" / "where". nullptr = ok, else why not. */
    virtual const char* navigateAction(const char* action, const char* to, JsonObject result) {
        (void)action, (void)to, (void)result;
        return "no phone is paired";
    }
    // ---- T212: Gemini Live Translate / Transcribe sessions in place of the assistant's (AgentLiveModes.cpp) ----
    /** Interpreter mode after this reply: speak `target` (code or name), `from` = the user's language. nullptr = ok. */
    virtual const char* startTranslate(const char* target, const char* from, JsonObject result) {
        (void)target, (void)from, (void)result;
        return "not available on this device";
    }
    /** Meeting notes: "start" (after this reply; `words` = names to spell right), "list", "read" (`id` 1 = latest,
     *  `part` of a long one), "delete" (T241: `id`, -1 = all of them). nullptr = ok, else why not. */
    virtual const char* meetingNotes(const char* action, int id, int part, const char* words, JsonObject result) {
        (void)action, (void)id, (void)part, (void)words, (void)result;
        return "not available on this device";
    }
    // ---- T214: language lessons (AgentLessons.cpp): profile + words on the device, the drill on transcribe-live ----
    virtual const char* languageLesson(const LessonArgs& a, JsonObject result) {
        (void)a, (void)result;
        return "not available on this device";
    }
    // ---- T248: the screen and every setting (the console's `config` / `set` - the same checks as ESP32-AI Studio) ----
    /** What the screen shows now: "showing" + details (the user said "close the window": is one open?). */
    virtual void screenStatus(JsonObject out) { out["showing"] = "unknown"; }
    /** action "close" (back to the home face) or "open" (target "settings" / "radio" / "language" / "home").
     *  nullptr = done (the screen changes within a frame), else why not. */
    virtual const char* screenAction(const char* action, const char* target, JsonObject result) {
        (void)action, (void)target, (void)result;
        return "not available on this device";
    }
    /** Every setting by its console name, with what each takes - no Wi-Fi password / API key. */
    virtual void readSettings(JsonObject out) { (void)out; }
    /** One setting by its console name. nullptr = done, else why not (unknown name, a secret, a bad value). */
    virtual const char* writeSetting(const char* field, const char* value, JsonObject result) {
        (void)field, (void)value, (void)result;
        return "not available on this device";
    }
    /** How the user turns the mic back on after mute_microphone (the screen's button, or a key). */
    virtual const char* micOnHint() { return "only the mic button on the screen turns it back on"; }
};

class AgentTools {
public:
    AgentTools(ltm::MemoryStore& memory, ltm::EpisodicLog& episodes, sched::Scheduler& scheduler,
               todo::TaskList& tasks, DeviceOps& device, int32_t utcOffsetSec);

    /**
     * Append {"googleSearch":{}} (optional) and {"functionDeclarations":[...]} to `tools`.
     * `expandBox` (console `tools` / PC Studio's tester): the boxed tools as full declarations, no use_tool.
     */
    void addDeclarations(JsonArray tools, ToolBehavior behavior, bool googleSearch, bool expandBox = false) const;

    /**
     * T209 toolbox: rarely used tools are not declared one by one (~160 bytes of JSON each, billed every turn) but
     * listed as one line each in the description of kBoxTool; the model calls use_tool {name, args (JSON string)}.
     */
    static constexpr const char* kBoxTool = "use_tool";
    /** 0 = no such tool now, 1 = declared, 2 = boxed (`line` gets its catalog line, starting "\n- "). */
    int findTool(const char* name, PsString* line = nullptr) const;
    /**
     * A use_tool call's args -> `call` {"name": boxed tool, "args": {...}} to run like a direct call.
     * nullptr = ok, else the error to answer with (unknown / not boxed / args not a JSON object).
     */
    const char* unbox(JsonObjectConst args, JsonObject call) const;
    /** A boxed call failed: add the tool's line as "usage" so the model can fix its arguments. */
    void boxUsage(const char* name, JsonObject response) const;

    /** Optional tool pack: finance (TradingView analysis / scan / calendar / alerts). */
    void setFinancePack(bool finance) { _finance = finance; }
    /** Optional tool: water level / rain / storms from ThaiWater (T100). */
    void setWaterPack(bool water) { _water = water; }
    /** The live session's setup offered googleSearch (set with every setup; about_me reports it). */
    void setSearchOffered(bool offered) { _searchOffered = offered; }

    /**
     * Run one function call. Fills `response` with {"result": {...}} or {"error": "..."}.
     * The caller adds responseScheduling() next to it.
     */
    bool execute(const char* name, JsonObjectConst args, JsonObject response);

    /** Tools that should never interrupt speech (declared NON_BLOCKING where allowed). */
    static bool isSilentTool(const char* name);

    /**
     * Internet lookups that take seconds (weather, news, quotes, water, ...): on gemini-3.8-live declared NON_BLOCKING,
     * so the model says "let me check" and keeps the conversation going instead of waiting in silence (T110 - BLOCKING
     * left 2-10 s of dead air per question). Quick ones (calculate, notes, alerts) and memory stay BLOCKING: an answer
     * about the user must wait for recall_memory (T019).
     */
    static bool isBackgroundTool(const char* name);

    /**
     * FunctionResponse "scheduling" for a call of `name` declared with `behavior` (nullptr = leave it out).
     * It belongs NEXT TO "response", not inside it: inside, the server read it as part of the result and
     * used the default WHEN_IDLE - set_expression called beside get_weather made gemini-3.8-live say the
     * whole answer a second time once it was done (T071). Only NON_BLOCKING calls take it: BLOCKING
     * ignores it and the extended-thinking model does not support it. Background tools get WHEN_IDLE: the
     * result waits for the "let me check" to finish, then the model tells it.
     */
    static const char* responseScheduling(const char* name, ToolBehavior behavior);

    uint32_t memoryWrites() const { return _memoryWrites; }

    static const char* const kLedColors[];

private:
    ltm::MemoryStore& _memory;
    ltm::EpisodicLog& _episodes;
    sched::Scheduler& _scheduler;
    todo::TaskList& _tasks;
    DeviceOps& _device;
    int32_t _utcOffset;
    bool _finance = true;
    bool _water = true;
    bool _searchOffered = false;  // the session's setup offered googleSearch (about_me reports it)
    uint32_t _memoryWrites = 0;

    using Handler = bool (AgentTools::*)(JsonObjectConst, JsonObject, const char*&);
    struct Entry {
        const char* name;
        Handler fn;
    };
    static const Entry kHandlers[];

    bool saveMemory(JsonObjectConst a, JsonObject r, const char*& e);
    bool saveRelation(JsonObjectConst a, JsonObject r, const char*& e);
    bool recallMemory(JsonObjectConst a, JsonObject r, const char*& e);
    bool forgetMemory(JsonObjectConst a, JsonObject r, const char*& e);
    bool recallConversation(JsonObjectConst a, JsonObject r, const char*& e);
    bool setTimer(JsonObjectConst a, JsonObject r, const char*& e);
    bool setReminder(JsonObjectConst a, JsonObject r, const char*& e);
    bool listReminders(JsonObjectConst a, JsonObject r, const char*& e);
    bool cancelReminder(JsonObjectConst a, JsonObject r, const char*& e);
    bool addTask(JsonObjectConst a, JsonObject r, const char*& e);
    bool listTasks(JsonObjectConst a, JsonObject r, const char*& e);
    bool updateTask(JsonObjectConst a, JsonObject r, const char*& e);
    bool deviceStatus(JsonObjectConst a, JsonObject r, const char*& e);
    bool setExpression(JsonObjectConst a, JsonObject r, const char*& e);
    bool configureAssistant(JsonObjectConst a, JsonObject r, const char*& e);
    bool listAssistantOptions(JsonObjectConst a, JsonObject r, const char*& e);
    bool setVolume(JsonObjectConst a, JsonObject r, const char*& e);
    bool setBrightness(JsonObjectConst a, JsonObject r, const char*& e);
    bool configureDevice(JsonObjectConst a, JsonObject r, const char*& e);
    bool controlLed(JsonObjectConst a, JsonObject r, const char*& e);
    bool goToSleep(JsonObjectConst a, JsonObject r, const char*& e);
    bool muteMicrophone(JsonObjectConst a, JsonObject r, const char*& e);
    bool restScreen(JsonObjectConst a, JsonObject r, const char*& e);
    bool screen(JsonObjectConst a, JsonObject r, const char*& e);    // T248
    bool settings(JsonObjectConst a, JsonObject r, const char*& e);  // T248
    bool stopRadio(JsonObjectConst a, JsonObject r, const char*& e);
    bool device(JsonObjectConst a, JsonObject r, const char*& e);
    bool navigate(JsonObjectConst a, JsonObject r, const char*& e);
    bool liveTranslate(JsonObjectConst a, JsonObject r, const char*& e);  // T212
    bool meetingNotes(JsonObjectConst a, JsonObject r, const char*& e);   // T212
    bool languageLesson(JsonObjectConst a, JsonObject r, const char*& e); // T214
    bool playRadio(JsonObjectConst a, JsonObject r, const char*& e);
    bool aboutMe(JsonObjectConst a, JsonObject r, const char*& e);
};
