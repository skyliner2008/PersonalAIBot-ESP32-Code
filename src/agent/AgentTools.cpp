/**
 * @file AgentTools.cpp
 * @brief Tool declarations and dispatch for the Gemini Live personal assistant
 */

#include "AgentTools.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "../ui/Emotion.h"
#include "../util/JsonAlloc.h"
#include "../util/PsramAlloc.h"
#include "../util/TimeFmt.h"
#include "Personas.h"
#include "SmartHome.h"

namespace {

struct Param {
    const char* name;
    const char* type;  // Gemini Schema type names
    const char* description;
    bool required;
    const char* const* enumValues;  // nullptr-terminated (STRING only)
};

const char* const kCategories[] = {"profile", "preference", "person", "event", "task", "knowledge", "other", nullptr};
const char* const kRepeats[] = {"none", "daily", "weekdays", "weekly", nullptr};
const char* const kTaskActions[] = {"done", "undone", "delete", "rename", nullptr};
const char* const kOptionKinds[] = {"profiles", "voices", "personalities", "eye_colors", nullptr};
const char* const kGenders[] = {"female", "male", "neutral", nullptr};

/**
 * about_me reads the abilities from the declarations themselves (no list kept by hand): while it runs,
 * addDeclarations() fills this collector too - group() opens a section, declare() adds each tool to it.
 * A tool added to addDeclarations() is in about_me with nothing else to update.
 */
struct AbilityCollector {
    JsonArray groups;
    JsonArray current;
};
AbilityCollector* gAbilities = nullptr;

void group(const char* label) {
    if (!gAbilities) return;
    JsonObject g = gAbilities->groups.add<JsonObject>();
    g["group"] = label;
    gAbilities->current = g["tools"].to<JsonArray>();
}

/** The first sentence of a description ("Start a countdown timer (rings on the device)." -> whole). */
void addAbility(const char* name, const char* description) {
    if (!gAbilities || gAbilities->current.isNull() || strcmp(name, "about_me") == 0 ||
        strcmp(name, AgentTools::kBoxTool) == 0) {
        return;  // use_tool is how the boxed tools are called, not an ability of its own
    }
    char what[200];
    const char* end = strstr(description, ". ");
    size_t n = end ? (size_t)(end - description) : strlen(description);
    if (n >= sizeof(what)) n = sizeof(what) - 1;
    memcpy(what, description, n);
    what[n] = '\0';
    JsonObject t = gAbilities->current.add<JsonObject>();
    t["name"] = name;
    t["does"] = (const char*)what;  // const char*: ArduinoJson copies it (a char array would be kept by pointer)
}

void noteLookup(const char* name, int kind, const char* description, const Param* params, size_t count);

void declare(JsonArray decls, ToolBehavior behavior, const char* name, const char* description,
             const Param* params = nullptr, size_t count = 0) {
    noteLookup(name, 1, description, params, count);  // a boxed tool noted itself first (box() -> found = 2)
    addAbility(name, description);
    JsonObject f = decls.add<JsonObject>();
    f["name"] = name;
    f["description"] = description;
    if (behavior == ToolBehavior::Blocking) {
        const bool async = AgentTools::isSilentTool(name) || AgentTools::isBackgroundTool(name);
        f["behavior"] = async ? "NON_BLOCKING" : "BLOCKING";
    } else if (behavior == ToolBehavior::NonBlocking) {
        f["behavior"] = "NON_BLOCKING";
    }
    if (count == 0) return;

    JsonObject schema = f["parameters"].to<JsonObject>();
    schema["type"] = "OBJECT";
    JsonObject props = schema["properties"].to<JsonObject>();
    JsonArray required;
    for (size_t i = 0; i < count; i++) {
        const Param& p = params[i];
        JsonObject s = props[p.name].to<JsonObject>();
        s["type"] = p.type;
        if (p.description) s["description"] = p.description;
        if (p.enumValues) {
            JsonArray e = s["enum"].to<JsonArray>();
            for (const char* const* v = p.enumValues; *v; v++) e.add(*v);
        }
        if (p.required) {
            if (required.isNull()) required = schema["required"].to<JsonArray>();
            required.add(p.name);
        }
    }
}

/**
 * T209 toolbox. A declared tool costs ~160 bytes of JSON scaffolding on top of its words, billed every turn; a
 * boxed one is a line in use_tool's description instead, rendered from the same Param table:
 *   name(arg, opt?, num#, pick=a|b): description
 * box() replaces declare() for a tool - nothing else changes (its handler / web job runs as before). The
 * arguments' descriptions only go to the model as "usage" when a boxed call fails.
 */
struct BoxState {
    PsString* catalog = nullptr;  // addDeclarations(): the lines of use_tool's description
    bool expand = false;          // console `tools` (PC Studio's tester): boxed tools as full declarations
    const char* find = nullptr;   // lookup: is this tool declared / boxed, and its line
    int found = 0;                // 0 unknown, 1 declared, 2 boxed
    PsString* line = nullptr;
};
BoxState* gBox = nullptr;

/** `details`: + each argument's description (the "usage" of a failed call; the catalog leaves them out). */
void renderBoxLine(PsString& out, const char* name, const char* description, const Param* params, size_t count,
                   bool details) {
    out += "\n- ";
    out += name;
    out += '(';
    for (size_t i = 0; i < count; i++) {
        const Param& p = params[i];
        if (i) out += ", ";
        out += p.name;
        if (!strcmp(p.type, "INTEGER") || !strcmp(p.type, "NUMBER")) out += '#';
        if (!strcmp(p.type, "BOOLEAN")) out += "=true|false";
        if (p.enumValues) {
            out += '=';
            for (const char* const* v = p.enumValues; *v; v++) {
                if (v != p.enumValues) out += '|';
                out += *v;
            }
        }
        if (!p.required) out += '?';
    }
    out += "): ";
    out += description;
    bool open = false;
    for (size_t i = 0; details && i < count; i++) {
        if (!params[i].description) continue;
        out += open ? " | " : " [";
        open = true;
        out += params[i].name;
        out += ": ";
        out += params[i].description;
    }
    if (open) out += ']';
}

void noteLookup(const char* name, int kind, const char* description, const Param* params, size_t count) {
    if (!gBox || !gBox->find || gBox->found || strcmp(gBox->find, name) != 0) return;
    gBox->found = kind;
    if (kind == 2 && gBox->line) renderBoxLine(*gBox->line, name, description, params, count, true);
}

/** A rarely used tool: one line in use_tool's description instead of its own declaration. */
void box(JsonArray decls, ToolBehavior behavior, const char* name, const char* description,
         const Param* params = nullptr, size_t count = 0) {
    noteLookup(name, 2, description, params, count);
    if (gBox && gBox->expand) {
        declare(decls, behavior, name, description, params, count);
        if (decls.size()) decls[decls.size() - 1]["boxed"] = true;  // console `tools`: what the model sees in use_tool
        return;
    }
    addAbility(name, description);
    if (gBox && gBox->catalog) renderBoxLine(*gBox->catalog, name, description, params, count, false);
}

/**
 * use_tool's args when they are not strict JSON (3.8 Live once sent convert_units' args that way, and the model
 * needed a second turn after the error): {'a':1} quotes, or "value=3, from=rai, to=sqm" / "city: Tokyo" pairs.
 */
bool parseLooseArgs(const char* s, JsonObject out) {
    PsString t(s);
    if (t.find('\'') != PsString::npos && t.find('"') == PsString::npos) {  // {'value': 3}
        PsString q(t);
        for (char& c : q) {
            if (c == '\'') c = '"';
        }
        JsonDocument parsed(JsonPsramAllocator::instance());
        if (!deserializeJson(parsed, q.c_str()) && parsed.is<JsonObject>()) return out.set(parsed.as<JsonObjectConst>());
    }
    auto trim = [](PsString& v) {
        size_t a = 0, b = v.size();
        while (a < b && strchr(" \t\r\n\"'{}()", v[a])) a++;
        while (b > a && strchr(" \t\r\n\"'{}()", v[b - 1])) b--;
        v = v.substr(a, b - a);
    };
    size_t pos = 0, pairs = 0;
    while (pos <= t.size()) {
        size_t end = t.find_first_of(",;\n", pos);
        if (end == PsString::npos) end = t.size();
        PsString piece = t.substr(pos, end - pos);
        pos = end + 1;
        trim(piece);
        if (piece.empty()) continue;
        const size_t sep = piece.find_first_of("=:");
        if (sep == PsString::npos || sep == 0) return false;
        PsString key = piece.substr(0, sep), value = piece.substr(sep + 1);
        trim(key);
        trim(value);
        for (char c : key) {
            if (!isalnum((unsigned char)c) && c != '_') return false;
        }
        if (key.empty()) return false;
        char* stop = nullptr;
        const double num = strtod(value.c_str(), &stop);
        if (!value.empty() && stop && *stop == '\0') {
            if (num == (double)(long long)num && value.find('.') == PsString::npos) out[key.c_str()] = (long long)num;
            else out[key.c_str()] = num;
        } else if (value == "true" || value == "false") {
            out[key.c_str()] = value == "true";
        } else {
            out[key.c_str()] = value.c_str();
        }
        pairs++;
    }
    return pairs > 0;
}

int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

void writeRecord(JsonObject o, const ltm::Record& r, int32_t off, bool viaGraph) {
    char date[16];
    timefmt::formatDate(r.updated, off, date, sizeof(date));
    o["id"] = r.id;
    o["type"] = r.kind == ltm::Kind::Fact ? "fact" : "relation";
    o["category"] = ltm::categoryName(r.category);
    o["content"] = r.text.c_str();
    o["importance"] = r.importance;
    o["saved"] = date;
    if (viaGraph) o["via"] = "knowledge_graph";
}

void writeWhen(JsonObject o, const char* key, uint32_t t, int32_t off) {
    char buf[24];
    timefmt::formatDateTime(t, off, buf, sizeof(buf));
    o[key] = buf;
}

}  // namespace

const char* const AgentTools::kLedColors[] = {"red",    "green",  "blue", "white", "yellow",
                                              "purple", "orange", "off",  "auto",  nullptr};

const AgentTools::Entry AgentTools::kHandlers[] = {
    {"save_memory", &AgentTools::saveMemory},
    {"save_relation", &AgentTools::saveRelation},
    {"recall_memory", &AgentTools::recallMemory},
    {"forget_memory", &AgentTools::forgetMemory},
    {"recall_conversation", &AgentTools::recallConversation},
    {"set_timer", &AgentTools::setTimer},
    {"set_reminder", &AgentTools::setReminder},
    {"list_reminders", &AgentTools::listReminders},
    {"cancel_reminder", &AgentTools::cancelReminder},
    {"add_task", &AgentTools::addTask},
    {"list_tasks", &AgentTools::listTasks},
    {"update_task", &AgentTools::updateTask},
    {"get_device_status", &AgentTools::deviceStatus},
    {"set_expression", &AgentTools::setExpression},
    {"configure_assistant", &AgentTools::configureAssistant},
    {"list_assistant_options", &AgentTools::listAssistantOptions},
    {"set_volume", &AgentTools::setVolume},
    {"set_brightness", &AgentTools::setBrightness},
    {"configure_device", &AgentTools::configureDevice},
    {"control_led", &AgentTools::controlLed},
    {"go_to_sleep", &AgentTools::goToSleep},
    {"mute_microphone", &AgentTools::muteMicrophone},
    {"rest_screen", &AgentTools::restScreen},
    {"screen", &AgentTools::screen},      // T248
    {"settings", &AgentTools::settings},  // T248
    {"stop_radio", &AgentTools::stopRadio},
    {"play_radio", &AgentTools::playRadio},
    {"device", &AgentTools::device},
    {"navigate", &AgentTools::navigate},
    {"live_translate", &AgentTools::liveTranslate},
    {"meeting_notes", &AgentTools::meetingNotes},
    {"language_lesson", &AgentTools::languageLesson},
    {"about_me", &AgentTools::aboutMe},
    {nullptr, nullptr},
};

AgentTools::AgentTools(ltm::MemoryStore& memory, ltm::EpisodicLog& episodes, sched::Scheduler& scheduler,
                       todo::TaskList& tasks, DeviceOps& device, int32_t utcOffsetSec)
    : _memory(memory), _episodes(episodes), _scheduler(scheduler), _tasks(tasks), _device(device),
      _utcOffset(utcOffsetSec) {}

bool AgentTools::isSilentTool(const char* name) { return name && strcmp(name, "set_expression") == 0; }

bool AgentTools::isBackgroundTool(const char* name) {
    static const char* const kBackground[] = {"get_weather",      "get_oil_price",   "get_market_quote", "convert_currency",
                                              "get_news",         "search_knowledge", "get_location",    "market_overview",
                                              "market_analysis",  "market_scan",     "economic_calendar", "water",
                                              "market_chart",     "market_sentiment", "market_anticipation",
                                              "smart_home",  // T254: the Tuya cloud, 1-3 s
                                              kBoxTool};  // T209: answered when idle - a boxed tool may be a lookup
    if (!name) return false;
    for (const char* t : kBackground) {
        if (!strcmp(name, t)) return true;
    }
    return false;
}

// Blocking = gemini-3.8-live, where the silent and background tools are declared NON_BLOCKING (see declare())
const char* AgentTools::responseScheduling(const char* name, ToolBehavior behavior) {
    if (behavior != ToolBehavior::Blocking) return nullptr;
    return isSilentTool(name) ? "SILENT" : isBackgroundTool(name) ? "WHEN_IDLE" : nullptr;
}

// ============================================================
// Declarations (keep descriptions short: they are billed every turn)
// ============================================================

void AgentTools::addDeclarations(JsonArray tools, ToolBehavior b, bool googleSearch, bool expandBox) const {
    if (googleSearch) tools.add<JsonObject>()["googleSearch"].to<JsonObject>();
    JsonArray d = tools.add<JsonObject>()["functionDeclarations"].to<JsonArray>();
    // T209: box() writes the boxed tools' lines here (a lookup - findTool() - brings its own state)
    PsString catalog;
    BoxState local;
    const bool own = gBox == nullptr;
    if (own) {
        local.expand = expandBox;
        gBox = &local;
    }
    if (!gBox->expand) gBox->catalog = &catalog;

    // group(): the sections about_me presents (a new tool joins the section it is declared in)
    declare(d, b, "about_me",
            "Your identity and everything you can do now, read from your real tools. Call before introducing "
            "yourself or saying whether you can do something.");

    // ---- Long-term memory ----
    group("long-term memory");
    static const Param save[] = {
        {"content", "STRING", "One self-contained sentence, third person, user's language (e.g. 'ผู้ใช้แพ้กุ้ง').", true, nullptr},
        {"category", "STRING", nullptr, false, kCategories},
        {"importance", "INTEGER", "1-5 (5 = essential: name, allergies, family).", false, nullptr},
    };
    declare(d, b, "save_memory",
            "Save a durable fact about the user (personal details, preferences, people, pets, plans, "
            "things to remember) the user clearly said. Call as soon as you learn it.", save, 3);
    static const Param rel[] = {
        {"subject", "STRING", nullptr, true, nullptr},
        {"relation", "STRING", "Short verb phrase, e.g. 'มีสุนัขชื่อ'.", true, nullptr},
        {"object", "STRING", nullptr, true, nullptr},
    };
    declare(d, b, "save_relation", "Save a relationship between two entities in the knowledge graph.", rel, 3);
    static const Param recall[] = {
        {"query", "STRING", "Short keywords incl. names; retry with synonyms if nothing found.", true, nullptr},
        {"limit", "INTEGER", "1-10, default 5.", false, nullptr},
    };
    declare(d, b, "recall_memory",
            "Search long-term memory. Call BEFORE answering anything about the user, their past, "
            "people, preferences or plans.", recall, 2);
    static const Param forget[] = {{"memory_id", "INTEGER", "Id from recall_memory.", true, nullptr}};
    declare(d, b, "forget_memory", "Delete a wrong or unwanted memory.", forget, 1);
    static const Param conv[] = {
        {"query", "STRING", "Keywords; empty = latest exchanges.", false, nullptr},
        {"days_back", "INTEGER", "1-90, default 7.", false, nullptr},
    };
    declare(d, b, "recall_conversation", "Search the log of earlier conversations.", conv, 2);

    // ---- Time ----
    group("timers and reminders");
    static const Param timer[] = {
        {"minutes", "INTEGER", nullptr, false, nullptr},
        {"seconds", "INTEGER", nullptr, false, nullptr},
        {"label", "STRING", "What the timer is for.", false, nullptr},
    };
    declare(d, b, "set_timer", "Start a countdown timer (rings on the device).", timer, 3);
    static const Param remind[] = {
        {"when", "STRING", "'YYYY-MM-DD HH:MM', 'HH:MM' (next occurrence) or 'tomorrow HH:MM', local time.", true, nullptr},
        {"label", "STRING", "What to remind.", true, nullptr},
        {"repeat", "STRING", nullptr, false, kRepeats},
        // T211 (P4's T160): the app's automation_manage_schedule
        {"ai_task", "STRING", "A job for you at that time instead of ringing (e.g. 'สรุปตลาดหุ้นไทย'): the device "
                              "wakes you to do it and tell the user.", false, nullptr},
    };
    declare(d, b, "set_reminder", "Create a reminder/alarm at a clock time. Get the date first if unsure.", remind, 4);
    declare(d, b, "list_reminders", "List pending timers and reminders.");
    static const Param cancel[] = {
        {"id", "INTEGER", nullptr, false, nullptr},
        {"all", "BOOLEAN", "Cancel everything.", false, nullptr},
    };
    declare(d, b, "cancel_reminder", "Cancel a timer/reminder.", cancel, 2);

    // ---- Tasks ----
    group("to-do list");
    static const Param addt[] = {
        {"title", "STRING", nullptr, true, nullptr},
        {"priority", "INTEGER", "1 high, 2 normal, 3 low.", false, nullptr},
        {"due", "STRING", "Optional 'YYYY-MM-DD HH:MM'.", false, nullptr},
    };
    declare(d, b, "add_task", "Add an item to the user's to-do list.", addt, 3);
    static const Param listt[] = {{"include_done", "BOOLEAN", nullptr, false, nullptr}};
    declare(d, b, "list_tasks", "List to-do items.", listt, 1);
    static const Param upd[] = {
        {"id", "INTEGER", nullptr, true, nullptr},
        {"action", "STRING", nullptr, true, kTaskActions},
        {"title", "STRING", "New title for rename.", false, nullptr},
    };
    declare(d, b, "update_task", "Complete, reopen, delete or rename a to-do item.", upd, 3);

    // ---- Assistant & device ----
    group("yourself, the screen, sound and radio");
    declare(d, b, "get_device_status",
            "Current date/time, battery, Wi-Fi, volume, assistant settings, memory/reminder/task counts.");
    // T140: set_expression is not declared any more - 3.8 Live wrote the call as text and said it out loud
    // ("set_expression{emotion:thinking}", spoken audio cannot be taken back); the eyes follow the reply's words
    // (util/EmotionCue.h). The handler stays for the console "expr" command.
    static const Param cfg[] = {
        {"profile", "STRING", "Preset id from list_assistant_options.", false, nullptr},
        {"voice", "STRING", "Gemini voice name.", false, nullptr},
        {"personality", "STRING", "Personality id.", false, nullptr},
        {"gender", "STRING", nullptr, false, kGenders},
        {"agent_name", "STRING", "Your new name.", false, nullptr},
        {"user_name", "STRING", "What to call the user.", false, nullptr},
        {"eye_color", "STRING", nullptr, false, nullptr},
    };
    box(d, b, "configure_assistant",
            "Change your profile, voice, personality, gender, name, the user's name or eye color. "
            "Voice/personality changes apply after this reply.", cfg, 7);
    static const Param opts[] = {{"kind", "STRING", nullptr, true, kOptionKinds}};
    box(d, b, "list_assistant_options", "List available profiles, voices, personalities or eye colors.", opts, 1);
    static const Param vol[] = {
        {"level", "INTEGER", "Target 0-100 (e.g. 70 for 70%).", false, nullptr},
        {"change", "INTEGER", "Relative +/- (e.g. +10 / -10).", false, nullptr},
    };
    declare(d, b, "set_volume", "Radio volume: target level or adjust up/down.", vol, 2);
    static const Param bri[] = {
        {"level", "INTEGER", "Target 5-100.", false, nullptr},
        {"change", "INTEGER", "Relative +/- (e.g. +15 / -15).", false, nullptr},
    };
    declare(d, b, "set_brightness", "Screen brightness: target level or adjust up/down.", bri, 2);
    static const Param dev[] = {
        {"mic_sensitivity", "INTEGER", "0-7, default 5.", false, nullptr},
        {"mic_change", "INTEGER", "+1 / -1.", false, nullptr},
        {"sleep_minutes", "INTEGER", "Silence before sleeping, 0 = never.", false, nullptr},
        {"clock_minutes", "INTEGER", "Asleep this long -> dim clock, 0 = never.", false, nullptr},
        {"dim_brightness", "INTEGER", "Clock-mode brightness %, 1-60.", false, nullptr},
    };
    box(d, b, "configure_device",
            "Mic sensitivity, auto-sleep time, clock-mode delay and dim level.", dev, 5);
    declare(d, b, "rest_screen",
            "Rest the screen now (พักหน้าจอ / clock mode): dim clock after this reply until the user speaks or taps.");
    // T248 (the user, Spotpear 1.54: "it said the window was closed, it was not") - what is on the screen, closing it,
    // opening settings; and every setting the console / Studio can change (not the Wi-Fi password / API key)
    static const char* const kScreenActions[] = {"status", "close", "open", nullptr};
    static const char* const kScreenTargets[] = {"settings", "radio", "language", nullptr};
    static const Param scr[] = {
        {"action", "STRING", "status = what it shows now (check before saying a window is open or closed)", true,
         kScreenActions},
        {"target", "STRING", "open: settings (the settings window) / radio (player) / language (translation etc.)", false,
         kScreenTargets},
    };
    box(d, b, "screen", "What the screen shows; close it (home face) or open a window. Check before saying it is.", scr, 2);
    static const char* const kSettingsActions[] = {"get", "set", nullptr};
    static const Param stg[] = {
        {"action", "STRING", "get = every setting, its value and what it takes; set = change one", true, kSettingsActions},
        {"field", "STRING", "set: a name from get (e.g. aivolume, brightness, wakeword, facetheme, sleep)", false, nullptr},
        {"value", "STRING", "set: the new value as get describes it", false, nullptr},
    };
    box(d, b, "settings", "Read / change any setting (not Wi-Fi, API key).", stg, 3);
    static const Param led[] = {{"color", "STRING", nullptr, true, kLedColors}};
    box(d, b, "control_led", "Set the RGB LED ('auto' = status colors).", led, 1);
    declare(d, b, "go_to_sleep", "Stop listening and sleep after this reply (user said goodbye / good night).");
    static const Param radio[] = {
        {"station", "STRING", "Number, name or genre the user asked for. Omit = the last station played.", false, nullptr},
        {"music", "STRING", "SD-card songs: song/artist words, 'next' (change song), 'prev', 'random' or '*'.", false,
         nullptr},
    };
    declare(d, b, "play_radio", "Play a radio-list station (in your instructions) or SD-card songs. Name it, then stay quiet.",
            radio, 2);
    declare(d, b, "stop_radio", "Turn the radio off (and close its screen).");
    declare(d, b, "mute_microphone",
            "Mic OFF after this reply. Only the screen mic button turns it back on: tell the user.");
    // T212: Gemini 3.5 Live Translate / Transcribe Live - sessions of their own in place of yours, both in the toolbox
    static const Param ltp[] = {
        {"target", "STRING", "Language to speak out: code or name, e.g. en, ja, zh, ko, 'ญี่ปุ่น'.", true, nullptr},
        {"from", "STRING", "The user's language, default th (a tap on the screen swaps the two).", false, nullptr},
    };
    box(d, b, "live_translate",
        "Translation mode: from the next sentence the device says everything it hears in the other language, until "
        "'หยุดแปล'. Tell the user how to stop first.", ltp, 2);
    static const char* const kMeetActions[] = {"start", "list", "read", "delete", nullptr};
    static const Param mtp[] = {
        {"action", "STRING", "start = write down everything said until 'จบการประชุม' or a tap; list / read the saved "
                             "ones (read, then summarise); delete = when the user asks to.", true, kMeetActions},
        {"id", "INTEGER", "1 = the latest (list number).", false, nullptr},
        {"part", "INTEGER", "read: 2, 3... of a long one.", false, nullptr},
        {"words", "STRING", "start: names / terms to spell right, comma-separated.", false, nullptr},
        {"all", "BOOLEAN", "delete: every saved meeting.", false, nullptr},
    };
    // T241: delete - the user asked the AI to and it had no way (+33 bytes billed every turn: the words kept short)
    box(d, b, "meeting_notes",
        "Meeting/lecture/dictation notes: live captions on screen, saved on device; delete only if asked", mtp, 5);
    // T214: a language tutor - the learner's words + schedule on the device; the drill scored by transcribe-live
    static const char* const kLessonActions[] = {"start", "show", "review", "drill", "listen", "progress", "stop", nullptr};
    static const Param lsp[] = {
        {"action", "STRING", "start first (gives your teaching rules + the words due), show = a new word/sentence on the "
                             "screen BEFORE you say it (save=true keeps it), review = after quizzing a word, drill = pronunciation scored "
                             "by the device, listen on = hide your captions, progress, stop.", true, kLessonActions},
        {"lang", "STRING", "start: the language learned, code or name (omit = the one learned last).", false, nullptr},
        {"text", "STRING", "The word / sentence in its own script.", false, nullptr},
        {"reading", "STRING", "Romanization (romaji, pinyin ...).", false, nullptr},
        {"meaning", "STRING", "In Thai.", false, nullptr},
        {"save", "BOOLEAN", nullptr, false, nullptr},
        {"correct", "BOOLEAN", nullptr, false, nullptr},
        {"items", "STRING", "drill: 3-8 lines 'text | reading | meaning'.", false, nullptr},
        {"on", "BOOLEAN", nullptr, false, nullptr},
        {"level", "STRING", "A1-C2, after a placement chat.", false, nullptr},
    };
    box(d, b, "language_lesson", "Teach a foreign language (สอน/ฝึก/ติวภาษา): lessons, word review, pronunciation drill.",
        lsp, 10);
    group("connected hardware, car and phone");  // left out of about_me when none of them is declared
    if (_device.deviceCount() > 0) {  // only with devices wired up (agent/devices.json): no cost otherwise
        static const char* const kDeviceActions[] = {"list", "read", "set", nullptr};
        static const Param devp[] = {
            {"action", "STRING", nullptr, true, kDeviceActions},
            {"name", "STRING", "Device name from your instructions.", false, nullptr},
            {"value", "STRING", "set: on/off, or 0-100 for a dimmer.", false, nullptr},
        };
        declare(d, b, "device", "Read or switch the devices wired to the board (relay, dimmer, sensor).", devp, 3);
    }
    if (_device.phonePaired()) {  // only once the phone app was paired over USB: no cost otherwise
        static const char* const kNavActions[] = {"go", "stop", "status", "where", nullptr};
        static const Param navp[] = {
            {"action", "STRING", nullptr, true, kNavActions},
            {"to", "STRING", "go: destination as the user said it.", false, nullptr},
        };
        declare(d, b, "navigate",
                "Google Maps on the user's phone: go / stop, next turn + arrival (status), current place (where).",
                navp, 2);
    }
    if (smarthome::configured()) {  // T254/T270: Smart Life (Tuya) devices - switches, lights, IR AC/remotes, plugs
        static const char* const kShActions[] = {"list", "set", "read", "status", nullptr};
        static const Param shp[] = {
            {"action", "STRING", "list returns each device's type, capabilities (`can`) and state; read inspects live state/IR keys.",
             true, kShActions},
            {"name", "STRING", "Device name as in Smart Life (from list). For IR appliances, use the appliance name (e.g. Air), not the IR hub.",
             false, nullptr},
            {"value", "STRING", "set: on/off/toggle (or value for `code`).", false, nullptr},
            {"channel", "INTEGER", "set (multi-gang switch): 1..8, 0 = all gangs.", false, nullptr},
            {"brightness", "INTEGER", "set (light): 0-100 %.", false, nullptr},
            {"color", "STRING", "set (light): red/green/blue/yellow/orange/purple/pink/cyan/#RRGGBB, or warm/neutral/cool/2700K-6500K.",
             false, nullptr},
            {"temperature", "INTEGER", "set (AC): target temperature 16-30 C.", false, nullptr},
            {"mode", "STRING", "set (AC): cool, heat, auto, fan, dry.", false, nullptr},
            {"fan", "STRING", "set (AC/fan): auto, low, medium, high.", false, nullptr},
            {"code", "STRING", "set: raw Tuya function code or IR remote key name (from read).", false, nullptr},
        };
        declare(d, b, "smart_home",
                "Smart Life (Tuya) devices: switches/plugs (on/off/channel), smart lights (on/off/brightness/color/warm-cool), "
                "AC & Smart IR remotes (on/off/temp/mode/fan/IR keys), and sensors. Call list first to see what each device is and what it can do (`can`).",
                shp, 10);
    }

    // ---- Live data with on-screen graphics (run by webtools::WebTools, answered asynchronously) ----
    group("live data shown as cards on the screen");
    static const Param weather[] = {
        {"location", "STRING", "Thai province / city / district in Thai, e.g. 'เชียงใหม่', 'หาดใหญ่'. Empty = Bangkok.", false, nullptr},
        {"location_en", "STRING", "The same place in English (fallback for the geocoder), e.g. 'Ubon Ratchathani'.", false, nullptr},
    };
    declare(d, b, "get_weather",
            "Current weather, PM2.5 air quality and 5-day forecast for a place in Thailand (or anywhere). "
            "Shows a weather card on the screen. ALWAYS use this for weather / rain / heat / PM2.5 questions.",
            weather, 2);
    declare(d, b, "get_oil_price",
            "Today's Thai retail fuel prices (Bangchak: diesel, gasohol 91/95/E20/E85, premium) incl. announced "
            "changes for tomorrow. Shows a price table on the screen. Use for น้ำมัน / ราคาน้ำมัน questions.");
    static const Param quote[] = {
        {"symbols", "STRING",
         "1-6 comma-separated TradingView symbols, e.g. 'SET:PTT', 'SET:SET' (Thai index), 'NASDAQ:AAPL', "
         "'OANDA:XAUUSD' (gold), 'BINANCE:BTCUSDT', 'FX_IDC:USDTHB', 'NYMEX:CL1!' (WTI), 'ICEEUR:BRN1!' (Brent), 'TVC:SILVER'. "
         "Thai words also work: ทองคำ, บิทคอยน์, ดัชนีหุ้นไทย, ดอลลาร์, น้ำมันดิบ.", true, nullptr},
    };
    declare(d, b, "get_market_quote",
            "Live market data from TradingView: price, change, day range, 1W/1M/3M/1Y performance, RSI and "
            "technical rating. Shows a chart card on the screen. Use for stocks, indices, gold, crypto, FX, crude oil.",
            quote, 1);
    static const Param fx[] = {
        {"amount", "NUMBER", nullptr, true, nullptr},
        {"from", "STRING", "ISO currency code, e.g. USD", true, nullptr},
        {"to", "STRING", "ISO currency code, e.g. THB", true, nullptr},
    };
    declare(d, b, "convert_currency", "Convert money with the live exchange rate (TradingView). Shows it on the screen.", fx, 3);
    static const Param news[] = {
        {"topic", "STRING", "Search words in Thai or English; empty = top Thai headlines.", false, nullptr},
    };
    declare(d, b, "get_news",
            "Latest news headlines (Google News, Thai edition), optionally about a topic. Shows the list on the screen.",
            news, 1);

    // ---- Utilities (ported from the PersonalAIBot app; computed on the device or fetched, shown as a card) ----
    group("utilities");
    static const Param calc[] = {
        {"expression", "STRING", "Math, e.g. '(1500*12)*7%', 'sqrt(2)', 'sin(30)' (degrees), '2^10'.", true, nullptr},
    };
    declare(d, b, "calculate", "Exact calculator. Use for ANY arithmetic, percentages, VAT, interest, splitting bills.", calc, 1);
    static const Param units[] = {
        {"value", "NUMBER", nullptr, true, nullptr},
        {"from", "STRING", "Unit, e.g. km, mile, kg, lb, ไร่, ตารางวา, บาททอง, C, F, L, gallon.", true, nullptr},
        {"to", "STRING", nullptr, true, nullptr},
    };
    box(d, b, "convert_units", "Convert length, area (incl. Thai ไร่/งาน/ตารางวา), weight (incl. บาททอง), volume, temperature, speed.", units, 3);
    static const Param wt[] = {{"city", "STRING", "City or country in Thai or English, e.g. 'โตเกียว', 'London'.", true, nullptr}};
    box(d, b, "get_world_time", "Current local time in another city (DST aware) and the difference from Thailand.", wt, 1);
    box(d, b, "get_location", "Approximate location of the device from its internet IP (no GPS).");
    static const Param know[] = {{"query", "STRING", "Topic / person / place / thing.", true, nullptr}};
    declare(d, b, "search_knowledge",
            "Encyclopedia summary from Wikipedia (Thai, then English). Use for 'what/who is ...' facts, history, definitions.",
            know, 1);
    static const char* const kNoteActions[] = {"add", "list", "search", "read", "delete", nullptr};
    static const Param notes[] = {
        {"action", "STRING", nullptr, true, kNoteActions},
        {"title", "STRING", nullptr, false, nullptr},
        {"content", "STRING", "Note text (add).", false, nullptr},
        {"query", "STRING", "Words to find (search / read / delete).", false, nullptr},
        {"id", "INTEGER", nullptr, false, nullptr},
    };
    declare(d, b, "notes",
            "Personal notebook on the device: save longer notes (recipes, lists, ideas) and read them back. "
            "Facts about the user go to save_memory instead.", notes, 5);

    // ---- Water (ThaiWater, T100): optional like the finance pack ----
    if (_water) {
        group("water level, rain and storms (ThaiWater)");
        static const char* const kWaterActions[] = {"level", "rain", "storm", nullptr};
        static const Param water[] = {
            {"action", "STRING", nullptr, true, kWaterActions},
            {"province", "STRING", "Omit = top 8 provinces nationwide.", false, nullptr},
            {"place", "STRING", "Optional river/district/station.", false, nullptr},
            {"days", "INTEGER", "rain: 1, 3, 5 or 7.", false, nullptr},
        };
        declare(d, b, "water", "Measured river level (graph), rain, storms in Thailand from ThaiWater, shown as a chart.",
                water, 4);
    }

    // ---- Finance pack ----
    if (_finance) {
        group("finance (TradingView data)");
        declare(d, b, "market_overview",
                "Snapshot of key markets: SET index, S&P 500, Nasdaq, gold, WTI oil, bitcoin, USD/THB + crypto Fear&Greed. "
                "Shows a card. Use for 'ตลาดวันนี้เป็นยังไง'.");
        static const char* const kTf[] = {"15m", "1h", "4h", "1d", "1w", "multi", nullptr};
        static const Param ta[] = {
            {"symbol", "STRING", "Same forms as get_market_quote.", true, nullptr},
            {"timeframe", "STRING", "'multi' = rating on every timeframe. Default 1d.", false, kTf},
            {"fundamentals", "BOOLEAN", "Stocks: valuation, debt, margins, ROE, dividend, analyst target.", false, nullptr},
            {"combined", "BOOLEAN", "Verdict from technicals + timeframes + market mood + 7-day news tone.", false, nullptr},
        };
        declare(d, b, "market_analysis",
                "Technical analysis from TradingView (RSI, MACD, Stochastic, EMA20/50/200, ADX, buy/sell rating) "
                "with a gauge card.", ta, 4);
        static const char* const kMarkets[] = {"thailand", "america", "crypto", nullptr};
        static const char* const kScans[] = {"gainers", "losers", "volume", "oversold", "overbought", "squeeze",
                                             "breakout", nullptr};
        static const Param scan[] = {
            {"market", "STRING", nullptr, true, kMarkets},
            {"type", "STRING", nullptr, true, kScans},
            {"limit", "INTEGER", "1-8, default 6.", false, nullptr},
        };
        declare(d, b, "market_scan", "Stock / crypto screener: top gainers, losers, unusual volume, RSI oversold/overbought, "
                "Bollinger squeeze, volume breakout.", scan, 3);
        static const char* const kChartTf[] = {"5m", "15m", "1h", "4h", "1d", "1w", nullptr};
        static const char* const kViews[] = {"chart", "smc", "signals", "patterns", nullptr};
        static const Param chart[] = {
            {"symbol", "STRING", "Same forms as get_market_quote.", true, nullptr},
            {"timeframe", "STRING", "Default 1d (smc 15m, signals 15m-1d, patterns 4h).", false, kChartTf},
            {"compare", "STRING", "Comma list (max 4): correlation instead.", false, nullptr},
            {"view", "STRING", "smc: order blocks, FVG, liquidity, BOS/CHoCH. signals: 5-strategy vote. "
                               "patterns: harmonic, Elliott stage, squeeze / order flow / Fibonacci score.", false, kViews},
        };
        declare(d, b, "market_chart",
                "Candlestick chart, SMC (order blocks/FVG/liquidity/BOS/CHoCH), 5-strategy signals & patterns: trend, S/R, EMA/RSI/MACD.",
                chart, 4);
        static const char* const kTopics[] = {"stocks", "crypto", "economy", nullptr};
        static const Param mood[] = {
            {"topic", "STRING", nullptr, true, kTopics},
            {"symbol", "STRING", "crypto: coin (default BTC). economy: one series' history, e.g. us_inflation, fed_rate, "
                                 "th_rate, FRED:UNRATE.", false, nullptr},
        };
        declare(d, b, "market_sentiment",
                "stocks: fear & greed (S&P 500, VIX, put/call, bonds). crypto: Fear&Greed, market cap, Binance "
                "long/short. economy: US/Thai inflation, rates, jobs, GDP.", mood, 2);
        static const char* const kRanges[] = {"today", "tomorrow", "week", nullptr};
        static const char* const kImpact[] = {"high", "medium", nullptr};
        static const Param cal[] = {
            {"range", "STRING", nullptr, false, kRanges},
            {"impact", "STRING", "high only (default) or also medium.", false, kImpact},
        };
        declare(d, b, "economic_calendar",
                "Economic news calendar (Fed, CPI, NFP, GDP...) in Thai time from ForexFactory, with forecast/previous.", cal, 2);
        static const Param ps[] = {
            {"balance", "NUMBER", "Account size.", true, nullptr},
            {"risk_percent", "NUMBER", "Default 1.", false, nullptr},
            {"entry", "NUMBER", nullptr, true, nullptr},
            {"stop_loss", "NUMBER", nullptr, true, nullptr},
            {"symbol", "STRING", "e.g. XAUUSD, EURUSD, PTT (sets the contract size).", false, nullptr},
            {"contract_size", "NUMBER", "Units per lot if not standard.", false, nullptr},
        };
        box(d, b, "position_size", "Risk-based position size (lots / shares) for a trade.", ps, 6);
        // T211: P4's T160 / T151 tools in the toolbox (MarketJournal.cpp, DayTrade.cpp)
        static const char* const kSigActions[] = {"stats", "watch", "unwatch", "watches", "export", "import", nullptr};
        static const Param sig[] = {
            {"action", "STRING",
             "stats = how the kept signals (from market_chart signals and watches) turned out; watch = check a chart "
             "every few minutes and speak up on a new buy/sell (max 6); export = CSV on the SD card; import = rules.",
             true, kSigActions},
            {"symbol", "STRING", "watch / unwatch.", false, nullptr},
            {"timeframe", "STRING", "watch / unwatch, default 1h.", false, kChartTf},
            {"config", "STRING", "import: JSON {sl_atr, tp_atr, min_consensus, check_minutes}; empty = the file "
                                 "signal_config.json on the SD card.", false, nullptr},
        };
        box(d, b, "market_signals", "Strategy-signal journal (win rate) and chart watches that speak up on a new signal.",
            sig, 4);
        static const char* const kDtActions[] = {"orb", "backtest", "setups", nullptr};
        static const char* const kSides[] = {"long", "short", "both", nullptr};
        static const Param dtp[] = {
            {"action", "STRING",
             "orb = today's opening-range breakout + entry/stop/target/size (default); backtest = the same rule on past "
             "sessions + a simulation of today's trade; setups = daily chart setups for several symbols.", false, kDtActions},
            {"symbol", "STRING", "orb / backtest: one symbol, same forms as get_market_quote.", false, nullptr},
            {"symbols", "STRING", "setups: 1-8 comma-separated (e.g. from market_scan).", false, nullptr},
            {"or_minutes", "INTEGER", "Opening range length, multiple of 5. Default 15.", false, nullptr},
            {"stop", "STRING", "or_mid (default) | or_range | pct:<percent> | atr:<multiple>.", false, nullptr},
            {"target_r", "NUMBER", "Target in R (times the risk). Default 2.", false, nullptr},
            {"side", "STRING", "Default long.", false, kSides},
            {"account", "NUMBER", "Account size, for the quantity (with risk_percent, default 1).", false, nullptr},
            {"risk_percent", "NUMBER", nullptr, false, nullptr},
        };
        box(d, b, "day_trade",
            "Day trading: opening-range breakout + exit plan, its backtest, daily setups. No orders are placed.", dtp, 9);
        static const char* const kAlertActions[] = {"add", "list", "remove", nullptr};
        static const char* const kConds[] = {"price",    "rsi",      "macd_up",  "macd_down",
                                             "ema_up",   "ema_down", "choch_up", "choch_down", nullptr};
        static const Param alert[] = {
            {"action", "STRING", nullptr, true, kAlertActions},
            {"symbol", "STRING", "Same forms as get_market_quote.", false, nullptr},
            {"above", "NUMBER", "Alert when price (rsi: RSI) >= this.", false, nullptr},
            {"below", "NUMBER", "Alert when price (rsi: RSI) <= this.", false, nullptr},
            {"id", "INTEGER", "remove: alert id; -1 = all.", false, nullptr},
            {"condition", "STRING", "Default price. ema = EMA20 crossing EMA50; choch = SMC change of character.", false,
             kConds},
            {"timeframe", "STRING", "Its closed bars; default 1h.", false, kChartTf},
        };
        declare(d, b, "price_alert",
                "Price / indicator alerts checked by the device every 2 minutes; it speaks up when one triggers.", alert, 7);
        // T187: the app's trading_signal_anticipation (MarketAnticipation.cpp)
        static const char* const kAnticActions[] = {"create", "remove", "list",     "scan",   "analyze",
                                                    "factors", "config", "learning", "summary", nullptr};
        static const char* const kAnticTf[] = {"5m", "15m", "1h", "4h", nullptr};
        static const char* const kPeriods[] = {"today", "24h", "7d", "30d", "all", nullptr};
        static const char* const kDelivery[] = {"ai", "direct", nullptr};
        static const Param antic[] = {
            {"action", "STRING",
             "create = watch (max 3); scan = factors now; analyze = scan + AI view; summary = how the alerts did "
             "(target / stop hit, why skipped).", true, kAnticActions},
            {"symbol", "STRING", "As get_market_quote.", false, nullptr},
            {"timeframe", "STRING", "Default 15m.", false, kAnticTf},
            {"period", "STRING", "summary, default 24h.", false, kPeriods},
            {"delivery", "STRING", "direct = no AI.", false, kDelivery},
            {"factors", "STRING", "config: 'A,B' = only these; '+A,-B' = on / off.", false, nullptr},
            {"set", "STRING", "config: judge=live|text,cooldown_bars=3,balance=1000,spread=32,lot=0.01,leverage=2000 (text: hourly_budget,daily_budget)", false, nullptr},
        };
        declare(d, b, "market_anticipation",
                "'ตั้งคาดการณ์ล่วงหน้า' / warn before a signal: live price + 62 factors on M1-H4 wake an AI analyst that decides "
                "whether to alert (stop + target).",
                antic, 7);
    }

    // ---- T209 toolbox: every box() above is one line of this tool's description ----
    if (!catalog.empty()) {
        static const Param use[] = {
            {"name", "STRING", "A tool from the list.", true, nullptr},
            {"args", "STRING", "Its arguments as a JSON object, e.g. {\"value\":5,\"from\":\"km\",\"to\":\"mile\"}; "
                               "{} if none.", false, nullptr},
        };
        PsString text("More tools, callable ONLY as use_tool(name, args) - never by their own name (? = optional, "
                      "# = number, a|b = one of). Use them whenever they fit, like your other tools:");
        text += catalog;
        declare(d, b, kBoxTool, text.c_str(), use, 2);  // const char*: ArduinoJson copies the text
    }
    gBox->catalog = nullptr;
    if (own) gBox = nullptr;
}

int AgentTools::findTool(const char* name, PsString* line) const {
    if (!name || !*name) return 0;
    BoxState s;
    s.find = name;
    s.line = line;
    gBox = &s;
    addDeclarations(JsonArray(), ToolBehavior::Unspecified, false);  // unbound array: nothing is built, only noted
    gBox = nullptr;
    return s.found;
}

const char* AgentTools::unbox(JsonObjectConst args, JsonObject call) const {
    const char* name = args["name"] | "";
    const int kind = findTool(name);
    if (kind == 1) return "that is one of your normal tools: call it directly, not through use_tool";
    if (kind != 2) return "unknown tool name: use one from use_tool's list";
    call["name"] = name;
    JsonObject inner = call["args"].to<JsonObject>();
    JsonVariantConst a = args["args"];
    if (a.is<JsonObjectConst>()) {  // the model sent an object anyway
        inner.set(a.as<JsonObjectConst>());
    } else if (a.is<const char*>() && *(a.as<const char*>())) {
        JsonDocument parsed(JsonPsramAllocator::instance());
        if (!deserializeJson(parsed, a.as<const char*>()) && parsed.is<JsonObject>()) {
            inner.set(parsed.as<JsonObjectConst>());
        } else {
            inner.clear();
            if (!parseLooseArgs(a.as<const char*>(), inner)) {
                return "args must be a JSON object string, e.g. {\"city\":\"London\"}";
            }
        }
    } else {  // no args: the tool's arguments may have been put next to "name"
        for (JsonPairConst kv : args) {
            if (strcmp(kv.key().c_str(), "name") != 0 && strcmp(kv.key().c_str(), "args") != 0) inner[kv.key()] = kv.value();
        }
    }
    return nullptr;
}

void AgentTools::boxUsage(const char* name, JsonObject response) const {
    PsString line;
    if (findTool(name, &line) == 2 && line.size() > 3) response["usage"] = line.c_str() + 3;  // without "\n- "
}

// ============================================================
// Dispatch
// ============================================================

bool AgentTools::execute(const char* name, JsonObjectConst args, JsonObject response) {
    JsonObject result = response["result"].to<JsonObject>();
    const char* error = "unknown function";
    bool ok = false;
    if (name) {
        for (const Entry* e = kHandlers; e->name; e++) {
            if (strcmp(e->name, name) == 0) {
                error = nullptr;
                ok = (this->*(e->fn))(args, result, error);
                break;
            }
        }
    }
    if (!ok) {
        response.remove("result");
        response["error"] = error ? error : "failed";
    }
    return ok;
}

// ============================================================
// Memory
// ============================================================

bool AgentTools::saveMemory(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* content = a["content"] | "";
    if (!*content) return (e = "content is required"), false;
    bool merged = false;
    const uint32_t id = _memory.addFact(content, ltm::parseCategory(a["category"] | "other"),
                                        (uint8_t)clampInt(a["importance"] | 3, 1, 5), _device.nowEpoch(), &merged);
    if (!id) return (e = "content is empty or not searchable"), false;
    _memoryWrites++;
    r["status"] = merged ? "updated_existing_memory" : "saved";
    r["memory_id"] = id;
    return true;
}

bool AgentTools::saveRelation(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* s = a["subject"] | "";
    const char* p = a["relation"] | "";
    const char* o = a["object"] | "";
    if (!*s || !*p || !*o) return (e = "subject, relation and object are required"), false;
    bool merged = false;
    const uint32_t id = _memory.addRelation(s, p, o, ltm::parseCategory(a["category"] | "person"), 3,
                                            _device.nowEpoch(), &merged);
    if (!id) return (e = "invalid relation"), false;
    _memoryWrites++;
    r["status"] = merged ? "already_known" : "saved";
    r["memory_id"] = id;
    return true;
}

bool AgentTools::recallMemory(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* query = a["query"] | "";
    if (!*query) return (e = "query is required"), false;
    std::vector<ltm::Hit> hits;
    _memory.search(query, (size_t)clampInt(a["limit"] | 5, 1, 10), hits, 6);
    r["count"] = (uint32_t)hits.size();
    if (hits.empty()) {
        r["note"] = "Nothing found. Try synonyms; otherwise say you don't remember.";
        return true;
    }
    JsonArray arr = r["memories"].to<JsonArray>();
    for (const ltm::Hit& h : hits) writeRecord(arr.add<JsonObject>(), *h.rec, _utcOffset, h.viaGraph);
    return true;
}

bool AgentTools::forgetMemory(JsonObjectConst a, JsonObject r, const char*& e) {
    const uint32_t id = a["memory_id"] | 0u;
    const ltm::Record* rec = id ? _memory.find(id) : nullptr;
    if (!rec) return (e = "no memory with that id (use recall_memory)"), false;
    r["deleted_content"] = rec->text.c_str();
    r["memory_id"] = id;
    _memory.remove(id);
    _memoryWrites++;
    r["status"] = "deleted";
    return true;
}

bool AgentTools::recallConversation(JsonObjectConst a, JsonObject r, const char*&) {
    std::vector<ltm::Turn> turns;
    const int daysBack = clampInt(a["days_back"] | 7, 1, 90);
    int searched = 0;
    _episodes.search(a["query"] | "", daysBack, 6, _device.nowEpoch(), turns, &searched);
    r["count"] = (uint32_t)turns.size();
    if (searched && searched < daysBack) {  // the read budget stopped it (a long history)
        r["searched_days"] = searched;
        r["note"] = "Only the most recent days were searched; ask for a narrower topic if needed.";
    }
    JsonArray arr = r["turns"].to<JsonArray>();
    for (const ltm::Turn& t : turns) {
        JsonObject o = arr.add<JsonObject>();
        writeWhen(o, "time", t.ts, _utcOffset);
        o["speaker"] = t.role == 'a' ? "assistant" : "user";
        o["text"] = t.text.c_str();
    }
    return true;
}

// ============================================================
// Timers, reminders
// ============================================================

bool AgentTools::setTimer(JsonObjectConst a, JsonObject r, const char*& e) {
    const uint32_t now = _device.nowEpoch();
    if (!now) return (e = "clock not synced yet"), false;
    const int secs = clampInt(a["minutes"] | 0, 0, 7 * 24 * 60) * 60 + clampInt(a["seconds"] | 0, 0, 86400);
    if (secs <= 0) return (e = "give minutes and/or seconds"), false;
    const uint32_t id = _scheduler.addTimer(now, (uint32_t)secs, a["label"] | "");
    if (!id) return (e = "cannot add timer (limit reached?)"), false;
    r["id"] = id;
    r["rings_in_seconds"] = secs;
    writeWhen(r, "rings_at", now + (uint32_t)secs, _utcOffset);
    return true;
}

bool AgentTools::setReminder(JsonObjectConst a, JsonObject r, const char*& e) {
    const uint32_t now = _device.nowEpoch();
    if (!now) return (e = "clock not synced yet"), false;
    const uint32_t due = sched::parseWhen(a["when"] | "", now, _utcOffset);
    if (!due) return (e = "invalid or past time; use 'YYYY-MM-DD HH:MM' or 'HH:MM'"), false;
    const sched::Repeat rep = sched::parseRepeat(a["repeat"] | "none");
    const char* task = a["ai_task"] | "";  // T211
    const uint32_t id = _scheduler.addReminder(due, rep, a["label"] | "", task);
    if (!id) return (e = "cannot add reminder (limit reached?)"), false;
    r["id"] = id;
    writeWhen(r, "due", due, _utcOffset);
    r["repeat"] = sched::repeatName(rep);
    if (*task) r["ai_task"] = "the device will wake you then to do this and tell the user";
    r["screen"] = "bell icon top left: the user can view / edit / delete it";  // T141: the alerts screen
    return true;
}

bool AgentTools::listReminders(JsonObjectConst, JsonObject r, const char*&) {
    const uint32_t now = _device.nowEpoch();
    JsonArray arr = r["items"].to<JsonArray>();
    for (const sched::Reminder& it : _scheduler.items()) {
        JsonObject o = arr.add<JsonObject>();
        o["id"] = it.id;
        o["type"] = it.timer ? "timer" : "reminder";
        writeWhen(o, "due", it.due, _utcOffset);
        if (now && it.due > now) o["in_minutes"] = (it.due - now + 59) / 60;
        if (it.repeat != sched::Repeat::None) o["repeat"] = sched::repeatName(it.repeat);
        o["label"] = it.label.c_str();
        if (!it.task.empty()) o["ai_task"] = it.task.c_str();
    }
    r["count"] = (uint32_t)arr.size();
    return true;
}

bool AgentTools::cancelReminder(JsonObjectConst a, JsonObject r, const char*& e) {
    if (a["all"] | false) {
        r["cancelled"] = (uint32_t)_scheduler.cancelAll();
        return true;
    }
    const uint32_t id = a["id"] | 0u;
    if (!id || !_scheduler.cancel(id)) return (e = "no timer/reminder with that id"), false;
    r["cancelled"] = 1;
    return true;
}

// ============================================================
// Tasks
// ============================================================

bool AgentTools::addTask(JsonObjectConst a, JsonObject r, const char*& e) {
    const uint32_t now = _device.nowEpoch();
    uint32_t due = 0;
    const char* dueStr = a["due"] | "";
    if (*dueStr) {
        due = sched::parseWhen(dueStr, now, _utcOffset);
        if (!due) return (e = "invalid due date; use 'YYYY-MM-DD HH:MM'"), false;
    }
    const uint32_t id = _tasks.add(a["title"] | "", (uint8_t)clampInt(a["priority"] | 2, 1, 3), due, now);
    if (!id) return (e = "title is required (or the list is full)"), false;
    r["id"] = id;
    r["open_tasks"] = (uint32_t)_tasks.openCount();
    return true;
}

bool AgentTools::listTasks(JsonObjectConst a, JsonObject r, const char*&) {
    const auto items = _tasks.list(a["include_done"] | false);
    JsonArray arr = r["tasks"].to<JsonArray>();
    size_t n = 0;
    for (const todo::Task* t : items) {
        if (++n > 25) break;
        JsonObject o = arr.add<JsonObject>();
        o["id"] = t->id;
        o["title"] = t->title.c_str();
        if (t->done) o["done"] = true;
        if (t->priority != 2) o["priority"] = t->priority;
        if (t->due) writeWhen(o, "due", t->due, _utcOffset);
    }
    r["open_tasks"] = (uint32_t)_tasks.openCount();
    return true;
}

bool AgentTools::updateTask(JsonObjectConst a, JsonObject r, const char*& e) {
    const uint32_t id = a["id"] | 0u;
    const char* action = a["action"] | "";
    const todo::Task* t = _tasks.find(id);
    if (!t) return (e = "no task with that id (use list_tasks)"), false;
    r["title"] = t->title.c_str();  // copied before any change
    bool ok = false;
    if (!strcmp(action, "done")) ok = _tasks.setDone(id, true, _device.nowEpoch());
    else if (!strcmp(action, "undone")) ok = _tasks.setDone(id, false, 0);
    else if (!strcmp(action, "delete")) ok = _tasks.remove(id);
    else if (!strcmp(action, "rename")) ok = _tasks.rename(id, a["title"] | "");
    else return (e = "unknown action"), false;
    if (!ok) return (e = "update failed"), false;
    r["status"] = action;
    r["open_tasks"] = (uint32_t)_tasks.openCount();
    return true;
}

// ============================================================
// Assistant & device
// ============================================================

bool AgentTools::deviceStatus(JsonObjectConst, JsonObject r, const char*&) {
    const uint32_t now = _device.nowEpoch();
    if (now) {
        writeWhen(r, "datetime", now, _utcOffset);
        r["weekday"] = timefmt::thaiWeekday(timefmt::toCivil(now, _utcOffset).weekday);
        r["timezone"] = "Asia/Bangkok (UTC+7)";
    } else {
        r["datetime"] = "unknown (clock not synced yet)";
    }
    const ltm::Stats s = _memory.stats();
    JsonObject mem = r["memory"].to<JsonObject>();
    mem["facts"] = (uint32_t)s.facts;
    mem["relations"] = (uint32_t)s.relations;
    r["pending_reminders"] = (uint32_t)_scheduler.items().size();
    r["open_tasks"] = (uint32_t)_tasks.openCount();
    _device.describeAssistant(r["assistant"].to<JsonObject>());
    _device.fillStatus(r);
    return true;
}

bool AgentTools::setExpression(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* emo = a["emotion"] | "";
    Emotion parsed;
    if (!parseEmotion(emo, parsed)) return (e = "unknown emotion"), false;
    _device.setExpression(emo);
    r["shown"] = emo;
    return true;
}

bool AgentTools::configureAssistant(JsonObjectConst a, JsonObject r, const char*& e) {
    AssistantChange c;
    if (!a["profile"].isNull()) {
        const persona::Profile* p = persona::findProfile(a["profile"] | "");
        if (!p) return (e = "unknown profile (use list_assistant_options kind=profiles)"), false;
        c.profile = p->id;
    }
    if (!a["voice"].isNull()) {
        const persona::VoiceInfo* v = persona::findVoice(a["voice"] | "");
        if (!v) return (e = "unknown voice (use list_assistant_options kind=voices)"), false;
        c.voice = v->name;
    }
    if (!a["personality"].isNull()) {
        c.personality = persona::findPersonality(a["personality"] | "");
        if (c.personality < 0) return (e = "unknown personality"), false;
    }
    if (!a["gender"].isNull()) c.gender = persona::parseGender(a["gender"] | "");
    if (!a["eye_color"].isNull()) {
        c.eyeColor = persona::findEyeColor(a["eye_color"] | "");
        if (c.eyeColor < 0) return (e = "unknown eye color"), false;
    }
    const char* an = a["agent_name"] | "";
    const char* un = a["user_name"] | "";
    if (*an) {
        if (strlen(an) > 45) return (e = "agent_name too long"), false;
        c.agentName = an;
    }
    if (*un) {
        if (strlen(un) > 45) return (e = "user_name too long"), false;
        c.userName = un;
    }
    if (!c.any()) return (e = "nothing to change"), false;
    if (!_device.applyAssistantChange(c, r)) return (e = "could not apply settings"), false;
    return true;
}

bool AgentTools::listAssistantOptions(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* kind = a["kind"] | "";
    JsonArray arr = r["options"].to<JsonArray>();
    if (!strcmp(kind, "profiles")) {
        for (size_t i = 0; i < persona::kProfileCount; i++) {
            const persona::Profile& p = persona::kProfiles[i];
            JsonObject o = arr.add<JsonObject>();
            o["id"] = p.id;
            o["name"] = p.agentName;
            o["voice"] = p.voice;
            o["gender"] = persona::genderId(p.gender);
            o["about"] = p.summaryTh;
        }
    } else if (!strcmp(kind, "voices")) {
        for (size_t i = 0; i < persona::kVoiceCount; i++) {
            JsonObject o = arr.add<JsonObject>();
            o["name"] = persona::kVoices[i].name;
            o["style"] = persona::kVoices[i].styleEn;
            o["gender"] = persona::genderId(persona::kVoices[i].gender);
        }
    } else if (!strcmp(kind, "personalities")) {
        for (size_t i = 0; i < persona::kPersonalityCount; i++) {
            JsonObject o = arr.add<JsonObject>();
            o["id"] = persona::kPersonalities[i].id;
            o["name"] = persona::kPersonalities[i].nameTh;
        }
    } else if (!strcmp(kind, "eye_colors")) {
        for (size_t i = 0; i < persona::kEyeColorCount; i++) {
            JsonObject o = arr.add<JsonObject>();
            o["id"] = persona::kEyeColors[i].id;
            o["name"] = persona::kEyeColors[i].nameTh;
        }
    } else {
        return (e = "kind must be profiles, voices, personalities or eye_colors"), false;
    }
    return true;
}

// "level" = absolute, "change" = relative (+15 louder / -15 quieter); returns the new level
bool AgentTools::setVolume(JsonObjectConst a, JsonObject r, const char*& e) {
    if (a["level"].isNull() && a["change"].isNull()) return (e = "level or change is required"), false;
    const int before = _device.volume();
    const int target = a["level"].isNull() ? before + (a["change"] | 0) : (a["level"] | 0);
    r["previous"] = before;
    r["volume"] = _device.setVolume(clampInt(target, 0, 100));
    return true;
}

bool AgentTools::setBrightness(JsonObjectConst a, JsonObject r, const char*& e) {
    if (a["level"].isNull() && a["change"].isNull()) return (e = "level or change is required"), false;
    const int before = _device.brightness();
    const int target = a["level"].isNull() ? before + (a["change"] | 0) : (a["level"] | 0);
    r["previous"] = before;
    r["brightness"] = _device.setBrightness(clampInt(target, 5, 100));
    return true;
}

bool AgentTools::configureDevice(JsonObjectConst a, JsonObject r, const char*& e) {
    DeviceChange c;
    if (!a["mic_sensitivity"].isNull()) c.micGain = clampInt(a["mic_sensitivity"] | 5, 0, 7);
    else if (!a["mic_change"].isNull()) c.micGain = clampInt(_device.micGain() + (a["mic_change"] | 0), 0, 7);
    if (!a["sleep_minutes"].isNull()) c.sleepMinutes = clampInt(a["sleep_minutes"] | 3, 0, 120);
    if (!a["clock_minutes"].isNull()) c.clockMinutes = clampInt(a["clock_minutes"] | 5, 0, 120);
    if (!a["dim_brightness"].isNull()) c.dimBrightness = clampInt(a["dim_brightness"] | 8, 0, 60);
    if (!c.any()) return (e = "nothing to change"), false;
    _device.configureDevice(c, r);
    return true;
}

bool AgentTools::controlLed(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* color = a["color"] | "";
    bool known = false;
    for (const char* const* c = kLedColors; *c; c++) known |= strcmp(*c, color) == 0;
    if (!known) return (e = "unsupported color"), false;
    if (!_device.setLedColor(color)) return (e = "LED not available"), false;
    r["color"] = color;
    return true;
}

bool AgentTools::playRadio(JsonObjectConst a, JsonObject r, const char*& e) {
    if (a["music"].is<const char*>()) {  // T122: the MP3 player (songs on the SD card)
        if (const char* err = _device.playMusic(a["music"] | "", r)) return (e = err), false;
        return true;
    }
    if (const char* err = _device.playRadio(a["station"] | "", r)) return (e = err), false;
    return true;
}

bool AgentTools::stopRadio(JsonObjectConst, JsonObject r, const char*&) {
    r["was_playing"] = _device.stopRadio();
    r["status"] = "radio off";
    return true;
}

// device: the user's own hardware on the free ports (relay, dimmer, button / sensor, analog) - wiki 15
bool AgentTools::device(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* action = a["action"] | "list";
    if (!strcmp(action, "list")) {
        _device.listDevices(r["devices"].to<JsonArray>());
        return true;
    }
    if (strcmp(action, "read") && strcmp(action, "set")) return (e = "action must be list, read or set"), false;
    const char* name = a["name"] | "";
    if (!*name) return (e = "name is required"), false;
    if (const char* why = _device.deviceAction(action, name, a["value"], r)) return (e = why), false;
    return true;
}

bool AgentTools::navigate(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* action = a["action"] | "status";
    if (strcmp(action, "go") && strcmp(action, "stop") && strcmp(action, "status") && strcmp(action, "where")) {
        return (e = "action must be go, stop, status or where"), false;
    }
    const char* to = a["to"] | "";
    if (!strcmp(action, "go") && !*to) return (e = "to (the destination) is required"), false;
    if (const char* why = _device.navigateAction(action, to, r)) return (e = why), false;
    return true;
}

// T212: the interpreter (gemini-3.5-live-translate-preview) - the device switches after this reply
bool AgentTools::liveTranslate(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* target = a["target"] | "";
    if (!*target) return (e = "target (the language to speak out) is required"), false;
    if (const char* why = _device.startTranslate(target, a["from"] | "th", r)) return (e = why), false;
    return true;
}

// T212: meeting notes (gemini-3.5-transcribe-live) - start after this reply, or read the saved ones back
bool AgentTools::meetingNotes(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* action = a["action"] | "";
    if (strcmp(action, "start") && strcmp(action, "list") && strcmp(action, "read") && strcmp(action, "delete")) {
        return (e = "action must be start, list, read or delete"), false;
    }
    int id = a["id"] | 1;
    if (!strcmp(action, "delete")) {  // T241
        if (a["all"] | false) id = -1;
        else if (a["id"].isNull()) return (e = "delete: give id (from list) or all=true"), false;
    }
    if (const char* why = _device.meetingNotes(action, id, a["part"] | 1, a["words"] | "", r)) {
        return (e = why), false;
    }
    return true;
}

// T214: the language tutor - one tool, the device keeps the learner's words and scores the drill
bool AgentTools::languageLesson(JsonObjectConst a, JsonObject r, const char*& e) {
    auto flag = [&](const char* key) -> int8_t {
        JsonVariantConst v = a[key];
        if (v.is<bool>()) return v.as<bool>() ? 1 : 0;
        if (v.is<int>()) return v.as<int>() ? 1 : 0;
        if (v.is<const char*>()) {  // "true" / "False" / "1" / "yes" (strcasecmp is not on every compiler)
            std::string s = v.as<const char*>();
            for (char& c : s) c = (char)tolower((unsigned char)c);
            if (s == "true" || s == "1" || s == "yes") return 1;
            if (s == "false" || s == "0" || s == "no") return 0;
        }
        return -1;
    };
    LessonArgs la;
    la.action = a["action"] | "";
    if (!*la.action) {  // 3.1 Flash Live often leaves it out: what was given says which (seen on the board, T214)
        la.action = !a["correct"].isNull() ? "review"
                    : !a["items"].isNull() ? "drill"
                    : !a["text"].isNull()  ? "show"
                    : !a["on"].isNull()    ? "listen"
                    : !a["level"].isNull() ? "progress"
                                           : "start";  // only lang, or nothing: (re)start the lesson
    }
    static const char* const kActions[] = {"start", "show", "review", "drill", "listen", "progress", "stop"};
    bool known = false;
    for (const char* k : kActions) known |= !strcmp(la.action, k);
    if (!known) return (e = "action must be start, show, review, drill, listen, progress or stop"), false;
    la.lang = a["lang"] | "";
    la.text = a["text"] | "";
    la.reading = a["reading"] | "";
    la.meaning = a["meaning"] | "";
    la.items = a["items"] | "";
    PsString joined;  // the model may send the lines as a list (strings, or {text, reading, meaning})
    if (a["items"].is<JsonArrayConst>()) {
        for (JsonVariantConst v : a["items"].as<JsonArrayConst>()) {
            if (!joined.empty()) joined += '\n';
            if (v.is<const char*>()) {
                joined += v.as<const char*>();
            } else if (v.is<JsonObjectConst>()) {
                joined += v["text"] | "";
                joined += " | ";
                joined += v["reading"] | "";
                joined += " | ";
                joined += v["meaning"] | "";
            }
        }
        la.items = joined.c_str();
    }
    la.level = a["level"] | "";
    la.save = flag("save");
    la.correct = flag("correct");
    la.on = flag("on");
    if (const char* why = _device.languageLesson(la, r)) return (e = why), false;
    return true;
}

bool AgentTools::restScreen(JsonObjectConst, JsonObject r, const char*&) {
    DeviceChange c;
    c.powerSaveNow = true;
    _device.configureDevice(c, r);
    // say only what really wakes it: without a wake word model the clock's mic is off (T120 / T144)
    r["status"] = _device.clockHearsVoice()
                      ? "after this reply: dim clock face (screen rest); the wake word or a tap wakes you with full brightness"
                      : "after this reply: dim clock face (screen rest); ONLY A TAP wakes you there - the wake word "
                        "model is not loaded on this board, so the mic is off at the clock. Tell the user";
    return true;
}

bool AgentTools::screen(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* action = a["action"] | "status";
    if (!strcmp(action, "status")) {
        _device.screenStatus(r);
        return true;
    }
    if (strcmp(action, "close") != 0 && strcmp(action, "open") != 0) {
        return (e = "action must be status, close or open"), false;
    }
    if (const char* why = _device.screenAction(action, a["target"] | "", r)) return (e = why), false;
    return true;
}

bool AgentTools::settings(JsonObjectConst a, JsonObject r, const char*& e) {
    const char* action = a["action"] | "get";
    if (!strcmp(action, "get")) {
        _device.readSettings(r);
        return true;
    }
    if (strcmp(action, "set") != 0) return (e = "action must be get or set"), false;
    const char* field = a["field"] | "";
    if (!*field) return (e = "set needs field (a name from settings get)"), false;
    char value[96];  // a number / true-false the model may send as such: the console takes text
    JsonVariantConst v = a["value"];
    if (v.is<const char*>()) snprintf(value, sizeof(value), "%s", v.as<const char*>());
    else if (v.is<bool>()) snprintf(value, sizeof(value), "%s", v.as<bool>() ? "1" : "0");
    else if (v.is<long>()) snprintf(value, sizeof(value), "%ld", v.as<long>());
    else if (v.is<float>()) snprintf(value, sizeof(value), "%.2f", v.as<float>());
    else return (e = "set needs value"), false;
    if (const char* why = _device.writeSetting(field, value, r)) return (e = why), false;
    return true;
}

bool AgentTools::muteMicrophone(JsonObjectConst, JsonObject r, const char*&) {
    _device.requestMicMute();
    PsString s = "microphone turns off after this reply; ";
    s += _device.micOnHint();  // T248: a board without touch turns it on with a key
    r["status"] = s.c_str();
    return true;
}

bool AgentTools::goToSleep(JsonObjectConst, JsonObject r, const char*&) {
    _device.requestSleep();
    r["status"] = "will sleep after this reply; tap the screen or speak to wake";
    return true;
}

/**
 * Self-knowledge built at call time, never written by hand: the abilities come from addDeclarations() (what the
 * model is offered right now: finance pack, devices, dash, phone included or not), the identity from the
 * settings, the version from the firmware. A new tool or a new firmware shows up here by itself.
 */
bool AgentTools::aboutMe(JsonObjectConst, JsonObject r, const char*&) {
    _device.describeAssistant(r["assistant"].to<JsonObject>());
    _device.describeBoard(r["device"].to<JsonObject>());

    AbilityCollector collect;
    collect.groups = r["abilities"].to<JsonArray>();
    {
        // the declarations themselves are not needed, only what declare() collected - in PSRAM: about_me runs
        // during a live session, where the default allocator's small blocks would take internal SRAM from TLS
        JsonDocument scratch(JsonPsramAllocator::instance());
        gAbilities = &collect;
        addDeclarations(scratch.to<JsonArray>(), ToolBehavior::Unspecified, _searchOffered);
        gAbilities = nullptr;
    }
    size_t count = 0;
    for (size_t i = collect.groups.size(); i-- > 0;) {  // sections with nothing declared (no devices / phone)
        const size_t n = collect.groups[i]["tools"].size();
        if (n == 0) collect.groups.remove(i);
        count += n;
    }
    r["tool_count"] = count;

    JsonObject c = r["connected"].to<JsonObject>();
    c["google_search"] = _searchOffered;
    c["finance_tools"] = _finance;
    c["phone_app_paired"] = _device.phonePaired();
    c["smart_life"] = smarthome::configured();  // T254
    if (_device.deviceCount() > 0) _device.listDevices(c["wired_devices"].to<JsonArray>());

    // narration: the session's "answer briefly" rule made the introduction a few sentences long (T098);
    // T128: 3.8 Live speeds up its speaking tempo in the second half when trying to cram 2-3 long sentences per group,
    // so explicitly lock a calm, unhurried, steady speaking pace with breathing pauses all the way to the end.
    r["how_to_present"] =
        "การแนะนำ/นำเสนอ/รีวิวตัวเอง: เล่าเป็นภาษาของผู้ใช้อย่างครบถ้วน เป็นธรรมชาติ เริ่มจากแนะนำตัว (ชื่อ นิสัย อุปกรณ์ตั้งโต๊ะตัวนี้ "
        "และเวอร์ชันเฟิร์มแวร์) แล้วเล่าไล่ครบทุกหมวดความสามารถตามลำดับ หมวดละ 1-2 ประโยคที่กระชับเข้าใจง่ายพร้อมตัวอย่างคำสั่งสั้นๆ "
        "ตามด้วยสิ่งที่เชื่อมต่ออยู่ตอนนี้ และจบด้วยคำถามชวนคุย ห้ามอ่านชื่อ tool/รหัส/สัญลักษณ์ ห้ามหยุดกลางคัน "
        "สำคัญมาก (PACE LOCK): ต้องรักษาความเร็วและจังหวะการพูดให้สบายๆ สม่ำเสมอเท่ากันตั้งแต่ประโยคแรกจนถึงประโยคสุดท้าย "
        "เว้นจังหวะหายใจระหว่างแต่ละหมวดอย่างเป็นธรรมชาติ ห้ามเร่งความเร็วการพูดหรือพูดรัวเร็วขึ้นในช่วงกลางหรือช่วงท้ายเด็ดขาด "
        "(หากผู้ใช้ถามเฉพาะเจาะจงว่าทำเรื่องใดได้ไหม ให้ตอบเฉพาะเรื่องนั้น)";
    return true;
}
