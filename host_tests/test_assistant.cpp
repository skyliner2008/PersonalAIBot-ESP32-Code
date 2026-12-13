/**
 * @file test_assistant.cpp
 * @brief Host tests: personas, scheduler, to-do list and the full tool layer
 */

#include <ArduinoJson.h>

#include <set>

#include "agent/AgentTools.h"
#include "agent/Personas.h"
#include "agent/Scheduler.h"
#include "agent/TaskList.h"
#include "test_framework.h"
#include "util/GzipInflate.h"
#include "util/LessonMath.h"
#include "util/LiveLang.h"
#include "util/LiveText.h"
#include "util/ScriptFont.h"
#include "util/TimeFmt.h"

// 2025-10-14 16:00 Bangkok (Tuesday)
static const uint32_t kNow = 1760432400;
static const int32_t kOff = 7 * 3600;

// ============================================================
// Personas
// ============================================================

TEST(personas_catalog) {
    CHECK_EQ(persona::kVoiceCount, (size_t)30);
    CHECK(persona::findVoice("aoede") != nullptr);
    CHECK(persona::findVoice("Sulafat")->gender == persona::kFemale);
    CHECK(persona::findVoice("Nobody") == nullptr);
    size_t female = 0;
    for (size_t i = 0; i < persona::kVoiceCount; i++) female += persona::kVoices[i].gender == persona::kFemale;
    CHECK_EQ(female, (size_t)14);

    CHECK(persona::findPersonality("tutor") >= 0);
    CHECK(persona::findPersonality("สายฮา") >= 0);
    CHECK_EQ(persona::findPersonality("evil"), -1);

    const persona::Profile* p = persona::findProfile("มะปราง");
    CHECK(p && strcmp(p->id, "maprang") == 0);
    CHECK(persona::findProfile("LINA") != nullptr);
    CHECK(persona::findProfile("น้องมะปรางหน่อย") != nullptr);  // name inside a phrase
    for (size_t i = 0; i < persona::kProfileCount; i++) {
        CHECK(persona::findVoice(persona::kProfiles[i].voice) != nullptr);
        CHECK(persona::findPersonality(persona::kProfiles[i].personality) >= 0);
        CHECK(persona::kProfiles[i].eyeColor < persona::kEyeColorCount);
    }
    CHECK_EQ(persona::parseGender("ผู้หญิง"), persona::kFemale);
    CHECK_EQ(persona::parseGender("male"), persona::kMale);
    CHECK_EQ(persona::parseGender("?"), persona::kNeutral);
    CHECK(persona::findEyeColor("ชมพู") >= 0);
}

// ============================================================
// Scheduler
// ============================================================

TEST(scheduler_parse_when) {
    char buf[24];
    uint32_t t = sched::parseWhen("2025-10-14 18:30", kNow, kOff);
    timefmt::formatDateTime(t, kOff, buf, sizeof(buf));
    CHECK(strcmp(buf, "2025-10-14 18:30") == 0);

    t = sched::parseWhen("07:00", kNow, kOff);  // already passed today -> tomorrow
    timefmt::formatDateTime(t, kOff, buf, sizeof(buf));
    CHECK(strcmp(buf, "2025-10-15 07:00") == 0);

    t = sched::parseWhen("20:15", kNow, kOff);  // later today
    timefmt::formatDateTime(t, kOff, buf, sizeof(buf));
    CHECK(strcmp(buf, "2025-10-14 20:15") == 0);

    t = sched::parseWhen("พรุ่งนี้ 20:15", kNow, kOff);
    timefmt::formatDateTime(t, kOff, buf, sizeof(buf));
    CHECK(strcmp(buf, "2025-10-15 20:15") == 0);

    CHECK_EQ(sched::parseWhen("2025-10-14 09:00", kNow, kOff), 0u);  // past
    CHECK_EQ(sched::parseWhen("25:00", kNow, kOff), 0u);
    CHECK_EQ(sched::parseWhen("soon", kNow, kOff), 0u);
    CHECK_EQ(sched::parseWhen("08:00", 0, kOff), 0u);  // clock not synced

    // Friday 2025-10-17 07:00 -> next weekday is Monday 2025-10-20
    const uint32_t fri = sched::parseWhen("2025-10-17 07:00", kNow, kOff);
    timefmt::formatDateTime(sched::nextOccurrence(fri, sched::Repeat::Weekdays, kOff), kOff, buf, sizeof(buf));
    CHECK(strcmp(buf, "2025-10-20 07:00") == 0);
    CHECK_EQ(sched::nextOccurrence(fri, sched::Repeat::Weekly, kOff), fri + 7 * 86400u);
}

TEST(scheduler_fire_and_persist) {
    const std::string dir = tempDir("sched");
    const std::string path = dir + "/reminders.json";
    uint32_t daily = 0;
    {
        sched::Scheduler s(kOff);
        CHECK(s.open(path.c_str()));
        CHECK(s.addTimer(kNow, 300, "ต้มไข่") > 0);
        daily = s.addReminder(sched::parseWhen("17:00", kNow, kOff), sched::Repeat::Daily, "กินยา");
        CHECK(daily > 0);
        CHECK(s.addReminder(sched::parseWhen("2025-10-20 09:00", kNow, kOff), sched::Repeat::None, "ประชุม") > 0);
        CHECK_EQ(s.items().size(), (size_t)3);
        CHECK(s.items().front().timer);  // sorted: timer (16:05) first
        CHECK_EQ(s.addTimer(kNow, 0, "x"), 0u);
    }
    {
        sched::Scheduler s(kOff);
        CHECK(s.open(path.c_str()));
        CHECK_EQ(s.items().size(), (size_t)3);
        std::vector<sched::Reminder> fired;
        CHECK_EQ(s.collectDue(kNow + 100, fired), (size_t)0);
        CHECK_EQ(s.collectDue(kNow + 3700, fired), (size_t)2);  // 16:05 timer + 17:00 daily
        CHECK_EQ(s.items().size(), (size_t)2);                  // daily stays, rescheduled
        const sched::Reminder* d = s.find(daily);
        char buf[24];
        timefmt::formatDateTime(d ? d->due : 0, kOff, buf, sizeof(buf));
        CHECK(strcmp(buf, "2025-10-15 17:00") == 0);
        // T141: edited from the alerts screen
        CHECK(s.update(daily, d->due + 1800, sched::Repeat::Weekdays, "กินยาหลังอาหาร", kNow));
        d = s.find(daily);
        CHECK(d && d->repeat == sched::Repeat::Weekdays && d->label == PsString("กินยาหลังอาหาร"));
        timefmt::formatDateTime(d->due, kOff, buf, sizeof(buf));
        CHECK(strcmp(buf, "2025-10-15 17:30") == 0);
        CHECK(s.update(daily, 0, sched::Repeat::Daily, nullptr, kNow) && s.find(daily)->label == PsString("กินยาหลังอาหาร"));
        CHECK(!s.update(daily, kNow - 60, sched::Repeat::Daily, "x", kNow));  // the past
        CHECK(!s.update(9999, kNow + 60, sched::Repeat::None, "x", kNow));
        CHECK(s.cancel(daily));
        CHECK(!s.cancel(daily));
        CHECK_EQ(s.cancelAll(), (size_t)1);
    }
    {
        sched::Scheduler s(kOff);
        s.open(path.c_str());
        CHECK(s.items().empty());
    }
}

// ============================================================
// To-do list
// ============================================================

TEST(task_list) {
    const std::string dir = tempDir("tasks");
    const std::string path = dir + "/tasks.json";
    uint32_t milk = 0, tax = 0;
    {
        todo::TaskList t;
        CHECK(t.open(path.c_str()));
        milk = t.add("ซื้อนม", 2, 0, kNow);
        tax = t.add("ยื่นภาษี", 1, kNow + 86400, kNow + 1);
        CHECK(t.add("   ", 2, 0, kNow) == 0);
        CHECK_EQ(t.openCount(), (size_t)2);
        auto l = t.list(false);
        CHECK(l.size() == 2 && l[0]->id == tax);  // high priority first
        CHECK(t.setDone(milk, true, kNow + 10));
        CHECK_EQ(t.openCount(), (size_t)1);
        CHECK(t.rename(tax, "ยื่นภาษีออนไลน์"));
    }
    {
        todo::TaskList t;
        t.open(path.c_str());
        CHECK_EQ(t.size(), (size_t)2);
        CHECK(t.find(tax) && t.find(tax)->title == "ยื่นภาษีออนไลน์");
        CHECK(t.find(milk) && t.find(milk)->done);
        CHECK_EQ(t.list(false).size(), (size_t)1);
        CHECK_EQ(t.purgeDone(kNow + 40 * 86400, 30), (size_t)1);
        CHECK(t.remove(tax));
        CHECK_EQ(t.size(), (size_t)0);
    }
}

// ============================================================
// Tool layer
// ============================================================

class MockDevice : public DeviceOps {
public:
    uint32_t now = kNow;
    int volumeLevel = 70, brightnessLevel = 80;
    std::string led, expression, voice = "Aoede", agentName = "ไข่มุก", userName;
    bool sleepRequested = false;
    int applied = 0;

    uint32_t nowEpoch() override { return now; }
    bool setLedColor(const char* color) override { return led = color, true; }
    int setVolume(int level) override { return volumeLevel = level; }
    int setBrightness(int level) override { return brightnessLevel = level; }
    int volume() override { return volumeLevel; }
    int brightness() override { return brightnessLevel; }
    int mic = 5, sleepMin = 3, clockMin = 5, dim = 8;
    bool powerSaveNow = false, micMuteRequested = false;
    int micGain() override { return mic; }
    void configureDevice(const DeviceChange& c, JsonObject r) override {
        if (c.micGain >= 0) mic = c.micGain;
        if (c.sleepMinutes >= 0) sleepMin = c.sleepMinutes;
        if (c.clockMinutes >= 0) clockMin = c.clockMinutes;
        if (c.dimBrightness >= 0) dim = c.dimBrightness;
        powerSaveNow = c.powerSaveNow;
        r["mic_sensitivity"] = mic;
    }
    void requestMicMute() override { micMuteRequested = true; }
    bool radioOn = true;
    bool stopRadio() override { const bool was = radioOn; radioOn = false; return was; }
    std::string radioAsked;
    const char* playRadio(const char* station, JsonObject r) override {
        radioAsked = station;
        if (!strcmp(station, "ไม่มี")) return "ไม่มีสถานีนี้ในรายการ";
        radioOn = true;
        r["station"] = "COOL Fahrenheit 93";
        return nullptr;
    }
    std::string musicAsked;
    const char* playMusic(const char* query, JsonObject r) override {
        musicAsked = query;
        if (!strcmp(query, "ไม่มี")) return "ไม่พบเพลงนี้";
        radioOn = true;
        r["song"] = "เพลงทดสอบ";
        return nullptr;
    }
    void fillStatus(JsonObject out) override { out["battery_percent"] = 80; }
    bool phoneOn = false;
    std::string navCall;
    bool phonePaired() override { return phoneOn; }
    bool clockHears = true;
    bool clockHearsVoice() override { return clockHears; }
    const char* navigateAction(const char* action, const char* to, JsonObject r) override {
        navCall = std::string(action) + ":" + to;
        if (!strcmp(action, "go") && !strcmp(to, "offline")) return "the phone is not connected";
        r["navigating"] = !strcmp(action, "go");
        return nullptr;
    }
    bool setExpression(const char* e) override { return expression = e, true; }
    void requestSleep() override { sleepRequested = true; }
    bool applyAssistantChange(const AssistantChange& c, JsonObject result) override {
        applied++;
        if (c.profile) {
            const persona::Profile* p = persona::findProfile(c.profile);
            voice = p->voice;
            agentName = p->agentName;
        }
        if (c.voice) voice = c.voice;
        if (c.agentName) agentName = c.agentName;
        if (c.userName) userName = c.userName;
        result["voice"] = voice.c_str();
        result["agent_name"] = agentName.c_str();
        return true;
    }
    void describeAssistant(JsonObject out) override {
        out["name"] = agentName.c_str();
        out["voice"] = voice.c_str();
    }
};

static bool callTool(AgentTools& tools, const char* name, const char* argsJson, JsonDocument& resp) {
    JsonDocument args;
    deserializeJson(args, argsJson);
    resp.clear();
    return tools.execute(name, args.as<JsonObjectConst>(), resp.to<JsonObject>());
}

struct ToolRig {
    ltm::MemoryStore mem;
    ltm::EpisodicLog log;
    sched::Scheduler scheduler{kOff};
    todo::TaskList tasks;
    MockDevice dev;
    AgentTools tools{mem, log, scheduler, tasks, dev, kOff};
    explicit ToolRig(const std::string& dir) {
        mem.open((dir + "/ltm.jsonl").c_str(), DirectFileSink::instance());
        log.open(dir.c_str(), DirectFileSink::instance(), kNow);
        scheduler.open((dir + "/reminders.json").c_str());
        tasks.open((dir + "/tasks.json").c_str());
    }
};

// T248: the screen / settings tools hand the board's answer back, and their arguments are checked first
TEST(screen_and_settings_tools) {
    ToolRig rig(tempDir("screenset"));
    JsonDocument r;
    CHECK(callTool(rig.tools, "screen", "{\"action\":\"status\"}", r));
    CHECK(!strcmp(r["result"]["showing"] | "", "unknown"));  // the mock board's default
    CHECK(!callTool(rig.tools, "screen", "{\"action\":\"shut\"}", r));
    CHECK(!callTool(rig.tools, "screen", "{\"action\":\"close\"}", r));  // the mock board cannot: its "why" comes back
    CHECK(!strcmp(r["error"] | "", "not available on this device"));
    CHECK(callTool(rig.tools, "settings", "{\"action\":\"get\"}", r));
    CHECK(!callTool(rig.tools, "settings", "{\"action\":\"set\",\"value\":\"5\"}", r));  // no field
    CHECK(!callTool(rig.tools, "settings", "{\"action\":\"set\",\"field\":\"micgain\"}", r));  // no value
    CHECK(strstr(r["error"] | "", "value") != nullptr);
    CHECK(!callTool(rig.tools, "settings", "{\"action\":\"change\"}", r));
}

TEST(tool_declarations_per_model) {
    ToolRig rig(tempDir("decl"));
    auto behaviors = [&](ToolBehavior b, bool search, std::string& expr, std::string& recall, size_t& count,
                         bool& hasSearch) {
        JsonDocument doc;
        rig.tools.addDeclarations(doc["tools"].to<JsonArray>(), b, search);
        JsonArrayConst tools = doc["tools"];
        hasSearch = !tools[0]["googleSearch"].isNull();
        JsonArrayConst decls = tools[hasSearch ? 1 : 0]["functionDeclarations"];
        count = decls.size();
        for (JsonObjectConst d : decls) {
            const char* beh = d["behavior"] | "(none)";
            if (!strcmp(d["name"] | "", "set_expression")) expr = beh;
            if (!strcmp(d["name"] | "", "recall_memory")) recall = beh;
        }
        return measureJson(doc);
    };
    std::string expr, recall;
    size_t count;
    bool search;
    const size_t bytes = behaviors(ToolBehavior::Blocking, true, expr, recall, count, search);
    // about_me + 24 core (T140: no set_expression) + 5 live data + 6 utilities + water + 9 finance (T142: market_chart,
    // T143: market_sentiment, T187: market_anticipation) = 46; T209: 8 of them boxed, + use_tool
    CHECK_EQ(count, (size_t)39);
    {
        JsonDocument doc;
        rig.tools.addDeclarations(doc.to<JsonArray>(), ToolBehavior::Unspecified, false, true);  // boxed ones too
        std::string names;
        for (JsonObjectConst d : doc[0]["functionDeclarations"].as<JsonArrayConst>()) names += std::string(d["name"] | "") + ",";
        for (const char* t : {"get_weather,", "get_oil_price,", "get_market_quote,", "convert_currency,", "get_news,",
                              "calculate,", "convert_units,", "get_world_time,", "get_location,", "search_knowledge,",
                              "notes,", "market_overview,", "market_analysis,", "market_scan,", "economic_calendar,",
                              "position_size,", "price_alert,", "market_chart,", "market_sentiment,", "market_anticipation,",
                              "market_signals,", "day_trade,"}) {  // (T211: the P4's two, boxed)
            CHECK(names.find(t) != std::string::npos);
        }
    }
    CHECK(search);
    CHECK(recall == "BLOCKING" && expr.empty());  // T140: set_expression not declared
    // billed every turn: keep the declarations compact (+200 for about_me, T096; +470 for water, T100 -
    // switched off with "set water 0" like the finance pack; +100 for play_radio "music" = the SD-card songs, T122;
    // +490 for market_chart, T142 - part of the finance pack too; +1040 for market_sentiment, market_chart's
    // views and price_alert's conditions, T143; +1130 for market_anticipation, T187; T209 toolbox: 8 tools boxed;
    // +930 for the P4's combined / squeeze / breakout / patterns / ai_task and the boxed market_signals + day_trade, T211;
    // +340 for the boxed live_translate + meeting_notes, T212; +290 for the boxed language_lesson, T214; +33 for
    // meeting_notes delete, T241 - still below the 18,074 before the toolbox... nearly; +280 for the boxed screen +
    // settings, T248: the assistant sees / closes the screen and reads / changes every setting)
    CHECK(bytes < 18400);
    printf("    tool declarations: %u bytes JSON\n", (unsigned)bytes);
    {
        // T209: the same tools all declared one by one (before the toolbox)
        JsonDocument all;
        rig.tools.addDeclarations(all["tools"].to<JsonArray>(), ToolBehavior::Blocking, true, true);
        for (JsonObject d : all["tools"][1]["functionDeclarations"].as<JsonArray>()) d.remove("boxed");
        const size_t unboxed = measureJson(all);
        CHECK(unboxed > bytes + 1500);
        printf("    without the toolbox: %u bytes JSON (saved %u)\n", (unsigned)unboxed, (unsigned)(unboxed - bytes));
    }

    // the phone app (wiki 18): `navigate` only once a phone was paired
    rig.dev.phoneOn = true;
    const size_t withPhone = behaviors(ToolBehavior::Blocking, true, expr, recall, count, search);
    CHECK_EQ(count, (size_t)40);
    CHECK(withPhone - bytes < 450);
    printf("    + navigate tool: %u bytes JSON\n", (unsigned)(withPhone - bytes));
    JsonDocument nr;
    CHECK(callTool(rig.tools, "navigate", "{\"action\":\"go\",\"to\":\"เซ็นทรัลเวิลด์\"}", nr));
    CHECK(rig.dev.navCall == "go:เซ็นทรัลเวิลด์" && nr["result"]["navigating"] == true);
    CHECK(!callTool(rig.tools, "navigate", "{\"action\":\"go\"}", nr));  // where to?
    CHECK(!callTool(rig.tools, "navigate", "{\"action\":\"go\",\"to\":\"offline\"}", nr));
    CHECK(callTool(rig.tools, "navigate", "{\"action\":\"status\"}", nr) && rig.dev.navCall == "status:");
    CHECK(!callTool(rig.tools, "navigate", "{\"action\":\"fly\"}", nr));
    rig.dev.phoneOn = false;

    // optional finance pack off -> 37 (no trading tools exist at all); T209: 7 boxed + use_tool = 31
    rig.tools.setFinancePack(false);
    behaviors(ToolBehavior::Blocking, false, expr, recall, count, search);
    CHECK_EQ(count, (size_t)31);
    rig.tools.setFinancePack(true);
    behaviors(ToolBehavior::Blocking, false, expr, recall, count, search);
    CHECK_EQ(count, (size_t)39);
    {
        JsonDocument doc;
        rig.tools.addDeclarations(doc.to<JsonArray>(), ToolBehavior::Unspecified, false);
        for (JsonObjectConst d : doc[0]["functionDeclarations"].as<JsonArrayConst>()) {
            CHECK(std::string(d["name"] | "").rfind("mt5", 0) != 0);
        }
    }

    behaviors(ToolBehavior::NonBlocking, false, expr, recall, count, search);
    CHECK(recall == "NON_BLOCKING" && expr.empty() && !search);
    behaviors(ToolBehavior::Unspecified, true, expr, recall, count, search);
    CHECK(recall == "(none)" && expr.empty());
}

// T071: a NON_BLOCKING call answered without "scheduling" (or with it inside "response") defaults to
// WHEN_IDLE - gemini-3.8-live then spoke its whole answer twice
// about_me is built from the declarations at call time: every declared tool is in it, nothing kept by hand
TEST(about_me_lists_what_is_declared) {
    ToolRig rig(tempDir("aboutme"));
    auto declaredNames = [&]() {  // T209: the boxed tools are abilities too
        JsonDocument doc;
        rig.tools.addDeclarations(doc.to<JsonArray>(), ToolBehavior::Unspecified, false, true);
        std::set<std::string> names;
        for (JsonObjectConst d : doc[0]["functionDeclarations"].as<JsonArrayConst>()) names.insert(d["name"] | "");
        names.erase("about_me");
        return names;
    };
    auto listedNames = [](JsonDocument& resp, std::set<std::string>& groups) {
        std::set<std::string> names;
        groups.clear();
        for (JsonObjectConst g : resp["result"]["abilities"].as<JsonArrayConst>()) {
            groups.insert(g["group"] | "");
            CHECK(g["tools"].size() > 0);  // empty sections are dropped
            for (JsonObjectConst t : g["tools"].as<JsonArrayConst>()) {
                names.insert(t["name"] | "");
                CHECK(strlen(t["does"] | "") > 5);
            }
        }
        return names;
    };

    JsonDocument r;
    std::set<std::string> groups;
    CHECK(callTool(rig.tools, "about_me", "{}", r));
    CHECK(r["result"]["assistant"]["name"] == "ไข่มุก");
    CHECK(!r["result"]["how_to_present"].isNull());
    std::set<std::string> listed = listedNames(r, groups);
    CHECK(listed == declaredNames());
    CHECK_EQ(r["result"]["tool_count"].as<size_t>(), listed.size());
    CHECK(listed.count("about_me") == 0);
    CHECK(groups.count("finance (TradingView data)") == 1);
    CHECK(groups.count("connected hardware, car and phone") == 0);  // nothing connected in the rig
    CHECK(r["result"]["connected"]["google_search"] == false);
    const size_t bytes = measureJson(r);
    CHECK(bytes < 8000);  // one function response, not billed every turn
    printf("    about_me: %u tools, %u bytes JSON\n", (unsigned)listed.size(), (unsigned)bytes);

    // what changes at run time changes the answer: finance pack off, a paired phone, Search offered
    rig.tools.setFinancePack(false);
    rig.dev.phoneOn = true;
    rig.tools.setSearchOffered(true);
    CHECK(callTool(rig.tools, "about_me", "{}", r));
    listed = listedNames(r, groups);
    CHECK(listed == declaredNames());
    CHECK(listed.count("market_analysis") == 0 && listed.count("navigate") == 1);
    CHECK(groups.count("connected hardware, car and phone") == 1);
    CHECK(r["result"]["connected"]["phone_app_paired"] == true && r["result"]["connected"]["google_search"] == true);
    rig.tools.setFinancePack(true);
    rig.dev.phoneOn = false;
    rig.tools.setSearchOffered(false);

    // the collector is off again: a later setup is not affected
    JsonDocument doc;
    rig.tools.addDeclarations(doc.to<JsonArray>(), ToolBehavior::Unspecified, false, true);
    CHECK(doc[0]["functionDeclarations"].size() == declaredNames().size() + 1);
    CHECK(listed.count(AgentTools::kBoxTool) == 0);
}

// T209 toolbox: rarely used tools are one line each in use_tool's description, called as use_tool {name, args}
TEST(toolbox_use_tool) {
    ToolRig rig(tempDir("toolbox"));
    JsonDocument doc;
    rig.tools.addDeclarations(doc.to<JsonArray>(), ToolBehavior::Blocking, false);
    std::set<std::string> names;
    std::string desc, behavior;
    for (JsonObjectConst d : doc[0]["functionDeclarations"].as<JsonArrayConst>()) {
        names.insert(d["name"] | "");
        if (!strcmp(d["name"] | "", "use_tool")) {
            desc = d["description"] | "";
            behavior = d["behavior"] | "";
            CHECK(!strcmp(d["parameters"]["required"][0] | "", "name"));
        }
    }
    CHECK(names.count("use_tool") == 1);
    CHECK(behavior == "NON_BLOCKING");  // a boxed tool may be a lookup (get_location): answered WHEN_IDLE
    CHECK(AgentTools::responseScheduling("use_tool", ToolBehavior::Blocking) == std::string("WHEN_IDLE"));
    for (const char* t : {"convert_units", "get_world_time", "get_location", "position_size", "list_assistant_options",
                          "configure_assistant", "configure_device", "control_led"}) {
        CHECK(names.count(t) == 0);                                    // not declared one by one ...
        CHECK(desc.find(std::string("\n- ") + t + "(") != std::string::npos);  // ... but listed
        CHECK_EQ(rig.tools.findTool(t), 2);
    }
    // the line carries what the declaration did: types, enums, optional, descriptions
    CHECK(desc.find("- convert_units(value#, from, to?)") == std::string::npos);  // `to` is required
    CHECK(desc.find("- convert_units(value#, from, to): ") != std::string::npos);
    CHECK(desc.find("control_led(color=red|green|blue|white|yellow|purple|orange|off|auto)") != std::string::npos);
    CHECK(desc.find("risk_percent#?") != std::string::npos);
    CHECK(desc.find("[city:") == std::string::npos);  // argument descriptions: only in a failed call's "usage"
    {
        PsString line;
        CHECK_EQ(rig.tools.findTool("get_world_time", &line), 2);
        CHECK(std::string(line.c_str()).find("[city: City or country") != std::string::npos);
    }
    CHECK_EQ(rig.tools.findTool("get_weather"), 1);
    CHECK_EQ(rig.tools.findTool("use_tool"), 1);
    CHECK_EQ(rig.tools.findTool("nope"), 0);
    printf("    use_tool description: %u bytes, %u tools boxed\n", (unsigned)desc.size(), 13u);

    // unbox: args as a JSON string (the declared type), as an object, or flattened next to "name"
    auto unbox = [&](const char* json, JsonDocument& call) {
        JsonDocument a;
        deserializeJson(a, json);
        call.clear();
        return rig.tools.unbox(a.as<JsonObjectConst>(), call.to<JsonObject>());
    };
    JsonDocument c;
    CHECK(unbox("{\"name\":\"convert_units\",\"args\":\"{\\\"value\\\":5,\\\"from\\\":\\\"km\\\",\\\"to\\\":\\\"mile\\\"}\"}", c) == nullptr);
    CHECK(c["name"] == "convert_units" && c["args"]["value"] == 5 && c["args"]["to"] == "mile");
    CHECK(unbox("{\"name\":\"get_world_time\",\"args\":{\"city\":\"London\"}}", c) == nullptr);
    CHECK(c["args"]["city"] == "London");
    CHECK(unbox("{\"name\":\"get_world_time\",\"city\":\"Tokyo\"}", c) == nullptr);
    CHECK(c["args"]["city"] == "Tokyo" && c["args"]["name"].isNull());
    CHECK(unbox("{\"name\":\"get_location\"}", c) == nullptr && c["args"].is<JsonObject>() && c["args"].size() == 0);
    CHECK(unbox("{\"name\":\"get_location\",\"args\":\"{}\"}", c) == nullptr);
    // not strict JSON: 'quotes' and key=value / key: value pairs are read too (one 3.8 Live call needed a retry)
    CHECK(unbox("{\"name\":\"get_world_time\",\"args\":\"city=London\"}", c) == nullptr && c["args"]["city"] == "London");
    CHECK(unbox("{\"name\":\"convert_units\",\"args\":\"value=3, from=rai, to=sqm\"}", c) == nullptr);
    CHECK(c["args"]["value"] == 3 && c["args"]["from"] == "rai" && c["args"]["to"] == "sqm");
    CHECK(unbox("{\"name\":\"convert_units\",\"args\":\"{'value': 2.5, 'from': 'mile', 'to': 'km'}\"}", c) == nullptr);
    CHECK(c["args"]["value"] == 2.5 && c["args"]["to"] == "km");
    CHECK(unbox("{\"name\":\"position_size\",\"args\":\"{balance: 1000, entry: 3860, stop_loss: 3850, symbol: OANDA:XAUUSD}\"}", c) == nullptr);
    CHECK(c["args"]["balance"] == 1000 && c["args"]["stop_loss"] == 3850 && c["args"]["symbol"] == "OANDA:XAUUSD");
    CHECK(unbox("{\"name\":\"get_world_time\",\"args\":\"London please\"}", c) != nullptr);  // no key at all
    CHECK(unbox("{\"name\":\"get_weather\",\"args\":\"{}\"}", c) != nullptr);   // a normal tool: call it directly
    CHECK(unbox("{\"name\":\"fly_drone\"}", c) != nullptr);
    CHECK(unbox("{}", c) != nullptr);

    // a boxed tool runs through the same handler; a failed call gets its line back as "usage"
    CHECK(unbox("{\"name\":\"control_led\",\"args\":\"{\\\"color\\\":\\\"blue\\\"}\"}", c) == nullptr);
    JsonDocument r;
    CHECK(rig.tools.execute(c["name"], c["args"].as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(unbox("{\"name\":\"control_led\",\"args\":\"{\\\"color\\\":\\\"pink\\\"}\"}", c) == nullptr);
    r.clear();
    CHECK(!rig.tools.execute(c["name"], c["args"].as<JsonObjectConst>(), r.to<JsonObject>()));
    rig.tools.boxUsage("control_led", r.as<JsonObject>());
    CHECK(std::string(r["usage"] | "").rfind("control_led(color=", 0) == 0);
    r.clear();
    rig.tools.boxUsage("get_weather", r.to<JsonObject>());  // declared: the model has its schema
    CHECK(r["usage"].isNull());

    // console `tools` (PC Studio's tester): every tool as a declaration, the boxed ones marked, no use_tool
    JsonDocument all;
    rig.tools.addDeclarations(all.to<JsonArray>(), ToolBehavior::Unspecified, false, true);
    size_t boxedCount = 0, total = 0;
    bool hasUse = false;
    for (JsonObjectConst d : all[0]["functionDeclarations"].as<JsonArrayConst>()) {
        total++;
        boxedCount += d["boxed"] | false;
        hasUse |= !strcmp(d["name"] | "", "use_tool");
    }
    CHECK_EQ(boxedCount, (size_t)15);  // T211: + market_signals, day_trade; T212: + live_translate, meeting_notes;
    CHECK_EQ(total, (size_t)53);       // T214: + language_lesson; T248: + screen, settings
    CHECK(!hasUse);

    // finance pack off: position_size leaves the box with it
    rig.tools.setFinancePack(false);
    CHECK_EQ(rig.tools.findTool("position_size"), 0);
    rig.tools.setFinancePack(true);
}

TEST(tool_response_scheduling) {
    auto sched = [](const char* name, ToolBehavior b) {
        const char* s = AgentTools::responseScheduling(name, b);
        return std::string(s ? s : "(none)");
    };
    CHECK(sched("set_expression", ToolBehavior::Blocking) == "SILENT");
    CHECK(sched("get_weather", ToolBehavior::Blocking) == "WHEN_IDLE");  // T110: background lookup on 3.8 Live
    CHECK(sched("water", ToolBehavior::Blocking) == "WHEN_IDLE");
    CHECK(sched("recall_memory", ToolBehavior::Blocking) == "(none)");   // BLOCKING: the server ignores it
    CHECK(sched("calculate", ToolBehavior::Blocking) == "(none)");       // a web-task tool, but instant
    CHECK(sched("get_weather", ToolBehavior::NonBlocking) == "(none)");  // extended thinking: not supported
    CHECK(sched("set_expression", ToolBehavior::NonBlocking) == "(none)");
    CHECK(sched("set_expression", ToolBehavior::Unspecified) == "(none)");  // 3.1: no async calls
    CHECK(sched(nullptr, ToolBehavior::Blocking) == "(none)");
    CHECK(!AgentTools::isBackgroundTool(nullptr));
    CHECK(!AgentTools::isBackgroundTool("save_memory"));

    // 3.8 Live: every tool declared NON_BLOCKING gets a scheduling, and only those; the async ones are the silent
    // and background tools - memory, timers, device control and quick web-task tools stay BLOCKING
    ToolRig rig(tempDir("sched"));
    JsonDocument doc;
    rig.tools.addDeclarations(doc.to<JsonArray>(), ToolBehavior::Blocking, false);
    size_t nonBlocking = 0, background = 0;
    bool weatherAsync = false, recallBlocking = false, calcBlocking = false;
    for (JsonObjectConst d : doc[0]["functionDeclarations"].as<JsonArrayConst>()) {
        const char* name = d["name"] | "";
        const bool async = !strcmp(d["behavior"] | "", "NON_BLOCKING");
        nonBlocking += async;
        background += AgentTools::isBackgroundTool(name);
        CHECK(async == (AgentTools::responseScheduling(name, ToolBehavior::Blocking) != nullptr));
        CHECK(async == (AgentTools::isSilentTool(name) || AgentTools::isBackgroundTool(name)));
        if (!strcmp(name, "get_weather")) weatherAsync = async;
        if (!strcmp(name, "recall_memory")) recallBlocking = !async;
        if (!strcmp(name, "calculate")) calcBlocking = !async;
    }
    CHECK(weatherAsync);
    CHECK(recallBlocking);
    CHECK(calcBlocking);
    CHECK(background >= 10);  // the finance + water packs are on in the rig
    CHECK_EQ(nonBlocking, background);  // T140: set_expression (the one silent tool) is no longer declared
}

TEST(tools_memory_roundtrip) {
    ToolRig rig(tempDir("toolmem"));
    JsonDocument r;
    CHECK(callTool(rig.tools, "save_memory",
                   "{\"content\":\"ผู้ใช้ชอบกินส้มตำไม่ใส่ปู\",\"category\":\"preference\",\"importance\":4}", r));
    const uint32_t id = r["result"]["memory_id"] | 0u;
    CHECK(id > 0);
    CHECK(callTool(rig.tools, "recall_memory", "{\"query\":\"ส้มตำ\"}", r));
    CHECK_EQ(r["result"]["count"] | 0, 1);
    CHECK(strcmp(r["result"]["memories"][0]["saved"] | "", "2025-10-14") == 0);
    CHECK(callTool(rig.tools, "save_relation", "{\"subject\":\"ผู้ใช้\",\"relation\":\"มีแมวชื่อ\",\"object\":\"ส้มจี๊ด\"}", r));
    const std::string forget = "{\"memory_id\":" + std::to_string(id) + "}";
    CHECK(callTool(rig.tools, "forget_memory", forget.c_str(), r));
    CHECK(strcmp(r["result"]["deleted_content"] | "", "ผู้ใช้ชอบกินส้มตำไม่ใส่ปู") == 0);
    CHECK(!callTool(rig.tools, "forget_memory", "{\"memory_id\":9999}", r));

    rig.log.append('u', "ช่วยเตือนเรื่องจ่ายค่าไฟด้วย", kNow);
    CHECK(callTool(rig.tools, "recall_conversation", "{\"query\":\"ค่าไฟ\"}", r));
    CHECK_EQ(r["result"]["count"] | 0, 1);
}

TEST(tools_time_and_tasks) {
    ToolRig rig(tempDir("tooltime"));
    JsonDocument r;
    CHECK(callTool(rig.tools, "set_timer", "{\"minutes\":5,\"label\":\"ต้มมาม่า\"}", r));
    CHECK_EQ(r["result"]["rings_in_seconds"] | 0, 300);
    CHECK(strcmp(r["result"]["rings_at"] | "", "2025-10-14 16:05") == 0);
    CHECK(!callTool(rig.tools, "set_timer", "{}", r));

    CHECK(callTool(rig.tools, "set_reminder", "{\"when\":\"07:30\",\"label\":\"ตื่นนอน\",\"repeat\":\"weekdays\"}", r));
    CHECK(strcmp(r["result"]["due"] | "", "2025-10-15 07:30") == 0);
    CHECK(!callTool(rig.tools, "set_reminder", "{\"when\":\"yesterday\",\"label\":\"x\"}", r));

    CHECK(callTool(rig.tools, "list_reminders", "{}", r));
    CHECK_EQ(r["result"]["count"] | 0, 2);
    CHECK(strcmp(r["result"]["items"][0]["type"] | "", "timer") == 0);
    CHECK_EQ(r["result"]["items"][0]["in_minutes"] | 0, 5);
    const uint32_t rid = r["result"]["items"][1]["id"] | 0u;
    CHECK(callTool(rig.tools, "cancel_reminder", ("{\"id\":" + std::to_string(rid) + "}").c_str(), r));
    CHECK(callTool(rig.tools, "cancel_reminder", "{\"all\":true}", r));
    CHECK_EQ(r["result"]["cancelled"] | 0, 1);

    rig.dev.now = 0;  // clock not synced
    CHECK(!callTool(rig.tools, "set_timer", "{\"minutes\":1}", r));
    CHECK(strcmp(r["error"] | "", "clock not synced yet") == 0);
    rig.dev.now = kNow;

    CHECK(callTool(rig.tools, "add_task", "{\"title\":\"ซื้อของขวัญวันเกิดแม่\",\"priority\":1,\"due\":\"2025-10-20 18:00\"}", r));
    const uint32_t tid = r["result"]["id"] | 0u;
    CHECK(callTool(rig.tools, "add_task", "{\"title\":\"ล้างรถ\"}", r));
    CHECK_EQ(r["result"]["open_tasks"] | 0, 2);
    CHECK(callTool(rig.tools, "list_tasks", "{}", r));
    CHECK(strcmp(r["result"]["tasks"][0]["title"] | "", "ซื้อของขวัญวันเกิดแม่") == 0);
    CHECK(strcmp(r["result"]["tasks"][0]["due"] | "", "2025-10-20 18:00") == 0);
    CHECK(callTool(rig.tools, "update_task", ("{\"id\":" + std::to_string(tid) + ",\"action\":\"done\"}").c_str(), r));
    CHECK_EQ(r["result"]["open_tasks"] | 0, 1);
    CHECK(!callTool(rig.tools, "update_task", "{\"id\":999,\"action\":\"done\"}", r));
    CHECK(!callTool(rig.tools, "add_task", "{\"title\":\"x\",\"due\":\"someday\"}", r));
}

TEST(tools_assistant_and_device) {
    ToolRig rig(tempDir("toolasst"));
    JsonDocument r;
    CHECK(callTool(rig.tools, "configure_assistant", "{\"profile\":\"มะปราง\"}", r));
    CHECK(rig.dev.voice == "Leda");
    CHECK(strcmp(r["result"]["agent_name"] | "", "มะปราง") == 0);
    CHECK(callTool(rig.tools, "configure_assistant", "{\"voice\":\"puck\",\"user_name\":\"โจ\"}", r));
    CHECK(rig.dev.voice == "Puck" && rig.dev.userName == "โจ");
    CHECK(!callTool(rig.tools, "configure_assistant", "{\"voice\":\"HAL9000\"}", r));
    CHECK(!callTool(rig.tools, "configure_assistant", "{}", r));
    CHECK(!callTool(rig.tools, "configure_assistant", "{\"personality\":\"evil\"}", r));
    CHECK_EQ(rig.dev.applied, 2);

    CHECK(callTool(rig.tools, "list_assistant_options", "{\"kind\":\"voices\"}", r));
    CHECK_EQ(r["result"]["options"].size(), (size_t)30);
    CHECK(callTool(rig.tools, "list_assistant_options", "{\"kind\":\"profiles\"}", r));
    CHECK_EQ(r["result"]["options"].size(), persona::kProfileCount);
    CHECK(!callTool(rig.tools, "list_assistant_options", "{\"kind\":\"cars\"}", r));

    CHECK(callTool(rig.tools, "set_expression", "{\"emotion\":\"love\"}", r));
    CHECK(rig.dev.expression == "love");
    CHECK(!callTool(rig.tools, "set_expression", "{\"emotion\":\"hungry\"}", r));

    CHECK(callTool(rig.tools, "set_brightness", "{\"level\":1}", r));
    CHECK_EQ(rig.dev.brightnessLevel, 5);
    CHECK(callTool(rig.tools, "set_volume", "{\"level\":150}", r));
    CHECK_EQ(rig.dev.volumeLevel, 100);
    // relative control by voice: "ลดเสียงลงหน่อย" / "เพิ่มความสว่าง"
    CHECK(callTool(rig.tools, "set_volume", "{\"change\":-30}", r));
    CHECK_EQ(rig.dev.volumeLevel, 70);
    CHECK_EQ(r["result"]["previous"] | 0, 100);
    CHECK(callTool(rig.tools, "set_volume", "{\"change\":-90}", r));
    CHECK_EQ(rig.dev.volumeLevel, 0);
    CHECK(callTool(rig.tools, "set_brightness", "{\"change\":20}", r));
    CHECK_EQ(rig.dev.brightnessLevel, 25);
    CHECK(!callTool(rig.tools, "set_brightness", "{}", r));
    CHECK(callTool(rig.tools, "configure_device", "{\"mic_change\":1,\"clock_minutes\":10,\"dim_brightness\":200}", r));
    CHECK_EQ(rig.dev.mic, 6);
    CHECK_EQ(rig.dev.clockMin, 10);
    CHECK_EQ(rig.dev.dim, 60);
    CHECK(callTool(rig.tools, "rest_screen", "{}", r));  // "พักหน้าจอ"
    CHECK(rig.dev.powerSaveNow);
    CHECK(strstr(r["result"]["status"] | "", "wake word or a tap"));
    // wake mode "loudness": the clock's mic is off - the model must not promise that speaking wakes it
    rig.dev.clockHears = false;
    CHECK(callTool(rig.tools, "rest_screen", "{}", r));
    CHECK(strstr(r["result"]["status"] | "", "ONLY A TAP") && !strstr(r["result"]["status"] | "", "wake word or a tap"));
    rig.dev.clockHears = true;
    CHECK(!callTool(rig.tools, "configure_device", "{}", r));
    CHECK(callTool(rig.tools, "mute_microphone", "{}", r));
    CHECK(rig.dev.micMuteRequested);
    CHECK(callTool(rig.tools, "play_radio", "{\"station\":\"คูล 93\"}", r));  // local tool: station list on the device
    CHECK(rig.dev.radioAsked == "คูล 93");
    CHECK(strcmp(r["result"]["station"] | "", "COOL Fahrenheit 93") == 0);
    CHECK(!callTool(rig.tools, "play_radio", "{\"station\":\"ไม่มี\"}", r));
    CHECK(callTool(rig.tools, "play_radio", "{}", r));  // empty = last station
    CHECK(rig.dev.radioAsked.empty());
    // T122: songs on the SD card go through play_radio too ("music"), never as a station name
    rig.dev.radioAsked = "unchanged";
    CHECK(callTool(rig.tools, "play_radio", "{\"music\":\"คิดถึง\"}", r));
    CHECK(rig.dev.musicAsked == "คิดถึง");
    CHECK(rig.dev.radioAsked == "unchanged");
    CHECK(strcmp(r["result"]["song"] | "", "เพลงทดสอบ") == 0);
    CHECK(callTool(rig.tools, "play_radio", "{\"music\":\"*\"}", r));
    CHECK(rig.dev.musicAsked == "*");
    CHECK(!callTool(rig.tools, "play_radio", "{\"music\":\"ไม่มี\"}", r));
    CHECK(callTool(rig.tools, "stop_radio", "{}", r));
    CHECK(r["result"]["was_playing"] | false);
    CHECK(!rig.dev.radioOn);
    CHECK(callTool(rig.tools, "control_led", "{\"color\":\"purple\"}", r));
    CHECK(!callTool(rig.tools, "control_led", "{\"color\":\"pink\"}", r));
    CHECK(callTool(rig.tools, "go_to_sleep", "{}", r));
    CHECK(rig.dev.sleepRequested);

    CHECK(callTool(rig.tools, "get_device_status", "{}", r));
    CHECK(strcmp(r["result"]["weekday"] | "", "อังคาร") == 0);
    CHECK(strcmp(r["result"]["assistant"]["voice"] | "", "Puck") == 0);
    CHECK_EQ(r["result"]["battery_percent"] | 0, 80);

    CHECK(!callTool(rig.tools, "self_destruct", "{}", r));
    CHECK(strcmp(r["error"] | "", "unknown function") == 0);
}

// ============================================================
// Model fallback
// ============================================================

#include "ai/ModelFallback.h"

TEST(model_fallback) {
    using fallback::Failure;
    CHECK(fallback::classifyClose(1011, "Internal error") == Failure::Unavailable);
    CHECK(fallback::classifyClose(1008, "Quota exceeded for metric generate_content_requests") == Failure::Quota);
    CHECK(fallback::classifyClose(1008, "API key not valid. Please pass a valid API key.") == Failure::Auth);
    CHECK(fallback::classifyClose(1008, "models/foo is not found for API version v1beta") == Failure::NotFound);
    CHECK(fallback::classifyClose(1006, "") == Failure::Transient);
    CHECK(fallback::classifyClose(1000, "") == Failure::None);
    CHECK(fallback::classifyHttp(429, "{}") == Failure::Quota);
    CHECK(fallback::classifyHttp(503, "overloaded") == Failure::Unavailable);
    CHECK(fallback::classifyHttp(403, "") == Failure::Auth);
    CHECK(fallback::classifyHttp(404, "") == Failure::NotFound);

    fallback::ModelSelector s(3);
    s.setPreferred(0);
    const uint32_t t = 1000000;
    CHECK_EQ(s.active(t), (uint8_t)0);
    CHECK(!s.reportFailure(0, Failure::Auth, t));  // key problem: no switch
    CHECK(!s.reportFailure(0, Failure::Transient, t));
    CHECK(!s.reportFailure(0, Failure::Transient, t));
    CHECK(s.reportFailure(0, Failure::Transient, t));  // third in a row -> 2 min cool-down
    CHECK_EQ(s.active(t), (uint8_t)1);
    CHECK(s.usingFallback(t));
    CHECK_EQ(s.active(t + 121), (uint8_t)0);  // back to the preferred model

    const uint32_t u = t + 200;  // the transient cool-down is over
    CHECK(s.reportFailure(0, Failure::Quota, u));  // 10 min
    CHECK(s.reportFailure(1, Failure::NotFound, u));
    CHECK_EQ(s.active(u), (uint8_t)2);
    CHECK_EQ(s.active(u + 601), (uint8_t)0);
    s.reportFailure(0, Failure::Quota, u + 601);  // second strike: 20 min
    CHECK_EQ(s.cooldownLeft(0, u + 601), 1200u);
    s.reportFailure(2, Failure::Unavailable, u + 601);  // all three cooling down
    CHECK_EQ(s.active(u + 602), (uint8_t)2);              // recovers first (5 min)
    s.reportSuccess(0);
    CHECK_EQ(s.active(u + 602), (uint8_t)0);

    s.setPreferred(2);
    CHECK_EQ(s.active(u + 602 + 301), (uint8_t)2);
}

// Seen on the device (2026-10-14): a key without quota closes every live model with
// 1011 "You exceeded your current quota". The selector must report "all down" so the
// agent pauses instead of cycling, and a later transient error must not shorten the pause.
// T144: the live fallback skips Extended Thinking until 3.1 Flash Live is out too
TEST(model_fallback_order) {
    using fallback::Failure;
    fallback::ModelSelector s(3);
    const uint8_t order[] = {0, 2, 1};
    s.setOrder(order, 3);
    const uint32_t t = 2000000;
    CHECK(s.reportFailure(0, Failure::Unavailable, t));
    CHECK_EQ(s.active(t), (uint8_t)2);  // not 1
    CHECK(s.reportFailure(2, Failure::Unavailable, t));
    CHECK_EQ(s.active(t), (uint8_t)1);  // the last resort
    s.reset();
    s.setPreferred(1);  // the user picked Extended Thinking: it stays theirs, then 3.8 Live, then 3.1
    CHECK_EQ(s.active(t), (uint8_t)1);
    CHECK(s.reportFailure(1, Failure::Unavailable, t));
    CHECK_EQ(s.active(t), (uint8_t)0);
    const uint8_t bad[] = {0, 0, 1};  // a model twice: ignored (index order stays)
    fallback::ModelSelector d(3);
    d.setOrder(bad, 3);
    CHECK(d.reportFailure(0, Failure::Unavailable, t));
    CHECK_EQ(d.active(t), (uint8_t)1);

    // T266: 5-model selector (0=Live38, 1=Live38Thinking, 2=FlashLive31, 3=Live4, 4=Live4Thinking)
    fallback::ModelSelector s5(5);
    const uint8_t order5[] = {3, 0, 2, 4, 1};
    s5.setOrder(order5, 5);
    s5.setPreferred(3);  // Gemini 4 Live
    CHECK_EQ(s5.active(t), (uint8_t)3);
    CHECK(s5.reportFailure(3, Failure::Unavailable, t));
    CHECK_EQ(s5.active(t), (uint8_t)0);  // -> 3.8 Live
    CHECK(s5.reportFailure(0, Failure::Unavailable, t));
    CHECK_EQ(s5.active(t), (uint8_t)2);  // -> 3.1 Flash Live
    CHECK(s5.reportFailure(2, Failure::Unavailable, t));
    CHECK_EQ(s5.active(t), (uint8_t)4);  // -> 4 Live Thinking
    CHECK(s5.reportFailure(4, Failure::Unavailable, t));
    CHECK_EQ(s5.active(t), (uint8_t)1);  // -> 3.8 Extended Thinking
}

TEST(model_fallback_key_wide_quota) {
    using fallback::Failure;
    const char* reason = "You exceeded your current quota, please check your plan and billing details. For more";
    CHECK(fallback::classifyClose(1011, reason) == Failure::Quota);

    fallback::ModelSelector s(3);
    const uint32_t t = 5000;
    CHECK(!s.allCoolingDown(t));
    CHECK_EQ(s.nextRecoveryIn(t), 0u);
    CHECK(s.reportFailure(0, Failure::Quota, t));
    CHECK(!s.allCoolingDown(t));
    CHECK(s.reportFailure(1, Failure::Quota, t + 2));
    s.reportFailure(2, Failure::Quota, t + 4);
    CHECK(s.allCoolingDown(t + 4));
    CHECK(s.lastFailure() == Failure::Quota);
    CHECK_EQ(s.nextRecoveryIn(t + 4), 596u);  // model 0 recovers first
    CHECK_EQ(s.active(t + 4), (uint8_t)0);

    // the disconnect that follows a close frame used to count as "transient" and replace the
    // 10-min quota cool-down with a 2-min one
    s.reportFailure(0, Failure::Transient, t + 5);
    s.reportFailure(0, Failure::Transient, t + 5);
    s.reportFailure(0, Failure::Transient, t + 5);
    CHECK_EQ(s.cooldownLeft(0, t + 5), 595u);

    CHECK(!s.allCoolingDown(t + 601));  // pause over: try again
    CHECK_EQ(s.active(t + 601), (uint8_t)0);
    s.reportFailure(0, Failure::Quota, t + 601);  // second strike: 20 min
    CHECK_EQ(s.cooldownLeft(0, t + 601), 1200u);

    // 1008 after waking from sleep with an old resumption handle: not the model's fault (it used
    // to be classified NotFound and put two models on a 24-h cool-down)
    CHECK(fallback::classifyClose(1008, "BidiGenerateContent session not found or expired") ==
          Failure::SessionExpired);
    // T111: resumed while the server still held the dropped link - a fresh session at once, no model penalty
    CHECK(fallback::classifyClose(1008, "BidiGenerateContent session is already connected to an existing client") ==
          Failure::SessionExpired);
    CHECK(fallback::classifyClose(1008, "models/foo is not found for API version v1beta") == Failure::NotFound);
    // bare 1008 = server hiccup, not a missing model (used to cost the model a 24-h cool-down)
    CHECK(fallback::classifyClose(1008, "The operation was aborted.") == Failure::Transient);
    const uint32_t before = s.cooldownLeft(1, t + 601);
    CHECK(!s.reportFailure(1, Failure::SessionExpired, t + 601));
    CHECK_EQ(s.cooldownLeft(1, t + 601), before);  // no penalty

    s.reset();  // new API key
    CHECK(!s.allCoolingDown(t + 602));
    CHECK_EQ(s.active(t + 602), (uint8_t)0);
    CHECK(s.lastFailure() == Failure::None);
    s.reportFailure(0, Failure::Quota, t + 603);
    CHECK_EQ(s.cooldownLeft(0, t + 603), 600u);  // strikes were cleared too
}

// ============================================================
// Consolidation helpers
// ============================================================

#include "agent/Consolidation.h"

TEST(consolidation_prompt_and_parse) {
    std::vector<ltm::Turn> turns;
    auto add = [&](char r, const char* t) {
        ltm::Turn x;
        x.role = r;
        x.text = t;
        turns.push_back(x);
    };
    add('u', "สวัสดี");
    add('a', "สวัสดีค่ะ");
    PsString prompt;
    CHECK(!consolidate::buildUserPrompt("", turns, 2, 4000, prompt));  // only one user turn
    add('u', "ฉันเพิ่งย้ายไปอยู่เชียงใหม่ ทำงานที่ร้านกาแฟ");
    add('a', "ยินดีด้วยค่ะ");
    CHECK(consolidate::buildUserPrompt("- ผู้ใช้ชื่อโจ\n", turns, 2, 4000, prompt));
    CHECK(prompt.find("Known memories:\n- ผู้ใช้ชื่อโจ") != PsString::npos);
    CHECK(prompt.find("User: ฉันเพิ่งย้ายไปอยู่เชียงใหม่") != PsString::npos);
    CHECK(consolidate::buildUserPrompt("", turns, 2, 120, prompt));  // byte budget keeps the newest turns
    CHECK(prompt.find("สวัสดีค่ะ") == PsString::npos);

    JsonDocument schema;
    consolidate::buildSchema(schema.to<JsonObject>());
    CHECK(strcmp(schema["properties"]["facts"]["items"]["properties"]["category"]["enum"][0] | "", "profile") == 0);

    const char* answer =
        "{\"facts\":[{\"content\":\"ผู้ใช้อาศัยอยู่ที่เชียงใหม่\",\"category\":\"profile\",\"importance\":4},"
        "{\"content\":\"x\",\"category\":\"other\",\"importance\":1},"
        "{\"content\":\"ผู้ใช้ทำงานที่ร้านกาแฟ\",\"category\":\"bogus\",\"importance\":9}],"
        "\"relations\":[{\"subject\":\"ผู้ใช้\",\"relation\":\"ทำงานที่\",\"object\":\"ร้านกาแฟ\"},{\"subject\":\"\"}]}";
    std::vector<consolidate::Fact> facts;
    std::vector<consolidate::Relation> rels;
    CHECK(consolidate::parseResult(answer, strlen(answer), facts, rels));
    CHECK_EQ(facts.size(), (size_t)2);  // "x" too short
    CHECK(facts.size() == 2 && facts[1].category == ltm::Category::Other &&
          facts[1].importance == consolidate::kMaxImportance);  // 9 -> capped (not a core memory)
    CHECK(facts.size() == 2 && facts[0].importance == consolidate::kMaxImportance);  // 4 -> 3 too
    CHECK(strstr(consolidate::systemPrompt(), "radio/TV") != nullptr);
    CHECK_EQ(rels.size(), (size_t)1);
    CHECK(!consolidate::parseResult("not json", 8, facts, rels));

    consolidate::RateLimiter rl(300, 2, 7 * 3600);
    const uint32_t t = 1760432400;
    CHECK(rl.allowed(t));
    rl.record(t);
    CHECK(!rl.allowed(t + 100));
    CHECK(rl.allowed(t + 301));
    rl.record(t + 301);
    CHECK(!rl.allowed(t + 1000));  // daily cap of 2
    CHECK(rl.allowed(t + 86400));  // next day
    rl.backoff(t + 86400, 600);
    CHECK(!rl.allowed(t + 86400 + 10));
}

TEST(memory_clear_all) {
    const std::string dir = tempDir("clear");
    ltm::MemoryStore m;
    m.open((dir + "/ltm.jsonl").c_str(), DirectFileSink::instance());
    const uint32_t a = m.addFact("ผู้ใช้ชอบแมว", ltm::Category::Preference, 3, kNow);
    CHECK(m.clearAll());
    CHECK_EQ(m.size(), (size_t)0);
    CHECK(m.addFact("ผู้ใช้ชอบหมา", ltm::Category::Preference, 3, kNow) > a);  // ids never reused
    ltm::MemoryStore m2;
    m2.open((dir + "/ltm.jsonl").c_str(), DirectFileSink::instance());
    CHECK_EQ(m2.size(), (size_t)1);

    ltm::EpisodicLog log;
    log.open(dir.c_str(), DirectFileSink::instance(), kNow);
    log.append('u', "ทดสอบ", kNow);
    log.append('u', "ทดสอบสอง", kNow + 86400);
    CHECK_EQ(log.clearAll(), (size_t)2);
    CHECK_EQ(log.workingSize(), (size_t)0);
    CHECK(fs::exists(dir + "/ltm.jsonl"));  // not an episode file
}

// ============================================================
// Local tools: calculate / convert_units
// ============================================================

#include "util/Calc.h"
#include "util/Units.h"

static bool near(double a, double b, double eps = 1e-6) { return fabs(a - b) <= eps * (1 + fabs(b)); }

TEST(calc_expressions) {
    double v;
    const char* err = nullptr;
    CHECK(calc::evaluate("1 + 2 * 3", v, err) && near(v, 7));
    CHECK(calc::evaluate("(1 + 2) * 3", v, err) && near(v, 9));
    CHECK(calc::evaluate("2 ^ 3 ^ 2", v, err) && near(v, 512));  // right associative
    CHECK(calc::evaluate("-3 + 5", v, err) && near(v, 2));
    CHECK(calc::evaluate("1,234.5 * 2", v, err) && near(v, 2469));
    CHECK(calc::evaluate("200 * 15%", v, err) && near(v, 30));
    CHECK(calc::evaluate("17 % 5", v, err) && near(v, 2));
    CHECK(calc::evaluate("sqrt(16) + abs(-2)", v, err) && near(v, 6));
    CHECK(calc::evaluate("sin(30)", v, err) && near(v, 0.5));
    CHECK(calc::evaluate("2 x 3", v, err) && near(v, 6));
    CHECK(calc::evaluate("1.5e3 / 3", v, err) && near(v, 500));
    CHECK(calc::evaluate("pi * 2", v, err) && near(v, 6.283185307));
    CHECK(!calc::evaluate("1 / 0", v, err) && err);
    CHECK(!calc::evaluate("2 +", v, err));
    CHECK(!calc::evaluate("foo(3)", v, err));
    CHECK(!calc::evaluate("((((((((((((((((((((((((((((((((((((((((((1))))))))))))))))))))))))))))))))))))))))))", v, err));
}

TEST(unit_conversion) {
    double v;
    const units::Unit *a, *b;
    const char* err = nullptr;
    CHECK(units::convert(1, "ไร่", "ตารางวา", v, a, b, err) && near(v, 400));
    CHECK(units::convert(1, "ไร่", "งาน", v, a, b, err) && near(v, 4));
    CHECK(units::convert(2, "km", "เมตร", v, a, b, err) && near(v, 2000));
    CHECK(units::convert(100, "กม./ชม.", "m/s", v, a, b, err) && near(v, 27.7777778));
    CHECK(units::convert(1, "บาททอง", "g", v, a, b, err) && near(v, 15.244));
    CHECK(units::convert(37, "C", "F", v, a, b, err) && near(v, 98.6));
    CHECK(units::convert(212, "fahrenheit", "celsius", v, a, b, err) && near(v, 100));
    CHECK(units::convert(1, "Kg", "lb", v, a, b, err) && near(v, 2.20462262));
    CHECK(!units::convert(1, "kg", "km", v, a, b, err) && err);  // different kinds
    CHECK(!units::convert(1, "parsec", "km", v, a, b, err));
}

TEST(thai_gold_estimate) {
    // T110: 4,016 USD/oz at 33.72 THB/USD (2026-10-27) -> ~64,047 baht per baht weight of 96.5 % bar
    CHECK(near(units::thaiGoldPerBahtWeight(4016, 33.72), 64046.9696, 1e-6));
    CHECK(near(units::thaiGoldPerBahtWeight(1, 1), 15.244 * 0.965 / 31.1034768));
    CHECK_EQ(units::thaiGoldPerBahtWeight(0, 33.72), 0.0);  // a missing input -> no estimate
    CHECK_EQ(units::thaiGoldPerBahtWeight(4016, 0), 0.0);
    CHECK_EQ(units::thaiGoldPerBahtWeight(-1, 33.72), 0.0);
}

#include "util/SetupFile.h"

TEST(sd_setup_file) {
    const std::string path = tempDir("setup") + "/ai-setup.txt";
    {
        FILE* f = fopen(path.c_str(), "wb");
        fputs("\xEF\xBB\xBF# written with Windows Notepad\r\n", f);
        fputs("  wifi_ssid = \"Home Net 2.4G\"  \r\n", f);
        fputs("WIFI_PASSWORD=p@ss=word#1\r\n", f);
        fputs("GEMINI_API_KEY=your-gemini-api-key-here\r\n", f);  // template value -> ignored
        fputs("; a comment=ignored\n", f);
        fputs("MT5_TOKEN='tok 123'\n", f);  // key from older templates: MT5 support was removed -> ignored
        fputs("UNKNOWN=x\n", f);
        fclose(f);
    }
    setupfile::Values v;
    CHECK(setupfile::parse(path.c_str(), v));
    CHECK(std::string(v.ssid) == "Home Net 2.4G");
    CHECK(std::string(v.pass) == "p@ss=word#1");  // only the first '=' splits; '#' inside a value is kept
    CHECK(v.key[0] == '\0');
    {
        char line[] = "gemini_api_key = 'AIza key 123'";  // single quotes are stripped
        setupfile::Values q;
        CHECK(setupfile::parseLine(line, q) && std::string(q.key) == "AIza key 123");
        char legacy[] = "MT5_URL=http://192.168.1.10:8000";
        CHECK(!setupfile::parseLine(legacy, q));
    }

    setupfile::wipe(path.c_str());
    FILE* gone = fopen(path.c_str(), "rb");
    CHECK(gone == nullptr);
    if (gone) fclose(gone);

    // a file holding only template values imports nothing
    {
        FILE* f = fopen(path.c_str(), "wb");
        fputs("WIFI_SSID=<your Wi-Fi name>\nWIFI_PASSWORD=YourWiFiPassword\nGEMINI_API_KEY=your-gemini-api-key-here\n", f);
        fclose(f);
    }
    setupfile::Values t;
    CHECK(!setupfile::parse(path.c_str(), t));
    CHECK(!setupfile::parse((path + ".missing").c_str(), t));

    // real values that merely look like templates are kept
    {
        FILE* f = fopen(path.c_str(), "wb");
        fputs("WIFI_PASSWORD=a<b>c\nWIFI_SSID=yourhome\n", f);
        fclose(f);
    }
    setupfile::Values r;
    CHECK(setupfile::parse(path.c_str(), r));
    CHECK(std::string(r.pass) == "a<b>c");
    CHECK(std::string(r.ssid) == "yourhome");
}

#include <cmath>
#include <vector>

#include "util/RadioResampler.h"

static double toneRms(uint32_t inRate, int channels, double hz, size_t* outCount) {
    RadioResampler rs;
    rs.reset(inRate);
    std::vector<int16_t> in(inRate * channels), out(rs.maxOutput(inRate));
    for (uint32_t i = 0; i < inRate; i++) {
        const int16_t v = (int16_t)(10000 * std::sin(2 * 3.141592653589793 * hz * i / inRate));
        for (int c = 0; c < channels; c++) in[i * channels + c] = v;
    }
    const size_t n = rs.process(in.data(), inRate, channels, out.data(), out.size());
    *outCount = n;
    double e = 0;
    for (size_t i = n / 4; i < n; i++) e += (double)out[i] * out[i];  // skip the filter warm-up
    return std::sqrt(e / (n - n / 4));
}

TEST(radio_resampler) {
    size_t n = 0;
    const double pass = toneRms(44100, 2, 1000, &n);  // 1 kHz stereo 44.1 kHz -> passes
    CHECK(n >= 23990 && n <= 24010);                    // one second at 24 kHz
    CHECK(pass > 6500 && pass < 7500);                  // ~10000/sqrt(2)
    const double stop = toneRms(48000, 2, 18000, &n);  // 18 kHz would alias: removed
    CHECK(stop < pass * 0.15);
    const double up = toneRms(22050, 1, 1000, &n);      // mono 22.05 kHz is upsampled
    CHECK(n >= 23990 && n <= 24010);
    CHECK(up > 6500 && up < 7500);
}

#include "agent/SearchGate.h"

TEST(search_gate) {
    using search::Gate;
    const uint32_t E = 1800000000;  // a synced clock
    uint32_t ep = 99, pause = 0;
    uint8_t n = 0;

    // Reboot left a session open: quota with Search, quota without Search too -> not Search
    Gate g;
    CHECK(g.available(10, E));
    CHECK(g.onLiveQuota(10));            // first time: log it
    CHECK(!g.onLiveQuota(12));           // still suspect: no second log
    CHECK(!g.available(12, E));          // the retry goes without Search
    CHECK(g.onQuotaWithoutSearch(14));   // ... and fails the same way
    CHECK(g.available(15, E) && !g.confirmed(15, E));
    CHECK(!g.onQuotaWithoutSearch(16));  // not suspect any more: nothing to say
    CHECK(!g.onReadyWithoutSearch(17, E, ep, n, pause));  // a later plain session confirms nothing

    // No Search allowance: quota with Search, fine without -> confirmed 6 h, saved
    CHECK(g.onLiveQuota(30));
    CHECK(g.onReadyWithoutSearch(32, E, ep, n, pause));
    CHECK(pause == Gate::kConfirmedSec && ep == E + Gate::kConfirmedSec && n == 1);
    CHECK(!g.available(33, E + 1) && g.confirmed(33, E + 1));
    CHECK_EQ(g.secondsLeft(32, E), Gate::kConfirmedSec);

    // ... survives a reboot: before SNTP it stays off, after the deadline it comes back
    Gate b;
    b.restore(ep, n);
    CHECK(!b.available(1, 0));               // clock unknown: keep it off
    CHECK(!b.available(1, E + 60));          // still inside the pause
    CHECK(!b.savedExpired(E + 60));
    CHECK(b.savedExpired(ep) && b.available(1, ep));
    b.clearSaved();
    CHECK(b.available(1, 0));

    // ... and when it fails again the pause doubles: 12 h, 24 h, 48 h, 48 h
    for (uint32_t want : {2u, 4u, 8u, 8u}) {
        b.onLiveQuota(100);
        CHECK(b.onReadyWithoutSearch(101, E, ep, n, pause));
        CHECK_EQ(pause, Gate::kConfirmedSec * want);
        b.clearSaved();
    }
    CHECK(n == 5);
    // a session WITH Search that works: the streak starts over (and the saved state is cleared)
    CHECK(b.onReadyWithSearch());
    CHECK(b.strikes() == 0 && b.available(102, E));
    b.onLiveQuota(200);
    CHECK(b.onReadyWithoutSearch(201, E, ep, n, pause) && pause == Gate::kConfirmedSec);

    // A suspicion nothing settles expires by itself
    Gate u;
    u.onLiveQuota(100);
    CHECK(!u.available(100 + Gate::kSuspectSec - 1, E));
    CHECK(u.available(100 + Gate::kSuspectSec, E));

    // Confirmed before the clock synced: saved once the clock is known
    Gate c;
    c.onLiveQuota(5);
    CHECK(c.onReadyWithoutSearch(5, 0, ep, n, pause) && ep == 0);  // nothing to save yet
    CHECK(!c.available(6, 0));
    uint32_t persist = 0;
    CHECK(!c.needsSave(6, 0, persist));
    CHECK(c.needsSave(105, E, persist) && persist == E + Gate::kConfirmedSec - 100);
    CHECK(!c.needsSave(106, E + 1, persist));  // only once

    // "Try Search again" clears everything, and says whether flash must be cleared
    CHECK(g.reset());
    CHECK(g.available(33, E + 1));
    CHECK(!g.reset());
}

#include "util/DataDates.h"

TEST(data_dates) {
    using namespace datadates;
    Ymd e;
    CHECK(parseThaiDate("ราคามีผล ณ วันที่ 9 ต.ค. 69 เวลา 05.00 น.", e));
    CHECK(e.y == 2026 && e.m == 10 && e.d == 9 && e.hh == 5 && e.mm == 0);
    CHECK(parseThaiDate("มีผล 31 ธ.ค. 2569", e) && e.y == 2026 && e.m == 12 && e.d == 31 && e.hh == 0);
    CHECK(parseThaiDate("วันที่ 1 มี.ค. 70 เวลา 22:30", e) && e.y == 2027 && e.m == 3 && e.hh == 22 && e.mm == 30);
    CHECK(!parseThaiDate("ราคาน้ำมันวันนี้", e));
    CHECK(!parseThaiDate("12 ตค 69", e));  // not an abbreviation we know
    CHECK(std::string(thaiMonthAbbr(10)) == "ต.ค.");

    CHECK(parseSlashDate("08/10/2569", "20:40", e) && e.y == 2026 && e.m == 10 && e.d == 8 && e.hh == 20 && e.mm == 40);
    CHECK(parseSlashDate("15/10/2026", nullptr, e) && e.y == 2026);
    CHECK(!parseSlashDate("2569-10-08", nullptr, e));

    // 9 Oct -> 15 Oct = 6 days (what the fuel tool reports as days_since_last_change)
    Ymd now, eff;
    now.y = eff.y = 2026;
    now.m = eff.m = 10;
    now.d = 15;
    eff.d = 9;
    CHECK_EQ(now.day() - eff.day(), (int64_t)6);

    const uint32_t t = parseRfc822("Thu, 15 Oct 2026 12:14:28 GMT");
    char buf[20];
    timefmt::formatDateTime(t, 7 * 3600, buf, sizeof(buf));
    CHECK(std::string(buf) == "2026-10-15 19:14");
    CHECK_EQ(parseRfc822("Thu, 15 Oct 2026 19:14:28 +0700"), t);
    CHECK_EQ(parseRfc822("garbage"), 0u);
}

#include "util/Utf8.h"

TEST(utf8_complete_length) {
    const std::string th = "ซื้อนมพรุ่งนี้เช้า";  // 3 bytes per character
    CHECK_EQ(utf8::completeLength(th.c_str(), th.size()), th.size());
    CHECK_EQ(utf8::completeLength(th.c_str(), 40), (size_t)39);  // 13 characters + 1 stray byte
    CHECK_EQ(utf8::completeLength(th.c_str(), 41), (size_t)39);
    CHECK_EQ(utf8::completeLength(th.c_str(), 42), (size_t)42);
    CHECK_EQ(utf8::completeLength("abc", 3), (size_t)3);
    CHECK_EQ(utf8::completeLength("", 0), (size_t)0);
    // what the notes tool now does for a title cut from the text
    const size_t cut = utf8::clampToBoundary(th.c_str(), th.size(), 40);
    CHECK_EQ(cut, (size_t)39);
    CHECK_EQ(utf8::completeLength(th.c_str(), cut), cut);
}

// ============================================================
// v3.4.3: millis() wrap, VAD noise floor, transcript scaffolding, episodic reload / scan budget
// ============================================================

#include "util/Deadline.h"

TEST(deadline_wrap) {
    const uint32_t nearWrap = 0xFFFFFF00u;
    const uint32_t at = nearWrap + 1000;      // wraps past 0
    CHECK(!deadline::reached(nearWrap, at));  // `now >= at` got this right ...
    CHECK(deadline::reached(at, at));
    CHECK(deadline::reached(at + 5, at));
    // the old bug: a deadline set just before the wrap that did not overflow itself
    const uint32_t justBefore = 0xFFFFFF00u + 200;  // 0xFFFFFFC8
    const uint32_t afterWrap = 5;                   // millis() went round
    CHECK(!(afterWrap >= justBefore));              // `now >= deadline`: stuck for 49.7 days
    CHECK(deadline::reached(afterWrap, justBefore));

    CHECK_EQ(deadline::elapsed(1000, 400), 600u);
    CHECK_EQ(deadline::elapsed(1000, 1003), 0u);                 // stamped just after `now`
    CHECK_EQ(deadline::elapsed(5, 0xFFFFFFF0u), 21u);            // across the wrap
    const uint32_t day = 86400000u;
    CHECK_EQ(deadline::elapsed(30 * day, 2 * day), 28 * day);    // 28 days ago is not "just now"

    deadline::Timer t;
    CHECK(!t.active(0));
    t.arm(nearWrap, 6000);
    CHECK(t.active(nearWrap + 100));
    CHECK_EQ(t.remaining(nearWrap + 1000), 5000u);
    CHECK(!t.active(nearWrap + 6000));
    CHECK(!t.active(nearWrap + 6000 + 25 * day));  // never reads stale (a signed check flips at 24.8 days)
    t.arm(100, 600);
    t.cancel();
    CHECK(!t.active(200));
    // "0 = off" on a board up for more than 24.8 days: the old follow-up check read it as active
    const uint32_t uptime = 25 * day;
    CHECK((int32_t)(0u - uptime) > 0);
}

#include "util/NoiseFloor.h"

TEST(vad_noise_floor) {
    const uint32_t riseAfter = 10000 / 40;
    {  // a fan switched on: loud steady background stops counting as speech
        vad::NoiseFloor nf(0.002f, 0.004f, 2.5f, riseAfter);
        for (int i = 0; i < 100; i++) nf.update(0.002f, true);
        CHECK(!nf.update(0.002f, true));
        int voiced = 0, i = 0;
        for (; i < 2000; i++) {
            if (!nf.update(0.03f, true)) break;
            voiced++;
        }
        CHECK(voiced >= (int)riseAfter);  // not before 10 s ...
        CHECK(i < 2000);                  // ... but it does end
        CHECK(!nf.update(0.03f, true));
        CHECK(nf.update(0.12f, true));    // speech over the fan still counts
    }
    {  // speech with pauses never raises the floor
        vad::NoiseFloor nf(0.002f, 0.004f, 2.5f, riseAfter);
        for (int i = 0; i < 3000; i++) nf.update(i % 50 < 45 ? 0.08f : 0.002f, true);
        CHECK(nf.noise() < 0.004f);
        CHECK(nf.update(0.08f, true));
    }
    {  // radio sounding: the old behaviour (echo estimate handles it)
        vad::NoiseFloor nf(0.002f, 0.004f, 2.5f, riseAfter);
        for (int i = 0; i < 2000; i++) nf.update(0.03f, false);
        CHECK(nf.update(0.03f, false));
        CHECK_EQ(nf.loudRun(), 0u);
    }
    vad::NoiseFloor q(0.0f, 0.004f, 2.5f, riseAfter);
    CHECK(q.threshold() == 0.004f);  // never below the minimum
}

#include "util/TranscriptClean.h"
#include "util/SpeechPacer.h"

// tool calls the model said out loud (3.8 Live, T109) - gone from what is logged and fed back
TEST(transcript_tool_call_text) {
    std::string out;
    transcript::stripToolCallText("set_expression(emotion=happy)\nยินดีเสมอค่ะ", out);
    CHECK(out == "ยินดีเสมอค่ะ");
    transcript::stripToolCallText("ได้เลยค่ะ get_weather(location=\"ปัตตานี\") อากาศดีค่ะ", out);
    CHECK(out == "ได้เลยค่ะ อากาศดีค่ะ");
    transcript::stripToolCallText("ราคา (บาท) และ f(x) = 2", out);
    CHECK(out == "ราคา (บาท) และ f(x) = 2");  // no underscore: not a tool
    transcript::stripToolCallText("snake_case word", out);
    CHECK(out == "snake_case word");  // no "(": stays
    transcript::stripToolCallText("open_radio(station=3", out);
    CHECK(out == "open_radio(station=3");  // not closed: stays
    transcript::stripToolCallText("ผู้ช่วย: set_expression(emotion=neutral)\nวันนี้วันอังคารค่ะ", out);
    CHECK(out == "ผู้ช่วย: วันนี้วันอังคารค่ะ");  // inside the recent-conversation block of the prompt
    // T138 (board log): the call in braces + HTML tags around the answer
    transcript::stripToolCallText("set_expression{emotion:thinking}<div>ขอเช็คราคาทองคำให้แป๊บนึงนะคะ</div>", out);
    CHECK(out == "ขอเช็คราคาทองคำให้แป๊บนึงนะคะ");
    transcript::stripToolCallText("ได้ค่ะ<br/>พรุ่งนี้ฝนตก<p class=\"x\">ค่ะ", out);
    CHECK(out == "ได้ค่ะพรุ่งนี้ฝนตกค่ะ");
    transcript::stripToolCallText("ถ้า a < b และ 3<5 หรือ x <y> z", out);  // not tags: "<" + blank / digit, "<y>" is
    CHECK(out == "ถ้า a < b และ 3<5 หรือ x  z");
    transcript::stripToolCallText("เซต {a, b} และ snake_case{ ไม่ปิด", out);
    CHECK(out == "เซต {a, b} และ snake_case{ ไม่ปิด");  // no underscore name / not closed: stays
}

TEST(transcript_scaffolding) {
    std::string out;
    transcript::stripToolScaffolding("functionreponsetextfunctionสวัสดีค่ะ", out);
    CHECK(out == "สวัสดีค่ะ");
    transcript::stripToolScaffolding("FunctionCall ok", out);
    CHECK(out == " ok");
    transcript::stripToolScaffolding("a functional dysfunction function", out);
    CHECK(out == "a functional dysfunction ");  // real words stay (the old rule dropped them)
    transcript::stripToolScaffolding("text name id", out);
    CHECK(out == "text name id");  // no "function": not scaffolding
    transcript::stripToolScaffolding("", out);
    CHECK(out.empty());
}

TEST(episodic_reload_and_scan_budget) {
    const std::string dir = tempDir("epreload");
    const uint32_t today = 1760432400;  // 2025-10-14 16:00 Bangkok
    {  // yesterday's file exists from an earlier boot
        ltm::EpisodicLog log;
        log.open(dir.c_str(), DirectFileSink::instance(), today);
        log.append('u', "เมื่อวานคุยเรื่องแมว", today - 86400);
        log.append('a', "แมวน่ารักครับ", today - 86400 + 5);
    }
    {  // boot without a clock: only the undated file, then a turn before SNTP, then the sync
        ltm::EpisodicLog log;
        log.open(dir.c_str(), DirectFileSink::instance(), 0);
        CHECK_EQ(log.workingSize(), (size_t)0);
        log.append('u', "พูดก่อนนาฬิกาซิงก์", 0);
        log.append('u', "พูดหลังซิงก์แล้ว", today + 10);
        log.reloadDays(today);
        CHECK_EQ(log.workingSize(), (size_t)4);  // yesterday's 2 + this boot's 2 (open() used to drop them)
        PsString ctx;
        log.buildRecentContext(ctx, 10, 4096, "u", "a");
        CHECK(ctx.find("พูดก่อนนาฬิกาซิงก์") != PsString::npos);
        CHECK(ctx.find("แมวน่ารัก") < ctx.find("พูดหลังซิงก์แล้ว"));
        CHECK(ctx.find("พูดหลังซิงก์แล้ว") == ctx.rfind("พูดหลังซิงก์แล้ว"));  // already on disk: not twice
    }
    {  // a long history: older days are skipped once the read budget is used
        ltm::EpisodicLog::Options o;
        o.maxScanBytes = 2000;
        ltm::EpisodicLog log(o);
        log.open(dir.c_str(), DirectFileSink::instance(), today);
        std::string filler(300, 'x');
        for (int d = 2; d < 20; d++) {
            for (int k = 0; k < 4; k++) log.append('u', ("วันเก่า " + filler).c_str(), today - (uint32_t)d * 86400u);
        }
        log.append('u', "ร้านกาแฟใหม่เปิดวันนี้", today);
        std::vector<ltm::Turn> turns;
        int searched = 0;
        log.search("ร้านกาแฟ", 30, 5, today, turns, &searched);
        CHECK(!turns.empty() && turns[0].text.find("ร้านกาแฟ") != PsString::npos);
        CHECK(searched >= 1 && searched < 30);
        log.search("ร้านกาแฟ", 1, 5, today, turns, &searched);
        CHECK_EQ(searched, 1);
    }
}

// ============================================================
// v3.5.0: OTA logic (versions, GitHub release JSON, sha256 lines, image header, firmware marker)
// ============================================================

#include <fstream>
#include <iterator>

#include "util/OtaLogic.h"

TEST(ota_versions_and_release) {
    int v[3];
    CHECK(ota::parseVersion("v3.5.0", v) && v[0] == 3 && v[1] == 5 && v[2] == 0);
    CHECK(ota::parseVersion("3.4", v) && v[1] == 4 && v[2] == 0);
    CHECK(!ota::parseVersion("3.5.0-rc1", v));
    CHECK(!ota::parseVersion("latest", v));
    CHECK(!ota::parseVersion("1.2.3.4", v));
    CHECK(ota::compareVersions("v3.5.0", "3.4.4") > 0);
    CHECK(ota::compareVersions("v3.4.10", "3.4.9") > 0);  // numeric, not text
    CHECK(ota::compareVersions("v3.4.4", "3.4.4") == 0);
    CHECK(ota::compareVersions("v3.4.3", "3.4.4") < 0);
    CHECK(ota::compareVersions("garbage", "3.4.4") == 0);  // never "upgrade" to junk

    char sha[65];
    const std::string line = "5FB956D3D7E5430AFF8BD5ED00184ACA4175207A4B86CC5CBF18B19BD28818AF  PersonalAIBot-ESP32-v3.5.0-app.bin\n";
    CHECK(ota::parseSha256(line.c_str(), line.size(), sha));
    CHECK(std::string(sha) == "5fb956d3d7e5430aff8bd5ed00184aca4175207a4b86cc5cbf18b19bd28818af");
    CHECK(!ota::parseSha256("abc123", 6, sha));
    const std::string longer = std::string(65, 'a');
    CHECK(!ota::parseSha256(longer.c_str(), longer.size(), sha));

    const char* json =
        "{\"tag_name\":\"v3.5.0\",\"draft\":false,\"prerelease\":false,\"body\":\"notes ...\",\"assets\":["
        "{\"name\":\"PersonalAIBot-ESP32-v3.5.0-factory.bin\",\"size\":1900000,"
        "\"browser_download_url\":\"https://github.com/o/r/releases/download/v3.5.0/PersonalAIBot-ESP32-v3.5.0-factory.bin\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v3.5.0-app.bin\",\"size\":1862400,"
        "\"browser_download_url\":\"https://github.com/o/r/releases/download/v3.5.0/PersonalAIBot-ESP32-v3.5.0-app.bin\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v3.5.0-app.bin.sha256\",\"size\":100,"
        "\"browser_download_url\":\"https://github.com/o/r/releases/download/v3.5.0/PersonalAIBot-ESP32-v3.5.0-app.bin.sha256\"}]}";
    ota::Release r;
    CHECK(ota::parseRelease(json, strlen(json), r));
    CHECK(std::string(r.tag) == "v3.5.0");
    CHECK(std::string(r.appUrl).find("-app.bin") != std::string::npos && std::string(r.appUrl).find("sha256") == std::string::npos);
    CHECK(std::string(r.shaUrl).find("-app.bin.sha256") != std::string::npos);
    CHECK_EQ(r.appSize, 1862400u);

    // one release for both boards: the S3 never takes the P4's files, the P4 ("-p4") only its own
    const char* both =
        "{\"tag_name\":\"v4.9.1\",\"assets\":["
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app-p4.bin\",\"size\":5500000,\"browser_download_url\":\"https://g/p4.bin\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app-p4.bin.sha256\",\"browser_download_url\":\"https://g/p4.sha\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app-p4.bin.sig\",\"browser_download_url\":\"https://g/p4.sig\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app.bin\",\"size\":4400000,\"browser_download_url\":\"https://g/s3.bin\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app.bin.sha256\",\"browser_download_url\":\"https://g/s3.sha\"}]}";
    CHECK(ota::parseRelease(both, strlen(both), r));
    CHECK(std::string(r.appUrl) == "https://g/s3.bin" && std::string(r.shaUrl) == "https://g/s3.sha");
    CHECK(!r.sigUrl[0]);
    CHECK_EQ(r.appSize, 4400000u);
    CHECK(ota::parseRelease(both, strlen(both), r, "-p4"));
    CHECK(std::string(r.appUrl) == "https://g/p4.bin" && std::string(r.shaUrl) == "https://g/p4.sha");
    CHECK(std::string(r.sigUrl) == "https://g/p4.sig");
    CHECK_EQ(r.appSize, 5500000u);
    CHECK(!ota::parseRelease(json, strlen(json), r, "-p4"));  // an S3-only release: nothing for the P4
    CHECK(std::string(r.tag) == "v3.5.0");
    // T186: the Xmini-C3 (no PSRAM) reads only the tag, from the redirect of github.com/<repo>/releases/latest
    char tag[24];
    CHECK(ota::tagFromReleaseUrl("https://github.com/o/r/releases/tag/v4.9.2", tag, sizeof(tag)));
    CHECK(std::string(tag) == "v4.9.2");
    CHECK(ota::tagFromReleaseUrl("https://github.com/o/r/releases/tag/v4.10.0?x=1", tag, sizeof(tag)));
    CHECK(std::string(tag) == "v4.10.0");
    CHECK(!ota::tagFromReleaseUrl("https://github.com/o/r/releases", tag, sizeof(tag)));  // no release yet
    CHECK(!ota::tagFromReleaseUrl("https://github.com/o/r/releases/tag/nightly", tag, sizeof(tag)));
    CHECK(!ota::tagFromReleaseUrl("https://github.com/o/r/releases/tag/", tag, sizeof(tag)));
    CHECK(!ota::tagFromReleaseUrl(nullptr, tag, sizeof(tag)));
    CHECK(!ota::tagFromReleaseUrl("https://github.com/o/r/releases/tag/v4.9.2", tag, 4));  // no room: refused
    CHECK(ota::releaseFromTag("o/r", "v4.9.2", "-xmini-c3", false, r));
    CHECK(std::string(r.tag) == "v4.9.2");
    CHECK(std::string(r.appUrl) == "https://github.com/o/r/releases/download/v4.9.2/PersonalAIBot-ESP32-v4.9.2-app-xmini-c3.bin");
    CHECK(std::string(r.shaUrl) == std::string(r.appUrl) + ".sha256");
    CHECK(!r.sigUrl[0] && r.appSize == 0u);
    CHECK(ota::releaseFromTag("o/r", "v4.9.2", "", true, r));
    CHECK(std::string(r.sigUrl) == "https://github.com/o/r/releases/download/v4.9.2/PersonalAIBot-ESP32-v4.9.2-app.bin.sig");
    CHECK(!ota::releaseFromTag("o/r", "v4.9.2-rc1", "", false, r));
    CHECK(!ota::releaseFromTag("o/r", "../evil", "", false, r));
    CHECK(!ota::releaseFromTag(std::string(300, 'x').c_str(), "v4.9.2", "", false, r));  // a URL that would not fit
    CHECK(!r.appUrl[0]);

    // the mini boards: the XH-S3E-AI is an ESP32-S3 too - it must never take the ES3C28P's -app.bin
    CHECK(!ota::parseRelease(both, strlen(both), r, "-xh-s3e-ai"));
    CHECK(!ota::parseRelease(both, strlen(both), r, "-xmini-c3"));
    const char* minis =
        "{\"tag_name\":\"v4.9.1\",\"assets\":["
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app.bin\",\"size\":4400000,\"browser_download_url\":\"https://g/s3.bin\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app.bin.sha256\",\"browser_download_url\":\"https://g/s3.sha\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app-xh-s3e-ai.bin\",\"size\":3500000,\"browser_download_url\":\"https://g/xh.bin\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app-xh-s3e-ai.bin.sha256\",\"browser_download_url\":\"https://g/xh.sha\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app-xmini-c3.bin\",\"size\":2300000,\"browser_download_url\":\"https://g/c3.bin\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.9.1-app-xmini-c3.bin.sha256\",\"browser_download_url\":\"https://g/c3.sha\"}]}";
    CHECK(ota::parseRelease(minis, strlen(minis), r, "-xh-s3e-ai"));
    CHECK(std::string(r.appUrl) == "https://g/xh.bin" && std::string(r.shaUrl) == "https://g/xh.sha");
    CHECK(ota::parseRelease(minis, strlen(minis), r, "-xmini-c3"));
    CHECK(std::string(r.appUrl) == "https://g/c3.bin" && std::string(r.shaUrl) == "https://g/c3.sha");
    CHECK(ota::parseRelease(minis, strlen(minis), r));
    CHECK(std::string(r.appUrl) == "https://g/s3.bin");  // and the ES3C28P never takes theirs

    const char* old = "{\"tag_name\":\"v3.4.4\",\"assets\":[{\"name\":\"x-factory.bin\",\"browser_download_url\":\"https://a/b\"}]}";
    CHECK(!ota::parseRelease(old, strlen(old), r));
    CHECK(std::string(r.tag) == "v3.4.4");  // still known: "up to date" vs "no app image" is decided from it
    const char* pre = "{\"tag_name\":\"v9.0.0\",\"prerelease\":true,\"assets\":[]}";
    CHECK(!ota::parseRelease(pre, strlen(pre), r));
    CHECK(!ota::parseRelease("not json", 8, r));
}

TEST(ota_image_checks) {
    uint8_t h[40] = {};
    CHECK(ota::checkImageHeader(h, 10, 9) != nullptr);
    h[0] = 0xE9;
    h[12] = 9;
    h[32] = 0x32, h[33] = 0x54, h[34] = 0xCD, h[35] = 0xAB;
    CHECK(ota::checkImageHeader(h, sizeof(h), 9) == nullptr);
    CHECK(ota::checkImageHeader(h, sizeof(h), 5) != nullptr);  // other chip
    h[32] = 0;
    CHECK(ota::checkImageHeader(h, sizeof(h), 9) != nullptr);

    // marker split across chunks; the scanner's own constant (prefix + NUL) is not a match
    const std::string blob = std::string("xxPAB-ESP32-FW:") + '\0' + "yyPAB-ESPAB-ESP32-FW:3.5.0" + '\0' + "zz";
    for (size_t chunk : {1, 3, 7, 64}) {
        ota::MarkerScanner m;
        for (size_t i = 0; i < blob.size(); i += chunk) {
            m.feed((const uint8_t*)blob.data() + i, std::min(chunk, blob.size() - i));
        }
        CHECK(m.found() && std::string(m.version()) == "3.5.0");
    }
    ota::MarkerScanner none;
    const std::string junk = "PAB-ESP32-FW:abc";
    none.feed((const uint8_t*)junk.data(), junk.size());
    CHECK(!none.found());

    // the real firmware image (built by "pio run"): header + marker = AppConfig's version
    std::ifstream f(std::string(fs::current_path().string()) + "/.pio/build/esp32s3/firmware.bin", std::ios::binary);
    if (f) {
        const std::vector<uint8_t> img((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(ota::checkImageHeader(img.data(), img.size(), 9) == nullptr);
        ota::MarkerScanner m;
        for (size_t i = 0; i < img.size(); i += 4096) m.feed(img.data() + i, std::min<size_t>(4096, img.size() - i));
        CHECK(m.found());
        printf("    firmware.bin: %u KB, marker v%s\n", (unsigned)(img.size() / 1024), m.version());
    }
}

// ============================================================
// v3.5.1: waking by voice over the radio with the DAC-loopback echo reference
// ============================================================

#include "util/EchoWakeGate.h"

// music: reference 0.1 for `on` chunks then silence; the mic hears coupling x the room's response,
// which lingers after the music stops (reverb, decaying `roomDecay` per 40-ms chunk)
static int runMusic(echo::WakeGate& g, float coupling, float roomDecay, int settleChunks, float speechFrom = -1,
                    float speech = 0.0f) {
    float room = 0.0f;
    int wakes = 0;
    for (int i = 0; i < 160; i++) {
        const float ref = (i % 80) < 60 ? 0.1f : 0.0f;  // 2.4 s of music, 0.8 s of silence, twice
        room = ref > room ? ref : room * roomDecay;
        float mic = coupling * room + 0.002f;
        if (speechFrom >= 0 && i >= speechFrom && i < speechFrom + 12) mic += speech;
        if (g.update(mic, ref, 0.005f, true, i < settleChunks, 0.002f)) wakes++;
    }
    return wakes;
}

TEST(echo_wake_gate) {
    echo::WakeParams p;  // factor 3, min 0.02, decay 0.6
    {  // music alone, room reverb a bit shorter than the envelope: never wakes, also when the music stops
        echo::WakeGate g(p);
        CHECK_EQ(runMusic(g, 0.3f, 0.55f, 30), 0);
        CHECK(g.coupling() > 0.25f && g.coupling() < 0.35f);
        CHECK(g.takePeakRatio() < p.factor);
        CHECK(g.takePeakRatio() == 0.0f);  // reset on read
    }
    {  // louder echo (0.06): the tail stays above the 0.02 floor for a few chunks
        echo::WakeGate g(p);
        CHECK_EQ(runMusic(g, 0.6f, 0.55f, 30), 0);  // expected with the envelope
        echo::WakeParams raw = p;
        raw.decay = 0.0f;  // reference taken as is: the reverb tail looks like speech
        echo::WakeGate r(raw);
        CHECK(runMusic(r, 0.6f, 0.55f, 30) > 0);
    }
    {  // speech over the music (0.12 on top of an echo of 0.03) wakes it
        echo::WakeGate g(p);
        CHECK(runMusic(g, 0.3f, 0.55f, 30, 40, 0.12f) >= 8);
    }
    {  // soft sound over loud music does not (below factor x echo)
        echo::WakeGate g(p);
        CHECK_EQ(runMusic(g, 0.3f, 0.55f, 30, 40, 0.03f), 0);
    }
    {  // never while settling, and a relearn starts from scratch
        echo::WakeGate g(p);
        CHECK_EQ(runMusic(g, 0.3f, 0.55f, 1000, 40, 0.12f), 0);
        g.relearn();
        CHECK(g.coupling() == 0.0f);
    }
    {  // nothing playing: the plain voice threshold
        echo::WakeGate g(p);
        CHECK(g.update(0.01f, 0.0f, 0.005f, false, false));
        CHECK(!g.update(0.004f, 0.0f, 0.005f, false, false));
    }
    {  // radio session on, its buffer ran dry (reference 0): a noisy room (0.015) must not wake it -
       // as "nothing playing" (the old radioSounding() test) the plain threshold would have
        echo::WakeGate g(p);
        runMusic(g, 0.3f, 0.55f, 30);
        int wakes = 0;
        for (int i = 0; i < 40; i++) wakes += g.update(0.015f, 0.0f, 0.012f, true, false, 0.012f) ? 1 : 0;
        CHECK_EQ(wakes, 0);
        echo::WakeGate idle(p);
        CHECK(idle.update(0.015f, 0.0f, 0.012f, false, false, 0.012f));
    }
    {  // volume up 6 dB: the coupling is carried over (x2), learning continues from there
        echo::WakeGate g(p);
        runMusic(g, 0.3f, 0.55f, 30);
        const float c = g.coupling();
        g.scaleCoupling(2.0f);
        CHECK(fabsf(g.coupling() - 2.0f * c) < 1e-4f);
        CHECK_EQ(runMusic(g, 0.6f, 0.55f, 0), 0);  // louder echo, no settling needed, no false wake
        CHECK(fabsf(g.coupling() - 0.6f) < 0.1f);
    }
    {  // speaker so loud it saturates the mic (0.5 RMS at volume 85 on the board): never a wake
        echo::WakeGate g(p);
        runMusic(g, 0.3f, 0.55f, 30);
        const float c = g.coupling();
        int wakes = 0;
        for (int i = 0; i < 20; i++) wakes += g.update(0.5f, 0.25f, 0.012f, true, false, 0.01f) ? 1 : 0;
        CHECK_EQ(wakes, 0);
        CHECK(g.coupling() == c);  // and nothing learned from it
    }
}

// ============================================================
// v3.5.1: NLMS echo canceller on the DAC-loopback reference
// ============================================================

#include <random>

#include "util/EchoCanceller.h"

TEST(echo_canceller) {
    std::mt19937 rng(7);
    std::normal_distribution<float> nd(0.0f, 1.0f);
    // echo path like the board: 22 samples late, short decaying tail (sound through the case + desk)
    float h[64] = {};
    for (int k = 0; k < 40; k++) h[22 + k] = 0.25f * expf(-k / 6.0f) * (k % 2 ? -0.6f : 1.0f);
    const size_t N = 640, chunks = 120;
    std::vector<float> refF(N * chunks), micF(N * chunks), speech(N * chunks, 0.0f);
    for (auto& v : refF) v = 0.15f * nd(rng);
    for (size_t c = 80; c < 90; c++)  // someone talks over the music
        for (size_t i = 0; i < N; i++) speech[c * N + i] = 0.06f * nd(rng);
    for (size_t i = 0; i < micF.size(); i++) {
        float e = 0.0f;
        for (int k = 0; k < 64; k++) e += i >= (size_t)k ? h[k] * refF[i - k] : 0.0f;
        micF[i] = e + speech[i] + 0.001f * nd(rng);
    }
    auto toI16 = [](float v) { return (int16_t)std::max(-32768.0f, std::min(32767.0f, v * 32768.0f)); };
    std::vector<int16_t> mic(micF.size()), ref(refF.size()), out(N);
    for (size_t i = 0; i < mic.size(); i++) mic[i] = toI16(micF[i]), ref[i] = toI16(refF[i]);

    static echo::Canceller aec;  // ~5 KB: not on the stack
    aec.reset();
    float resMusic = 0.0f, resSpeech = 0.0f, micMusic = 0.0f, resAfter = 0.0f;
    int dt = 0, dtFalse = 0;
    for (size_t c = 0; c < chunks; c++) {
        const float res = aec.process(&mic[c * N], &ref[c * N], out.data(), N, c < 25);
        if (c >= 40 && c < 80) {
            resMusic = std::max(resMusic, res);
            micMusic = std::max(micMusic, aec.micRms());
            dtFalse += aec.doubleTalk() ? 1 : 0;
        }
        if (c >= 80 && c < 90) {
            resSpeech += res / 10;
            dt += aec.doubleTalk() ? 1 : 0;
        }
        if (c >= 95) resAfter = std::max(resAfter, res);
    }
    printf("    echo canceller: music %.4f -> %.4f (%.1f dB), speech kept %.3f of 0.06\n", micMusic, resMusic,
           20 * log10f(micMusic / resMusic), resSpeech);
    CHECK(resMusic < micMusic / 10);              // > 20 dB of echo removed
    CHECK_EQ(dtFalse, 0);                         // music alone is never taken for talk
    CHECK(dt >= 9);                               // talk over the music is
    CHECK(resSpeech > 0.045f && resSpeech < 0.08f);  // and the voice comes through
    CHECK(resAfter < micMusic / 10);              // after the talk it still cancels (it did not learn the voice)

    // loud music for a long time, then a very quiet passage (the board: the filter diverged there and
    // added a fake echo): the residual must stay below the mic
    {
        static echo::Canceller a2;
        a2.reset();
        std::vector<int16_t> m2(N), r2(N), o2(N);
        std::vector<float> hist(64, 0.0f);
        int worse = 0;
        size_t t = 0;
        for (size_t c = 0; c < 1500; c++) {  // 60 s
            const float amp = c < 1400 ? 0.3f : 0.003f;
            for (size_t i = 0; i < N; i++, t++) {
                const float r = amp * nd(rng);
                for (int k = 63; k > 0; k--) hist[k] = hist[k - 1];
                hist[0] = r;
                float e = 0.0f;
                for (int k = 0; k < 64; k++) e += h[k] * hist[k];
                r2[i] = toI16(r);
                m2[i] = toI16(e + 0.0005f * nd(rng));
            }
            const float res = a2.process(m2.data(), r2.data(), o2.data(), N, c < 25);
            if (c >= 1400 && res > a2.micRms() * 1.25f) worse++;
        }
        CHECK_EQ(worse, 0);
        CHECK_EQ(a2.takeBypasses(), 0u);
        // a wrong filter (here: 10x too strong) is caught: the mic passes through, then it starts over
        a2.scale(10.0f);
        for (size_t c = 0; c < 4; c++) {
            for (size_t i = 0; i < N; i++) {
                const float r = 0.3f * nd(rng);
                for (int k = 63; k > 0; k--) hist[k] = hist[k - 1];
                hist[0] = r;
                float e = 0.0f;
                for (int k = 0; k < 64; k++) e += h[k] * hist[k];
                r2[i] = toI16(r);
                m2[i] = toI16(e);
            }
            a2.process(m2.data(), r2.data(), o2.data(), N, false);
            if (c == 0) CHECK(memcmp(o2.data(), m2.data(), N * 2) == 0);
        }
        CHECK(a2.takeBypasses() >= 3);
        CHECK_EQ(a2.takeResets(), 1u);
    }

    // loud echo through a slightly non-linear speaker (micgain 6 on the board: 0.06-0.17): what the linear
    // filter cannot remove is above the absolute talk floor, yet it is not talk - no freezing, no bypass
    {
        static echo::Canceller a3;
        a3.reset();
        std::vector<int16_t> m3(N), r3(N), o3(N);
        std::vector<float> hist(64, 0.0f);
        int dtLoud = 0;
        for (size_t c = 0; c < 200; c++) {
            for (size_t i = 0; i < N; i++) {
                const float r = 0.3f * nd(rng);
                for (int k = 63; k > 0; k--) hist[k] = hist[k - 1];
                hist[0] = r;
                float e = 0.0f;
                for (int k = 0; k < 64; k++) e += 2.0f * h[k] * hist[k];
                e = tanhf(3.0f * e) / 3.0f;  // soft distortion
                r3[i] = toI16(r);
                m3[i] = toI16(e + 0.001f * nd(rng));
            }
            a3.process(m3.data(), r3.data(), o3.data(), N, c < 25);
            if (c >= 50) dtLoud += a3.doubleTalk() ? 1 : 0;
        }
        printf("    non-linear loud echo: residual floor %.4f, talk flags %d / 150\n", a3.residualFloor(), dtLoud);
        CHECK(a3.residualFloor() > 0.008f);  // the case: leftovers above kDtMin
        CHECK(dtLoud <= 5);
        CHECK_EQ(a3.takeBypasses(), 0u);
    }

    // nothing playing: the output is the mic, sample for sample
    std::vector<int16_t> zeros(N, 0), quiet(N);
    for (size_t i = 0; i < N; i++) quiet[i] = (int16_t)(i % 50);
    aec.process(quiet.data(), zeros.data(), out.data(), N, false);
    CHECK(!aec.passthrough());  // the first silent chunk still flushes the echo history
    aec.process(quiet.data(), zeros.data(), out.data(), N, false);
    CHECK(memcmp(out.data(), quiet.data(), N * 2) == 0);
    CHECK(aec.passthrough());
    // ...but its level is still measured in the residual's band: room hum (here 50 Hz) passed out raw
    // must not read louder than it did while the radio played (it woke the board when the radio stopped)
    std::vector<int16_t> hum(N);
    for (int rep = 0; rep < 20; rep++) {
        for (size_t i = 0; i < N; i++) hum[i] = (int16_t)(3000.0f * sinf(2.0f * 3.14159265f * 50.0f * (rep * N + i) / 16000.0f));
        aec.process(hum.data(), zeros.data(), out.data(), N, false);
    }
    float humRaw = 0.0f;
    for (size_t i = 0; i < N; i++) humRaw += (hum[i] / 32768.0f) * (hum[i] / 32768.0f);
    humRaw = sqrtf(humRaw / N);
    CHECK(aec.passthrough());
    CHECK(aec.micRms() < humRaw * 0.1f);
}

// ============================================================
// Devices on the free ports (util/DeviceConfig.h, agent/devices.json - wiki 15)
// ============================================================
#include "util/DeviceConfig.h"

TEST(device_config) {
    using namespace periph;
    // only the free pins; analog only on ADC1 (Wi-Fi stops ADC2); not the BOOT key (a UI button already)
    CHECK(pinProblem(Kind::Switch, 21) == nullptr);
    CHECK(pinProblem(Kind::Analog, 2) == nullptr);
    CHECK(pinProblem(Kind::Analog, 14) != nullptr);
    CHECK(pinProblem(Kind::Input, 0) != nullptr);
    CHECK(pinProblem(Kind::Switch, 10) != nullptr);  // the LCD's CS
    CHECK(pinProblem(Kind::Dimmer, 38) != nullptr);  // the SD card's clock

    JsonDocument doc;
    deserializeJson(doc, R"({"devices":[
        {"name":"พัดลม","type":"switch","pin":21,"active_low":true},
        {"name":"ไฟโต๊ะ","type":"dimmer","pin":2},
        {"name":"ประตู","type":"input","pin":3,"notify":true},
        {"name":"ผิด","type":"switch","pin":10},
        {"name":"ซ้ำ","type":"input","pin":21},
        {"name":"ดิน","type":"analog","pin":14},
        {"name":"มอเตอร์","type":"servo","pin":14},
        {"type":"switch","pin":14}
    ]})");
    Spec specs[kMaxDevices];
    char errors[400];
    const int n = parse(doc, specs, errors, sizeof(errors));
    CHECK_EQ(n, 3);
    CHECK(specs[0].kind == Kind::Switch && specs[0].pin == 21 && specs[0].activeLow);
    CHECK(specs[1].kind == Kind::Dimmer && !specs[1].notify);
    CHECK(specs[2].kind == Kind::Input && specs[2].pullUp && specs[2].notify);  // inputs default to a pull-up
    CHECK(strstr(errors, "ผิด: not a free pin") != nullptr);
    CHECK(strstr(errors, "ซ้ำ: pin or name used twice") != nullptr);
    CHECK(strstr(errors, "ดิน: analog only") != nullptr);
    CHECK(strstr(errors, "มอเตอร์: type must be") != nullptr);
    CHECK(strstr(errors, "?: name missing") != nullptr);

    // values the model sends for "set"
    JsonDocument v;
    v.set("on");    CHECK_EQ(parseLevel(v.as<JsonVariantConst>()), 100);
    v.set("ปิด");   CHECK_EQ(parseLevel(v.as<JsonVariantConst>()), 0);
    v.set("40%");   CHECK_EQ(parseLevel(v.as<JsonVariantConst>()), 40);
    v.set(150);     CHECK_EQ(parseLevel(v.as<JsonVariantConst>()), 100);
    v.set(true);    CHECK_EQ(parseLevel(v.as<JsonVariantConst>()), 100);
    v.set("bright"); CHECK_EQ(parseLevel(v.as<JsonVariantConst>()), -1);

    // names the model uses: exact, a unique part, never a guess between several (T069)
    const char* names[] = {"ไฟโต๊ะ", "ไฟห้องนอน", "พัดลม", "ไฟ"};
    auto at3 = [&](int i) { return names[i]; };
    CHECK_EQ(findByName(3, "พัดลม", at3), 2);
    CHECK_EQ(findByName(3, "โต๊ะ", at3), 0);         // a part only one name has
    CHECK_EQ(findByName(3, "ไฟ", at3), kAmbiguous);  // the desk lamp or the bedroom light?
    CHECK_EQ(findByName(4, "ไฟ", at3), 3);           // ...unless a device is called exactly that
    CHECK_EQ(findByName(3, "แอร์", at3), kNoMatch);
    CHECK_EQ(findByName(3, "", at3), kNoMatch);
    CHECK_EQ(findByName(3, nullptr, at3), kNoMatch);
}

// ============================================================
// Thai provinces for get_weather without a geocoding request (agent/ThaiProvinces.h - T072)
// ============================================================
#include <set>

#include "agent/ThaiProvinces.h"

TEST(thai_provinces) {
    using thaiplace::findProvince;
    CHECK_EQ(thaiplace::kProvinceCount, (size_t)77);
    std::set<std::string> th, en;
    for (size_t i = 0; i < thaiplace::kProvinceCount; i++) {
        const thaiplace::Province& p = thaiplace::kProvinces[i];
        th.insert(p.th);
        en.insert(p.en);
        CHECK(p.lat > 5.5f && p.lat < 20.5f && p.lon > 97.3f && p.lon < 105.7f);  // inside Thailand
        CHECK(findProvince(p.th) == &p);
        CHECK(findProvince(p.en) == &p);
    }
    CHECK_EQ(th.size(), (size_t)77);
    CHECK_EQ(en.size(), (size_t)77);
    // ThaiWater's province_code (T100): TIS 1099, unique, 10 (Bangkok) .. 96 (Narathiwat)
    std::set<int> codes;
    for (size_t i = 0; i < thaiplace::kProvinceCount; i++) {
        codes.insert(thaiplace::kProvinces[i].code);
        CHECK(thaiplace::kProvinces[i].code >= 10 && thaiplace::kProvinces[i].code <= 96);
    }
    CHECK_EQ(codes.size(), (size_t)77);
    CHECK_EQ(findProvince("เชียงใหม่")->code, 50);
    CHECK_EQ(findProvince("กรุงเทพมหานคร")->code, 10);
    CHECK_EQ(findProvince("บึงกาฬ")->code, 38);
    // a province inside free text (water tool's place), whole words only: districts of other provinces that
    // start with a province name ("ตากใบ" Narathiwat, "ตากฟ้า" Nakhon Sawan) are not "ตาก"
    using thaiplace::findProvinceInText;
    CHECK(findProvinceInText("ปิง อ.จอมทอง จ.เชียงใหม่") == findProvince("เชียงใหม่"));
    CHECK(findProvinceInText("อ.เมืองตาก") == findProvince("ตาก"));
    CHECK(findProvinceInText("ตาก") == findProvince("ตาก"));
    CHECK(findProvinceInText("อ.ตากใบ") == nullptr);
    CHECK(findProvinceInText("ตากฟ้า") == nullptr);
    CHECK(findProvinceInText("ตากใบ นราธิวาส") == findProvince("นราธิวาส"));
    CHECK(findProvinceInText("สะพานนวรัฐ") == nullptr);
    CHECK(findProvinceInText("") == nullptr && findProvinceInText(nullptr) == nullptr);

    auto is = [&](const char* name, const char* want) {
        const thaiplace::Province* p = findProvince(name);
        return p && !strcmp(p->th, want);
    };
    // what the model / the user actually send
    CHECK(is("จังหวัดขอนแก่น", "ขอนแก่น"));
    CHECK(is("จ.ขอนแก่น", "ขอนแก่น"));
    CHECK(is(" จ. ขอนแก่น ", "ขอนแก่น"));
    CHECK(is("เมืองเชียงใหม่", "เชียงใหม่"));
    CHECK(is("จันทบุรี", "จันทบุรี"));  // starts with "จ": must not be read as "จ." + "ันทบุรี"
    CHECK(is("จ.จันทบุรี", "จันทบุรี"));
    CHECK(is("khon kaen", "ขอนแก่น"));
    CHECK(is("KhonKaen", "ขอนแก่น"));
    CHECK(is("Khon Kaen Province", "ขอนแก่น"));
    CHECK(is("Chonburi", "ชลบุรี"));
    CHECK(is("Lopburi", "ลพบุรี"));
    CHECK(is("Sisaket", "ศรีสะเกษ"));
    CHECK(is("Phang-nga", "พังงา"));
    CHECK(is("Nong Bua Lamphu", "หนองบัวลำภู"));
    CHECK(is("Ubon Ratchathani, Thailand", "อุบลราชธานี"));
    CHECK(is("กทม.", "กรุงเทพมหานคร"));
    CHECK(is("กรุงเทพฯ", "กรุงเทพมหานคร"));
    CHECK(is("Bangkok", "กรุงเทพมหานคร"));
    CHECK(is("โคราช", "นครราชสีมา"));
    CHECK(is("Korat", "นครราชสีมา"));
    CHECK(is("อยุธยา", "พระนครศรีอยุธยา"));
    CHECK(is("อุบล", "อุบลราชธานี"));
    // places that are not provinces go to the geocoder
    CHECK(findProvince("หาดใหญ่") == nullptr);
    CHECK(findProvince("Pattaya") == nullptr);
    CHECK(findProvince("เกาะสมุย") == nullptr);
    CHECK(findProvince("จังหวัด") == nullptr);
    CHECK(findProvince("จ") == nullptr);
    CHECK(findProvince("") == nullptr);
    CHECK(findProvince(nullptr) == nullptr);
}

// ============================================================
// Radio stream header, notes, state files (T073)
// ============================================================

#include <filesystem>

#include "util/IcyMeta.h"

#include "util/Id3.h"
#include "util/JsonFile.h"
#include "util/NoteSearch.h"

// T122: the MP3 player's song names
namespace {
struct Id3Builder {
    std::vector<uint8_t> b;
    int ver;
    explicit Id3Builder(int v) : ver(v) {}
    void frame(const char* id, const std::vector<uint8_t>& body) {
        const size_t n = body.size();
        if (ver == 2) {
            b.insert(b.end(), id, id + 3);
            b.push_back((uint8_t)(n >> 16)), b.push_back((uint8_t)(n >> 8)), b.push_back((uint8_t)n);
        } else {
            b.insert(b.end(), id, id + 4);
            if (ver == 4) {  // syncsafe
                b.push_back((uint8_t)((n >> 21) & 0x7F)), b.push_back((uint8_t)((n >> 14) & 0x7F));
                b.push_back((uint8_t)((n >> 7) & 0x7F)), b.push_back((uint8_t)(n & 0x7F));
            } else {
                b.push_back((uint8_t)(n >> 24)), b.push_back((uint8_t)(n >> 16));
                b.push_back((uint8_t)(n >> 8)), b.push_back((uint8_t)n);
            }
            b.push_back(0), b.push_back(0);
        }
        b.insert(b.end(), body.begin(), body.end());
    }
    std::vector<uint8_t> file(size_t padding = 0, const char* audio = "\xFF\xFB\x90\x44") const {
        const size_t n = b.size() + padding;
        std::vector<uint8_t> f = {'I', 'D', '3', (uint8_t)ver, 0, 0, (uint8_t)((n >> 21) & 0x7F),
                                  (uint8_t)((n >> 14) & 0x7F), (uint8_t)((n >> 7) & 0x7F), (uint8_t)(n & 0x7F)};
        f.insert(f.end(), b.begin(), b.end());
        f.insert(f.end(), padding, 0);
        f.insert(f.end(), audio, audio + strlen(audio));
        return f;
    }
};
std::vector<uint8_t> text(uint8_t enc, const std::string& bytes) {
    std::vector<uint8_t> v{enc};
    v.insert(v.end(), bytes.begin(), bytes.end());
    return v;
}
bool readTag(const std::vector<uint8_t>& f, id3::Tag& t) {
    auto rd = [&](uint32_t off, uint8_t* d, int n) -> int {
        if (off >= f.size()) return 0;
        const int k = (int)std::min<size_t>((size_t)n, f.size() - off);
        memcpy(d, f.data() + off, (size_t)k);
        return k;
    };
    return id3::read(rd, t);
}
}  // namespace

TEST(id3_song_names) {
    // v2.3, UTF-16 with BOM (Thai "เพลง" + an artist), 32 bytes of padding
    Id3Builder v3(3);
    v3.frame("TIT2", text(1, std::string("\xFF\xFE\x1E\x0E\x1E\x0E\x25\x0E\x07\x0E", 10)));  // "พพลง" in UTF-16LE
    v3.frame("TPE1", text(0, "Bodyslam"));
    std::vector<uint8_t> f = v3.file(32);
    id3::Tag t;
    CHECK(readTag(f, t));
    CHECK(strcmp(t.title, "\xE0\xB8\x9E\xE0\xB8\x9E\xE0\xB8\xA5\xE0\xB8\x87") == 0);  // U+0E1E U+0E1E U+0E25 U+0E07
    CHECK(strcmp(t.artist, "Bodyslam") == 0);
    CHECK_EQ(t.size, (uint32_t)(f.size() - 4));  // the audio starts right after the tag + padding
    CHECK(f[t.size] == 0xFF);

    // v2.4 UTF-8, a big cover picture BEFORE the title (never loaded whole), syncsafe frame sizes
    Id3Builder v4(4);
    v4.frame("APIC", std::vector<uint8_t>(300000, 0x55));
    v4.frame("TIT2", text(3, "ลมหนาว  "));
    f = v4.file();
    CHECK(readTag(f, t));
    CHECK(strcmp(t.title, "ลมหนาว") == 0);  // trailing spaces trimmed
    CHECK(t.artist[0] == '\0');
    CHECK_EQ(t.size, (uint32_t)(f.size() - 4));

    // "Latin-1" filled with TIS-620 by a Thai tagger (0xC5 0xC1 = ล ม), v2.2 three-letter ids
    Id3Builder v2(2);
    v2.frame("TT2", text(0, "\xC5\xC1 Song"));
    v2.frame("TP1", text(0, "Artist"));
    f = v2.file();
    CHECK(readTag(f, t));
    CHECK(strcmp(t.title, "ลม Song") == 0);
    CHECK(strcmp(t.artist, "Artist") == 0);

    // no tag / broken sizes: never past the end
    const std::vector<uint8_t> plain = {0xFF, 0xFB, 0x90, 0x00, 1, 2, 3};
    CHECK(!readTag(plain, t));
    CHECK_EQ(t.size, 0u);
    std::vector<uint8_t> bad = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 30, 'T', 'I', 'T', '2', 0x7F, 0xFF, 0xFF, 0xFF, 0, 0};
    CHECK(readTag(bad, t));  // a frame bigger than the tag is not read
    CHECK(t.title[0] == '\0');

    // UTF-16BE with a surrogate pair (an emoji) and a lone surrogate (dropped)
    char out[32];
    const uint8_t be[] = {0xD8, 0x3C, 0xDF, 0xB5, 0x00, 'A', 0xDC, 0x00, 0x00, 'B'};
    textcodec::utf16ToUtf8(be, sizeof(be), true, out, sizeof(out));
    CHECK(strcmp(out, "\xF0\x9F\x8E\xB5" "AB") == 0);

    // file names
    id3::titleFromPath("/sdcard/music/Pop/01 - Song_Name.mp3", out, sizeof(out));
    CHECK(strcmp(out, "Song Name") == 0);
    id3::titleFromPath("03.ลมหนาว.MP3", out, sizeof(out));
    CHECK(strcmp(out, "ลมหนาว") == 0);
    id3::titleFromPath("/sdcard/music/1999.mp3", out, sizeof(out));  // a name that is a number stays
    CHECK(strcmp(out, "1999") == 0);
    id3::titleFromPath("/x/42.mp3", out, sizeof(out));
    CHECK(strcmp(out, "42") == 0);
    id3::titleFromPath("/sdcard/music/ชื่อเพลงยาวมากมากมาก.mp3", out, 10);  // cut on a character boundary
    CHECK(strlen(out) == 9);
    for (size_t cap = 2; cap < 20; cap++) {  // seen on the board: a 96-byte cut left half a Thai character ("�")
        id3::titleFromPath("02- สุชาติ ชวางกูร - เหมันต์ที่ผ่านพ้นไป.mp3", out, cap);
        CHECK(strlen(out) < cap && utf8::completeLength(out, strlen(out)) == strlen(out));
    }
}

TEST(icy_meta_interval) {
    CHECK_EQ(icy::metaInterval("16000"), 16000);
    CHECK_EQ(icy::metaInterval(" 8192 "), 8192);
    CHECK_EQ(icy::metaInterval(""), 0);  // no header: no titles
    CHECK_EQ(icy::metaInterval(nullptr), 0);
    // from the server (or anyone on a plain http link): never a negative or absurd read size
    CHECK_EQ(icy::metaInterval("-5"), 0);
    CHECK_EQ(icy::metaInterval("-2147483648"), 0);
    CHECK_EQ(icy::metaInterval("+16000"), 0);
    CHECK_EQ(icy::metaInterval("0"), 0);
    CHECK_EQ(icy::metaInterval("16000abc"), 0);
    CHECK_EQ(icy::metaInterval("abc"), 0);
    CHECK_EQ(icy::metaInterval("262144"), 262144);
    CHECK_EQ(icy::metaInterval("262145"), 0);
    CHECK_EQ(icy::metaInterval("99999999999999999999"), 0);
}

TEST(notes_delete_pick) {
    JsonDocument doc;
    deserializeJson(doc, R"({"notes":[
        {"id":1,"title":"ซื้อของ","text":"นม ไข่"},
        {"id":2,"title":"สูตรแกง","text":"พริกแกง กะทิ"},
        {"id":5,"title":"ซื้อของขวัญ","text":"วันเกิดแม่"}]})");
    JsonArrayConst notes = doc["notes"];
    CHECK_EQ(notebook::pickForDelete(notes, 2, ""), 1);
    CHECK_EQ(notebook::pickForDelete(notes, 5, "ไม่เกี่ยว"), 2);  // the id wins over the query
    CHECK_EQ(notebook::pickForDelete(notes, 9, ""), notebook::kNone);
    CHECK_EQ(notebook::pickForDelete(notes, 0, "แกง"), 1);       // one match: that one
    CHECK_EQ(notebook::pickForDelete(notes, 0, "ซื้อ"), notebook::kAmbiguous);  // used to delete both
    CHECK_EQ(notebook::pickForDelete(notes, 0, "ไม่มี"), notebook::kNone);
    CHECK_EQ(notebook::pickForDelete(notes, 0, ""), notebook::kNone);  // nothing given: nothing picked
    CHECK(notebook::matches(notes[0], 0, "นม"));                     // text counts too
    CHECK(!notebook::matches(notes[0], 0, nullptr));
}

TEST(json_file_status) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "pab_jsonfile_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string path = (dir / "notes.json").string();
    auto write = [](const std::string& p, const char* text) {
        FILE* f = fopen(p.c_str(), "wb");
        fputs(text, f);
        fclose(f);
    };
    JsonDocument doc;
    CHECK(jsonfile::loadStatus(path.c_str(), doc) == jsonfile::Status::Missing);
    write(path, "");
    CHECK(jsonfile::loadStatus(path.c_str(), doc) == jsonfile::Status::Missing);  // empty: nothing to lose
    write(path, "{\"notes\":[{\"id\":1,\"text\":\"a\"");                          // cut short / damaged
    CHECK(jsonfile::loadStatus(path.c_str(), doc) == jsonfile::Status::Unreadable);
    CHECK(!jsonfile::load(path.c_str(), doc));

    doc.clear();
    doc["notes"].to<JsonArray>().add<JsonObject>()["id"] = 7;
    CHECK(jsonfile::save(path.c_str(), doc));
    JsonDocument back;
    CHECK(jsonfile::loadStatus(path.c_str(), back) == jsonfile::Status::Ok);
    CHECK_EQ(back["notes"][0]["id"].as<int>(), 7);

    // power cut between "remove" and "rename": the .tmp copy is read
    fs::rename(path, path + ".tmp");
    JsonDocument tmp;
    CHECK(jsonfile::loadStatus(path.c_str(), tmp) == jsonfile::Status::Ok);
    CHECK_EQ(tmp["notes"][0]["id"].as<int>(), 7);
    fs::remove_all(dir);
}

// ============================================================
// Signed updates, radio redirects (T074)
// ============================================================

#include "util/HttpRedirect.h"

TEST(ota_signature_asset) {
    const char* json =
        "{\"tag_name\":\"v4.2.0\",\"assets\":["
        "{\"name\":\"PersonalAIBot-ESP32-v4.2.0-app.bin\",\"size\":3398455,\"browser_download_url\":\"https://g/a-app.bin\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.2.0-app.bin.sha256\",\"browser_download_url\":\"https://g/a-app.bin.sha256\"},"
        "{\"name\":\"PersonalAIBot-ESP32-v4.2.0-app.bin.sig\",\"browser_download_url\":\"https://g/a-app.bin.sig\"}]}";
    ota::Release r;
    CHECK(ota::parseRelease(json, strlen(json), r));
    CHECK(std::string(r.sigUrl) == "https://g/a-app.bin.sig");
    CHECK(std::string(r.appUrl) == "https://g/a-app.bin");
    const char* unsignedRel =
        "{\"tag_name\":\"v4.1.0\",\"assets\":["
        "{\"name\":\"x-app.bin\",\"browser_download_url\":\"https://g/x-app.bin\"},"
        "{\"name\":\"x-app.bin.sha256\",\"browser_download_url\":\"https://g/x-app.bin.sha256\"}]}";
    CHECK(ota::parseRelease(unsignedRel, strlen(unsignedRel), r));  // complete; a board with a key refuses it
    CHECK(r.sigUrl[0] == '\0');

    // tools/make_release.py writes base64(DER) + newline - a real one (71 bytes)
    const char* sigText = "MEUCIQCspirxglv2EUsXBN/psNOZFUvjIoaWghoTsWz2RRS+2gIgfsUXhQRrUlTug6lx60CG9/8Ram2kvDJG5jydDL+TKZo=\n";
    uint8_t sig[80];
    CHECK_EQ(ota::parseSignature(sigText, strlen(sigText), sig, sizeof(sig)), (size_t)71);
    CHECK_EQ(sig[0], 0x30);
    const std::string padded = "  " + std::string(sigText, strlen(sigText) - 1) + "\r\n";  // CRLF from a Windows PC
    CHECK_EQ(ota::parseSignature(padded.c_str(), padded.size(), sig, sizeof(sig)), (size_t)71);
    CHECK_EQ(ota::parseSignature("", 0, sig, sizeof(sig)), (size_t)0);
    CHECK_EQ(ota::parseSignature("not base64!!", 12, sig, sizeof(sig)), (size_t)0);
    CHECK_EQ(ota::parseSignature("QUJDREVGR0hJSktM", 16, sig, sizeof(sig)), (size_t)0);  // base64, not DER
    const std::string twoLines = std::string(sigText) + "MEUCIQ==\n";
    CHECK_EQ(ota::parseSignature(twoLines.c_str(), twoLines.size(), sig, sizeof(sig)), (size_t)0);
    const std::string html = "<html><body>Not Found</body></html>";  // an error page instead of the asset
    CHECK_EQ(ota::parseSignature(html.c_str(), html.size(), sig, sizeof(sig)), (size_t)0);
    uint8_t small[16];
    CHECK_EQ(ota::parseSignature(sigText, strlen(sigText), small, sizeof(small)), (size_t)0);  // never overruns
}

TEST(radio_redirect_resolve) {
    char out[128];
    auto is = [&](const char* base, const char* loc, const char* want) {
        return redirect::resolve(base, loc, out, sizeof(out)) && !strcmp(out, want);
    };
    CHECK(is("http://a.com/x", "https://cdn.b.com/live.mp3", "https://cdn.b.com/live.mp3"));
    CHECK(is("https://a.com:8000/x/y.pls", "/stream", "https://a.com:8000/stream"));
    CHECK(is("http://a.com/x/y.pls?id=3", "live.mp3", "http://a.com/x/live.mp3"));
    CHECK(is("http://a.com/x/", "live.mp3", "http://a.com/x/live.mp3"));
    CHECK(is("http://a.com", "live.mp3", "http://a.com/live.mp3"));
    CHECK(is("http://a.com:8000", "/;", "http://a.com:8000/;"));
    CHECK(is("https://a.com/x", "//cdn.b.com/s", "https://cdn.b.com/s"));
    CHECK(is("http://a.com/radio?x=1", "?x=2", "http://a.com/radio?x=2"));
    CHECK(is("http://a.com/x", " /stream \r", "http://a.com/stream"));  // stray spaces / CR from the header
    CHECK(!redirect::resolve("http://a.com/x", "", out, sizeof(out)));
    CHECK(!redirect::resolve("not a url", "/stream", out, sizeof(out)));
    CHECK(!redirect::resolve(nullptr, "/s", out, sizeof(out)));
    char tiny[16];
    CHECK(!redirect::resolve("http://a.com/x", "/a-very-long-stream-path", tiny, sizeof(tiny)));  // never overruns
    CHECK(redirect::resolve("http://a.com/x", "/s", tiny, sizeof(tiny)) && !strcmp(tiny, "http://a.com/s"));
}

// ============================================================
// Remembered Wi-Fi networks (T099)
// ============================================================

#include "util/WifiKnown.h"

TEST(wifi_known_networks) {
    wifiknown::List l;
    CHECK(l.remember("Home", "pass1"));
    CHECK(!l.remember("Home", "pass1"));        // already the latest, same password: nothing to write
    CHECK(l.remember("Office", "pw2"));
    CHECK(l.remember("Home", "pass1"));         // used again: becomes the latest
    CHECK(l.remember("Home", "newpass"));
    CHECK_EQ(l.size(), (size_t)2);
    CHECK(!strcmp(l.at((size_t)l.find("Home")).pass, "newpass"));
    CHECK(l.remember("Cafe", ""));              // open network
    CHECK(!l.remember("", "x"));                // no name
    CHECK(!l.remember("123456789012345678901234567890123", "x"));  // 33 bytes: too long for an SSID

    // full: the least recently used goes (Office)
    for (const char* s : {"A", "B", "C"}) CHECK(l.remember(s, "p"));
    CHECK_EQ(l.size(), wifiknown::kMax);
    CHECK(l.remember("D", "p"));
    CHECK_EQ(l.size(), wifiknown::kMax);
    CHECK(l.find("Office") < 0 && l.find("Home") >= 0 && l.find("D") >= 0);
    CHECK(l.forget("D") && !l.forget("D"));

    // pick: strongest in range; within 8 dB the more recently used; unknown networks ignored
    wifiknown::List p;
    p.remember("Old", "1");
    p.remember("Recent", "2");
    const wifiknown::Seen far[] = {{"Neighbour", -40}, {"Old", -50}, {"Recent", -70}};
    CHECK(!strcmp(p.at((size_t)p.pick(far, 3)).ssid, "Old"));     // 20 dB stronger wins
    const wifiknown::Seen close[] = {{"Old", -55}, {"Recent", -60}};
    CHECK(!strcmp(p.at((size_t)p.pick(close, 2)).ssid, "Recent"));  // about the same: the one used last
    const wifiknown::Seen none[] = {{"Neighbour", -40}, {nullptr, -30}};
    CHECK_EQ(p.pick(none, 2), -1);
    CHECK_EQ(p.pick(nullptr, 0), -1);

    // the load path keeps the stored order numbers and refuses duplicates
    wifiknown::List q;
    CHECK(q.add("X", "1", 7) && !q.add("X", "2", 9));
    CHECK(q.remember("Y", "3") && q.at((size_t)q.find("Y")).used == 8);

    // stronger (T103): on a weak router, the remembered hotspot back next to the board wins by >= 10 dB
    wifiknown::List s;
    s.remember("HONOR X9d", "a");
    s.remember("Katebooncho 2", "b");
    const wifiknown::Seen back[] = {{"Katebooncho 2", -62}, {"HONOR X9d", -30}, {"Neighbour", -20}};
    CHECK(!strcmp(s.at((size_t)s.stronger(back, 3, "Katebooncho 2", -62, 10)).ssid, "HONOR X9d"));
    CHECK_EQ(s.stronger(back, 3, "HONOR X9d", -30, 10), -1);  // already on the strongest: the unknown one is ignored
    const wifiknown::Seen near[] = {{"Katebooncho 2", -60}, {"HONOR X9d", -55}};
    CHECK_EQ(s.stronger(near, 2, "Katebooncho 2", -60, 10), -1);  // 5 dB better: not worth dropping the link
    const wifiknown::Seen gone[] = {{"Katebooncho 2", -60}};
    CHECK_EQ(s.stronger(gone, 1, "Katebooncho 2", -60, 10), -1);
}


// ============================================================
// ThaiWater answers (util/ThaiWater.h, T100) - trimmed real records from 2026-10-25
// ============================================================

#include "util/ThaiWater.h"

TEST(thaiwater_parsing) {
    using namespace thaiwater;
    // situation by % of the bank (ThaiWater's own scale)
    CHECK_EQ(levelFromPercent(NAN), 0);
    CHECK_EQ(levelFromPercent(-13.67f), 1);
    CHECK_EQ(levelFromPercent(10), 1);
    CHECK_EQ(levelFromPercent(27.76f), 2);
    CHECK_EQ(levelFromPercent(30.01f), 3);
    CHECK_EQ(levelFromPercent(72.37f), 4);
    CHECK_EQ(levelFromPercent(124.7f), 5);
    CHECK(!strcmp(levelTh(5), "น้ำล้นตลิ่ง"));

    // public/waterlevel?province_code=50
    JsonDocument wl;
    CHECK(!deserializeJson(wl, R"JSON({"result": "OK", "data": [{"waterlevel_datetime": "2026-10-25 22:20", "waterlevel_msl": "794.36", "storage_percent": "-13.67", "diff_wl_bank": "1.95", "station": {"id": 1121228, "tele_station_name": {"en": "Mae Tom Bridge", "th": "สะพานน้ำแม่ต๋อม"}, "tele_station_oldcode": "MOU298"}, "basin": {"basin_name": {"th": "ลุ่มน้ำปิง", "en": "Ping Basin"}}, "geocode": {"amphoe_name": {"th": "อมก๋อย", "en": "Omkoi District"}, "tumbon_name": {"th": "อมก๋อย", "en": "Omkoi"}}}, {"waterlevel_datetime": "2026-10-25 22:00", "waterlevel_msl": "273.01", "storage_percent": "27.76", "diff_wl_bank": "7.62", "station": {"id": 1422304, "tele_station_name": {"th": "แม่น้ำปิงที่ อ.จอมทอง"}, "tele_station_oldcode": "BBU01"}, "basin": {"basin_name": {"th": "ลุ่มน้ำปิง", "en": "Ping Basin"}}, "geocode": {"amphoe_name": {"th": "ดอยหล่อ", "en": "Doi Lo District"}, "tumbon_name": {"th": "ดอยหล่อ", "en": "Doi Lo"}}}, {"waterlevel_datetime": "2026-10-25 18:00", "waterlevel_msl": "265.06", "storage_percent": "72.37", "diff_wl_bank": "2.99", "station": {"id": 3164, "tele_station_name": {"th": "บ้านสบสอย"}, "tele_station_oldcode": "P.73"}, "basin": {"basin_name": {"th": "ลุ่มน้ำปิง", "en": "Ping Basin"}}, "geocode": {"amphoe_name": {"th": "จอมทอง", "en": "Chom Thong District"}, "tumbon_name": {"th": "แม่สอย", "en": "Mae Soi"}}}]})JSON"));
    WaterLevel st[8];
    size_t matched = 0;
    size_t n = pickWaterLevels(wl["data"], "", st, 8, matched);
    CHECK_EQ(n, (size_t)3);
    CHECK_EQ(matched, (size_t)3);
    CHECK(!strcmp(st[0].name, "บ้านสบสอย") && st[0].id == 3164 && st[0].level == 4);  // most filled first
    CHECK(!strcmp(st[0].code, "P.73") && !strcmp(st[0].river, "ลุ่มน้ำปิง") && !strcmp(st[0].place, "อ.จอมทอง"));
    CHECK(fabsf(st[0].msl - 265.06f) < 0.01f && fabsf(st[0].toBank - 2.99f) < 0.01f);
    CHECK(!strcmp(st[0].time, "2026-10-25 18:00"));
    CHECK_EQ(st[1].level, 2);
    CHECK_EQ(st[2].level, 1);  // a negative % = below the gauge's low mark: critically low
    n = pickWaterLevels(wl["data"], "จอมทอง", st, 8, matched);  // station name or district
    CHECK_EQ(matched, (size_t)2);
    n = pickWaterLevels(wl["data"], "ปิง", st, 8, matched);     // the basin
    CHECK_EQ(matched, (size_t)3);
    n = pickWaterLevels(wl["data"], "P.73", st, 8, matched);    // the station code
    CHECK(matched == 1 && st[0].id == 3164);
    n = pickWaterLevels(wl["data"], "", st, 2, matched);        // only the 2 most filled are kept
    CHECK(n == 2 && matched == 3 && st[1].level == 2);
    CHECK_EQ(pickWaterLevels(wl["data"], "ไม่มีสถานีนี้", st, 8, matched), (size_t)0);

    // public/waterlevel_graph: nulls skipped, averaged into buckets
    JsonDocument gr;
    CHECK(!deserializeJson(gr, R"JSON({"result": "OK", "data": {"graph_data": [{"datetime": "2026-10-23 00:00", "value": 3.324}, {"datetime": "2026-10-23 00:10", "value": 3.324}, {"datetime": "2026-10-23 00:20", "value": 3.325}, {"datetime": "2026-10-23 00:30", "value": 3.323}, {"datetime": "2026-10-23 00:40", "value": 3.323}, {"datetime": "2026-10-25 22:40", "value": null}], "min_bank": 2.139, "warning_level": null, "critical_level": null}})JSON"));
    float v[60];
    char first[17], last[17];
    CHECK_EQ(downsample(gr["data"]["graph_data"], v, 60, first, last, sizeof(first)), (size_t)5);
    CHECK(!strcmp(first, "2026-10-23 00:00") && !strcmp(last, "2026-10-23 00:40"));
    CHECK_EQ(downsample(gr["data"]["graph_data"], v, 2, first, last, sizeof(first)), (size_t)2);
    CHECK(fabsf(v[0] - 3.3243f) < 0.001f && fabsf(v[1] - 3.323f) < 0.001f);
    CHECK(fabsf(num(gr["data"]["min_bank"]) - 2.139f) < 0.001f);
    CHECK(isnan(num(gr["data"]["warning_level"])));
    char day[12];
    CHECK(dayBefore("2026-10-01 00:10", 1, day, sizeof(day)) && !strcmp(day, "2026-09-30"));
    CHECK(dayBefore("2028-03-01 06:00", 1, day, sizeof(day)) && !strcmp(day, "2028-02-29"));
    CHECK(dayBefore("2026-10-25 22:30", 0, day, sizeof(day)) && !strcmp(day, "2026-10-25"));
    CHECK(!dayBefore("", 1, day, sizeof(day)));

    // public/rain_24h?province_code=50
    JsonDocument rn;
    CHECK(!deserializeJson(rn, R"JSON({"result": "OK", "data": [{"rain_24h": 19.2, "rainfall_datetime": "2026-10-25 22:00", "station": {"tele_station_name": {"en": "Piang Luang", "th": "อบต.เปียงหลวง"}}, "geocode": {"amphoe_name": {"th": "เวียงแหง", "en": "Wiang Haeng District"}, "tumbon_name": {"th": "เปียงหลวง", "en": "Piang Luang"}}}, {"rain_24h": 12, "rainfall_datetime": "2026-10-25 21:00", "station": {"tele_station_name": {"th": "บ้านม่วงเครือ"}}, "geocode": {"amphoe_name": {"th": "เวียงแหง", "en": "Wiang Haeng District"}, "tumbon_name": {"th": "เปียงหลวง", "en": "Piang Luang"}}}, {"rain_24h": 0, "rainfall_datetime": "2026-10-25 22:00", "station": {"tele_station_name": {"en": "Mae Sao bridge", "th": "สะพานห้วยแม่สาว"}}, "geocode": {"amphoe_name": {"th": "แม่อาย", "en": "Mae Ai District"}, "tumbon_name": {"th": "แม่สาว", "en": "Mae Sao"}}}, {"rain_24h": 0, "rainfall_datetime": "2026-10-25 21:00", "station": {"tele_station_name": {"th": "บ้านปางอั้น"}}, "geocode": {"amphoe_name": {"th": "ดอยสะเก็ด", "en": "Doi Saket District"}, "tumbon_name": {"th": "ป่าเมี่ยง", "en": "Pa Miang"}}}]})JSON"));
    Rain top[8];
    RainSummary sum;
    n = pickRain(rn["data"], "rain_24h", "", top, 8, sum);
    CHECK_EQ(n, (size_t)4);
    CHECK(!strcmp(top[0].name, "อบต.เปียงหลวง") && fabsf(top[0].mm - 19.2f) < 0.01f && !strcmp(top[0].place, "อ.เวียงแหง"));
    CHECK(sum.stations == 4 && sum.wet == 2 && fabsf(sum.max - 19.2f) < 0.01f && fabsf(sum.avg - 7.8f) < 0.01f);
    CHECK(!strcmp(sum.time, "2026-10-25 22:00"));
    n = pickRain(rn["data"], "rain_24h", "เวียงแหง", top, 8, sum);
    CHECK(sum.stations == 2 && n == 2);
    CHECK(!strcmp(rainTh(0), "ไม่มีฝน") && !strcmp(rainTh(19.2f), "ฝนปานกลาง") && !strcmp(rainTh(40), "ฝนหนัก"));
    // rain_7d comes as a string ("25.90")
    JsonDocument r7;
    CHECK(!deserializeJson(r7, R"({"data":[{"rain_7d":"25.90","station":{"tele_station_name":{"th":"A"}},"geocode":{}}]})"));
    CHECK(pickRain(r7["data"], "rain_7d", "", top, 8, sum) == 1 && fabsf(top[0].mm - 25.9f) < 0.01f);
    char lbl[64];  // like WaterLevel::place (Thai = 3 bytes a character)
    districtLabel(lbl, sizeof(lbl), "เขตบางรัก");
    CHECK(!strcmp(lbl, "เขตบางรัก"));
    districtLabel(lbl, sizeof(lbl), "บางขุนเทียน", true);  // ThaiWater's Bangkok districts come without "เขต"
    CHECK(!strcmp(lbl, "เขตบางขุนเทียน"));

    // "P.1" is that station, not also P.13 / P.17 (board test 2026-10-25); a part of a code still finds them all
    JsonDocument codes;
    CHECK(!deserializeJson(codes, R"({"data":[
        {"storage_percent":"51","station":{"id":1,"tele_station_name":{"th":"สะพานนวรัฐ"},"tele_station_oldcode":"P.1"},"geocode":{}},
        {"storage_percent":"60","station":{"id":13,"tele_station_name":{"th":"บ้านหนึ่ง"},"tele_station_oldcode":"P.13"},"geocode":{}},
        {"storage_percent":"40","station":{"id":17,"tele_station_name":{"th":"บ้านสอง"},"tele_station_oldcode":"P.17"},"geocode":{}}]})"));
    n = pickWaterLevels(codes["data"], "P.1", st, 8, matched);
    CHECK(matched == 1 && st[0].id == 1);
    n = pickWaterLevels(codes["data"], "สะพานนวรัฐ", st, 8, matched);
    CHECK(matched == 1 && st[0].id == 1);
    n = pickWaterLevels(codes["data"], "P.", st, 8, matched);
    CHECK(matched == 3 && st[0].id == 13);
}

// whole country: one row per province, the highest station first (T100 province rankings)
TEST(thaiwater_province_ranking) {
    using namespace thaiwater;
    JsonDocument rain;
    CHECK(!deserializeJson(rain, R"({"data":[
        {"rain_24h":19.2,"station":{"tele_station_name":{"th":"อบต.เปียงหลวง"}},"geocode":{"province_code":"50","province_name":{"th":"เชียงใหม่"},"amphoe_name":{"th":"เวียงแหง"}}},
        {"rain_24h":0,"station":{"tele_station_name":{"th":"บ้านปางอั้น"}},"geocode":{"province_code":"50","province_name":{"th":"เชียงใหม่"},"amphoe_name":{"th":"ดอยสะเก็ด"}}},
        {"rain_24h":74.5,"station":{"tele_station_name":{"th":"ส.คลองสนามชัย"}},"geocode":{"province_code":"10","province_name":{"th":"กรุงเทพมหานคร"},"amphoe_name":{"th":"บางขุนเทียน"}}},
        {"rain_24h":8,"station":{"tele_station_name":{"th":"ปตร.บึงขวาง"}},"geocode":{"province_code":"10","province_name":{"th":"กรุงเทพมหานคร"},"amphoe_name":{"th":"มีนบุรี"}}},
        {"rain_24h":30,"station":{"tele_station_name":{"th":"อุ้มผาง"}},"geocode":{"province_code":"63","province_name":{"th":"ตาก"},"amphoe_name":{"th":"อุ้มผาง"}}},
        {"rain_24h":99,"station":{"tele_station_name":{"th":"เวียงจันทน์"}},"geocode":{"province_code":"","province_name":{"th":"สาธารณรัฐประชาธิปไตยประชาชนลาว"}}},
        {"rain_24h":null,"station":{"tele_station_name":{"th":"ไม่มีค่า"}},"geocode":{"province_code":"63"}}]})"));
    static ProvinceRank slots[kProvinceSlots];  // ~25 KB (the board keeps it in PSRAM)
    ProvinceRank top[8];
    size_t provinces = 0, stations = 0;
    // fed one station at a time, as the board parses the nationwide answer
    auto rank = [&](JsonArrayConst data, const char* key, bool level, const char* query, size_t max) {
        ProvinceRanker r(slots, key, level, query);
        for (JsonObjectConst s : data) r.add(s);
        stations = r.stations();
        return r.top(top, max, provinces);
    };
    size_t n = rank(rain["data"], "rain_24h", false, "", 8);
    CHECK_EQ(n, (size_t)3);
    CHECK(provinces == 3 && stations == 5);  // Laos and the missing value left out
    CHECK(top[0].code == 10 && !strcmp(top[0].name, "กรุงเทพมหานคร") && fabsf(top[0].value - 74.5f) < 0.01f);
    CHECK(!strcmp(top[0].station, "ส.คลองสนามชัย") && !strcmp(top[0].place, "เขตบางขุนเทียน"));
    CHECK(top[0].stations == 2 && top[0].count == 2);
    CHECK(top[1].code == 63 && top[2].code == 50);
    CHECK(top[2].stations == 2 && top[2].count == 1);  // 0 mm is not "with rain"
    n = rank(rain["data"], "rain_24h", false, "", 2);
    CHECK(n == 2 && provinces == 3 && top[1].code == 63);  // only the top 2 kept, all 3 counted

    JsonDocument wl;
    CHECK(!deserializeJson(wl, R"({"data":[
        {"storage_percent":"124.7","station":{"tele_station_name":{"th":"วัดท่าเจดีย์"},"tele_station_oldcode":"TTC06"},"basin":{"basin_name":{"th":"ลุ่มน้ำท่าจีน"}},"geocode":{"province_code":"72","province_name":{"th":"สุพรรณบุรี"},"amphoe_name":{"th":"สองพี่น้อง"}}},
        {"storage_percent":"80","station":{"tele_station_name":{"th":"ข"}},"basin":{"basin_name":{"th":"ลุ่มน้ำท่าจีน"}},"geocode":{"province_code":"72","province_name":{"th":"สุพรรณบุรี"}}},
        {"storage_percent":"40","station":{"tele_station_name":{"th":"ค"}},"basin":{"basin_name":{"th":"ลุ่มน้ำท่าจีน"}},"geocode":{"province_code":"72","province_name":{"th":"สุพรรณบุรี"}}},
        {"storage_percent":"72.37","station":{"tele_station_name":{"th":"บ้านสบสอย"},"tele_station_oldcode":"P.73"},"basin":{"basin_name":{"th":"ลุ่มน้ำปิง"}},"geocode":{"province_code":"50","province_name":{"th":"เชียงใหม่"},"amphoe_name":{"th":"จอมทอง"}}},
        {"storage_percent":"-13.67","station":{"tele_station_name":{"th":"สะพานน้ำแม่ต๋อม"}},"basin":{"basin_name":{"th":"ลุ่มน้ำปิง"}},"geocode":{"province_code":"50","province_name":{"th":"เชียงใหม่"}}}]})"));
    n = rank(wl["data"], "storage_percent", true, "", 8);
    CHECK(n == 2 && top[0].code == 72 && fabsf(top[0].value - 124.7f) < 0.1f);
    CHECK(top[0].over == 1 && top[0].count == 2 && top[0].stations == 3);  // > 100 %: 1, > 70 %: 2
    CHECK(!strcmp(top[0].river, "ลุ่มน้ำท่าจีน") && !strcmp(top[0].station, "วัดท่าเจดีย์"));
    CHECK(top[1].code == 50 && top[1].over == 0 && top[1].count == 1);
    n = rank(wl["data"], "storage_percent", true, "ปิง", 8);  // one basin
    CHECK(n == 1 && top[0].code == 50 && stations == 2);

    // province_code as a number works too (the API sends "50" today)
    JsonDocument numeric;
    CHECK(!deserializeJson(numeric, R"({"data":[
        {"rain_24h":5,"station":{"tele_station_name":{"th":"ก"}},"geocode":{"province_code":50,"province_name":{"th":"เชียงใหม่"}}},
        {"rain_24h":9,"station":{"tele_station_name":{"th":"ข"}},"geocode":{"province_code":"63","province_name":{"th":"ตาก"}}}]})"));
    n = rank(numeric["data"], "rain_24h", false, "", 8);
    CHECK(n == 2 && top[0].code == 63 && top[1].code == 50 && stations == 2);
    CHECK_EQ(intOf(numeric["data"][0]["geocode"]["province_code"]), 50);
    CHECK_EQ(intOf(numeric["data"][1]["geocode"]["province_code"]), 63);
    CHECK_EQ(intOf(numeric["data"][0]["missing"]), 0);

    // the shared "best first, at most max" insertion: ties keep arrival order, overflow drops the lowest
    int best[3];
    size_t kept = 0;
    for (int v : {5, 9, 1, 9, 7}) kept = insertTop(best, kept, 3, v, [](int x) { return (float)x; });
    CHECK(kept == 3 && best[0] == 9 && best[1] == 9 && best[2] == 7);
}

// T168: stalled / truncated gzip + station-array streaming must never spin in ROM tinfl or cache partial rankings
TEST(thaiwater_stream_stall_and_truncation) {
    // 1) RFC 1952 gzip header validation + premature EOF detection
    auto checkHdr = [](const uint8_t* data, size_t len, bool& trunc) {
        size_t pos = 0;
        trunc = false;
        return gzip::skipHeader([&]() -> int { return pos < len ? data[pos++] : -1; }, trunc);
    };
    bool trunc = false;
    const uint8_t valid10[] = {0x1f, 0x8b, 0x08, 0x00, 0, 0, 0, 0, 0, 0x03};
    CHECK(checkHdr(valid10, sizeof(valid10), trunc) && !trunc);
    // FEXTRA (2 bytes) + FNAME ("r\0") + FCOMMENT ("c\0") + FHCRC (2 bytes)
    const uint8_t validFull[] = {0x1f, 0x8b, 0x08, 0x1e, 0, 0, 0, 0, 0, 0x03, 2, 0, 'x', 'y', 'r', 0, 'c', 0, 0x12, 0x34};
    CHECK(checkHdr(validFull, sizeof(validFull), trunc) && !trunc);
    // 3-byte truncated header: flags == -1 used to pass every (flags & bit) test and return true!
    const uint8_t cut3[] = {0x1f, 0x8b, 0x08};
    CHECK(!checkHdr(cut3, sizeof(cut3), trunc) && trunc);
    // truncated inside FNAME (no NUL before EOF)
    const uint8_t cutName[] = {0x1f, 0x8b, 0x08, 0x08, 0, 0, 0, 0, 0, 0x03, 'r', 'a', 'i', 'n'};
    CHECK(!checkHdr(cutName, sizeof(cutName), trunc) && trunc);
    // plain JSON body (not gzip): rejected without setting truncated
    const uint8_t plainJson[] = {'{', '"', 'd', '"', '}'};
    CHECK(!checkHdr(plainJson, sizeof(plainJson), trunc) && !trunc);

    // 2) T168 ROM tinfl zero-padding trap: if TINFL_FLAG_HAS_MORE_INPUT is cleared when a download stalls mid-block,
    // ESP32 ROM miniz (v9.1.15) pads infinite 0x00 bytes and emits 32 KB of phantom characters (HAS_MORE_OUTPUT = 2)
    // forever. Verify inflateStep ALWAYS passes kTinflFlagHasMoreInput and stops immediately on mid-stream stall.
    static uint8_t dict[gzip::kTinflLzDictSize];
    uint8_t inBuf[16] = {'A', 'B', 'C'};
    size_t inPos = 0, inLen = 3, dictPos = 0, outLen = 0;
    const uint8_t* out = nullptr;
    bool infDone = false;
    trunc = false;
    int calls = 0;
    auto romTinflMock = [&](const uint8_t* src, size_t* inSz, uint8_t*, uint8_t* dst, size_t* outSz, uint32_t flags) -> int {
        calls++;
        CHECK_EQ(flags, gzip::kTinflFlagHasMoreInput);  // MUST always be set
        if (*inSz > 0) {
            const size_t n = *inSz < *outSz ? *inSz : *outSz;
            memcpy(dst, src, n);
            *inSz = n;
            *outSz = n;
            return 1;  // TINFL_STATUS_NEEDS_MORE_INPUT (mid-block, more deflate data expected)
        }
        if (!(flags & gzip::kTinflFlagHasMoreInput)) {
            // Exact ROM miniz bug when flag is 0: fills the whole output window with phantom bytes forever!
            memset(dst, '0', *outSz);
            return 2;  // TINFL_STATUS_HAS_MORE_OUTPUT
        }
        *outSz = 0;
        return 1;  // TINFL_STATUS_NEEDS_MORE_INPUT
    };
    // First step consumes the 3 available bytes before the network stalls
    CHECK(gzip::inflateStep(inBuf, inPos, inLen, dict, dictPos, out, outLen, infDone, trunc,
                            [&]() { return false; }, romTinflMock));
    CHECK(outLen == 3 && memcmp(out, "ABC", 3) == 0 && !infDone && !trunc);
    // Next step hits the network stall (refill() == false): must terminate cleanly in 1 call with trunc == true!
    outLen = 0;
    CHECK(!gzip::inflateStep(inBuf, inPos, inLen, dict, dictPos, out, outLen, infDone, trunc,
                             [&]() { return false; }, romTinflMock));
    CHECK(infDone && trunc && calls == 2);

    // Complete stream reaching TINFL_STATUS_DONE (0) sets infDone without setting trunc
    inPos = 0;
    inLen = 2;
    dictPos = 0;
    infDone = false;
    trunc = false;
    CHECK(gzip::inflateStep(
        inBuf, inPos, inLen, dict, dictPos, out, outLen, infDone, trunc, [&]() { return false; },
        [&](const uint8_t* src, size_t* inSz, uint8_t*, uint8_t* dst, size_t* outSz, uint32_t) -> int {
            memcpy(dst, src, 2);
            *inSz = 2;
            *outSz = 2;
            return 0;  // TINFL_STATUS_DONE
        }));
    CHECK(infDone && !trunc && outLen == 2);

    // 3) thaiwater::parseJsonArrayItems: empty array, complete array, and mid-stream stall right after `}`
    struct MemStream {
        const char* p;
        size_t len, pos = 0;
        int peek() const { return pos < len ? (unsigned char)p[pos] : -1; }
        int next() { return pos < len ? (unsigned char)p[pos++] : -1; }
        struct Reader {
            MemStream* s;
            int read() { return s->next(); }
            size_t readBytes(char* b, size_t n) {
                size_t i = 0;
                for (int c; i < n && (c = s->next()) >= 0; i++) b[i] = (char)c;
                return i;
            }
        };
        Reader reader() { return Reader{this}; }
    };
    JsonDocument filter;
    filter["rain_24h"] = true;
    JsonDocument one;
    auto runArr = [&](const char* s, size_t& count) {
        MemStream ms{s, strlen(s)};
        count = 0;
        return thaiwater::parseJsonArrayItems(ms, filter, one, [&](JsonObjectConst) { count++; });
    };
    size_t count = 0;
    CHECK(runArr("]", count) && count == 0);
    CHECK(runArr("  \n ]", count) && count == 0);
    CHECK(runArr(R"({"rain_24h":10},{"rain_24h":25}])", count) && count == 2);
    // Stall right after `}` (before `,` or `]`): Stream::findUntil(",", "]") used to return false here (same as `]`)
    // and accept a 1-station partial nationwide ranking as ok = true!
    CHECK(!runArr(R"({"rain_24h":10})", count));
    CHECK(!runArr(R"({"rain_24h":10},)", count));
    CHECK(!runArr(R"({"rain_24h":10, "station": "cut)", count));
}

// a card's short time (graph axis, water cards)
TEST(time_short_stamp) {
    char buf[40];
    timefmt::shortStamp("2026-10-25 22:30", buf, sizeof(buf));
    CHECK(!strcmp(buf, "25/10 22:30"));
    timefmt::shortStamp("2026-10-05", buf, sizeof(buf));
    CHECK(!strcmp(buf, "5/10"));  // no time: no made-up 00:00
    timefmt::shortStamp("เมื่อวาน", buf, sizeof(buf));
    CHECK(!strcmp(buf, "เมื่อวาน"));
    timefmt::shortStamp(nullptr, buf, sizeof(buf));
    CHECK(!buf[0]);
}

// ============================================================
// T140: the eyes follow the reply's words (set_expression is no longer the model's)
// ============================================================

#include "util/EmotionCue.h"

TEST(emotion_cue_from_reply) {
    Emotion e = Emotion::Neutral;
    CHECK(emotioncue::find("ขอบคุณที่ถามนะคะ", e) && e == Emotion::Happy);
    CHECK(emotioncue::find("ขอเช็คราคาทองคำให้แป๊บนึงนะคะ", e) && e == Emotion::Thinking);
    CHECK(emotioncue::find("ขอโทษค่ะ ดึงข้อมูลไม่สำเร็จ", e) && e == Emotion::Worried);
    CHECK(emotioncue::find("ว้าว เยี่ยมไปเลยค่ะ", e) && e == Emotion::Surprised);  // the more specific group first
    CHECK(emotioncue::find("ราตรีสวัสดิ์ ฝันดีนะคะ", e) && e == Emotion::Sleepy);  // not "สวัสดี" = happy
    CHECK(emotioncue::find("I'm sorry to hear that", e) && e == Emotion::Sad);
    e = Emotion::Love;
    CHECK(!emotioncue::find("ราคา Bitcoin อยู่ที่ 80,847 ดอลลาร์ค่ะ", e) && e == Emotion::Love);  // nothing: unchanged
    CHECK(!emotioncue::find("", e) && !emotioncue::find(nullptr, e));
}

// ============================================================
// Wake word catalog (T145): one word at a time, picked in the settings
// ============================================================

#include "audio/WakeWordCatalog.h"

TEST(wake_word_catalog) {
    CHECK(wakewords::count() >= 2);
    // the indices are stored in NVS ("wakeid"): the first two keep their meaning from the old setting
    CHECK(!strcmp(wakewords::at(0)->key, "jarvis") && !strcmp(wakewords::at(1)->key, "hiesp"));
    CHECK(wakewords::at(wakewords::count()) == nullptr);
    CHECK_EQ(wakewords::find("alexa"), 2);
    CHECK_EQ(wakewords::find("Hi ESP"), 1);
    CHECK_EQ(wakewords::find("hi esp"), 1);
    CHECK_EQ(wakewords::find("0"), 0);
    CHECK_EQ(wakewords::find("99"), -1);
    CHECK_EQ(wakewords::find("12abc"), -1);
    CHECK_EQ(wakewords::find("nobody"), -1);
    CHECK_EQ(wakewords::find(""), -1);
    CHECK_EQ(wakewords::find(nullptr), -1);
    CHECK_EQ(wakewords::findModel("wn9_jarvis_tts"), 0);
    CHECK_EQ(wakewords::findModel("wn9_unknown"), -1);
    CHECK(wakewords::at((size_t)wakewords::findModel("wn9_unknown")) == nullptr);  // -1 -> no entry
    // the old "both" (2) becomes one word
    CHECK_EQ(wakewords::fromLegacy(0), 0);
    CHECK_EQ(wakewords::fromLegacy(1), 1);
    CHECK_EQ(wakewords::fromLegacy(2), 1);
    // keys, labels and models are unique (a key must not find another word's label)
    for (size_t i = 0; i < wakewords::count(); i++) {
        CHECK_EQ(wakewords::find(wakewords::at(i)->key), (int)i);
        CHECK_EQ(wakewords::find(wakewords::at(i)->label), (int)i);
        CHECK_EQ(wakewords::findModel(wakewords::at(i)->model), (int)i);
        CHECK(strlen(wakewords::at(i)->model) < 24);  // WakeWord::_model
    }
}

TEST(wake_word_sensitivity) {
    CHECK_EQ(wakewords::nextThreshold(50), 55);
    CHECK_EQ(wakewords::nextThreshold(55), 60);
    CHECK_EQ(wakewords::nextThreshold(65), 70);
    CHECK_EQ(wakewords::nextThreshold(70), 40);  // wraps to the most sensitive (T146)
    CHECK_EQ(wakewords::nextThreshold(52), 55);  // between steps: the next one up
    CHECK_EQ(wakewords::nextThreshold(40), 45);
    CHECK_EQ(wakewords::nextThreshold(45), 50);
    CHECK_EQ(wakewords::nextThreshold(39), 40);
    CHECK_EQ(wakewords::nextThreshold(99), 40);
    CHECK(!strcmp(wakewords::sensitivityLabel(40), "ตื่นง่ายที่สุด"));
    CHECK(!strcmp(wakewords::sensitivityLabel(50), "ตื่นง่าย"));
    CHECK(!strcmp(wakewords::sensitivityLabel(60), "กลาง"));
    CHECK(!strcmp(wakewords::sensitivityLabel(70), "ตื่นยากสุด"));
}

// every catalog word is in the committed pack (models/srmodels.bin), so a USB flash offers them all
TEST(wake_word_pack_has_catalog) {
    std::string dir = __FILE__;
    const size_t slash = dir.find_last_of("/\\");
    dir = slash == std::string::npos ? "." : dir.substr(0, slash);
    FILE* f = fopen((dir + "/../models/srmodels.bin").c_str(), "rb");
    CHECK(f != nullptr);
    if (!f) return;
    std::vector<unsigned char> head(64 * 1024);
    const size_t n = fread(head.data(), 1, head.size(), f);
    fclose(f);
    CHECK(n > 4);
    auto u32 = [&](size_t at) { return (uint32_t)head[at] | head[at + 1] << 8 | head[at + 2] << 16 | (uint32_t)head[at + 3] << 24; };
    const uint32_t models = u32(0);
    std::set<std::string> names;
    size_t pos = 4;
    for (uint32_t m = 0; m < models && pos + 36 <= n; m++) {
        names.insert(std::string((const char*)&head[pos], strnlen((const char*)&head[pos], 32)));
        const uint32_t files = u32(pos + 32);
        pos += 36 + files * 40;  // name[32] + start + len per file
    }
    CHECK_EQ(names.size(), (size_t)models);
    for (size_t i = 0; i < wakewords::count(); i++) CHECK(names.count(wakewords::at(i)->model) == 1);
}

// T213: which font draws a code point, and which CJK font a language asks first for Han characters
TEST(scriptfont_script_and_cjk_order) {
    using namespace scriptfont;
    CHECK_EQ((int)scriptOf('A'), (int)Base);
    CHECK_EQ((int)scriptOf(0x0E01), (int)Base);   // ก
    CHECK_EQ((int)scriptOf(0x2026), (int)Base);   // … (in the Thai font)
    CHECK_EQ((int)scriptOf(0x2192), (int)Base);   // → (not in the Thai font: MultiFont then asks the CJK fonts)
    CHECK_EQ((int)scriptOf(0x00E9), (int)Ext);    // é
    CHECK_EQ((int)scriptOf(0x01CE), (int)Ext);    // ǎ (pinyin)
    CHECK_EQ((int)scriptOf(0x1ECF), (int)Ext);    // ỏ (Vietnamese)
    CHECK_EQ((int)scriptOf(0x0416), (int)Ext);    // Ж
    CHECK_EQ((int)scriptOf(0x3053), (int)Kana);   // こ
    CHECK_EQ((int)scriptOf(0x30AB), (int)Kana);   // カ
    CHECK_EQ((int)scriptOf(0xC548), (int)Hangul); // 안
    CHECK_EQ((int)scriptOf(0x3131), (int)Hangul); // ㄱ
    CHECK_EQ((int)scriptOf(0x65E5), (int)Han);    // 日
    CHECK_EQ((int)scriptOf(0x3002), (int)Han);    // 。
    CHECK_EQ((int)scriptOf(0xFF1F), (int)Han);    // ？

    CHECK_EQ((int)cjkForLanguage("ja", Kr), (int)Ja);
    CHECK_EQ((int)cjkForLanguage("JA-jp", Kr), (int)Ja);
    CHECK_EQ((int)cjkForLanguage("zh-CN", Ja), (int)Cn);
    CHECK_EQ((int)cjkForLanguage("cmn", Ja), (int)Cn);
    CHECK_EQ((int)cjkForLanguage("ko", Ja), (int)Kr);
    CHECK_EQ((int)cjkForLanguage("th", Kr), (int)Kr);     // not a CJK language: the fallback
    CHECK_EQ((int)cjkForLanguage("java", Kr), (int)Kr);   // a prefix alone is not the code
    CHECK_EQ((int)cjkForLanguage(nullptr, Cn), (int)Cn);
    // every livelang code maps without surprises: only ja / zh / ko pick a CJK font
    CHECK_EQ((int)cjkForLanguage(livelang::find("จีน")->code, Ja), (int)Cn);
    CHECK_EQ((int)cjkForLanguage(livelang::find("เกาหลี")->code, Ja), (int)Kr);
    CHECK_EQ((int)cjkForLanguage(livelang::find("อังกฤษ")->code, Ja), (int)Ja);

    Cjk o[3];
    hanOrder(Ja, o);
    CHECK(o[0] == Ja && o[1] == Cn && o[2] == Kr);
    hanOrder(Cn, o);
    CHECK(o[0] == Cn && o[1] == Ja && o[2] == Kr);
    hanOrder(Kr, o);
    CHECK(o[0] == Kr && o[1] == Ja && o[2] == Cn);

    const Cjk before = preferred();
    setPreferred(Cn);
    CHECK_EQ((int)preferred(), (int)Cn);
    setPreferred(before);
}

// T210: the reply's words reach the screen when the speaker plays them (cards follow the words)
// T272: gemini-4-live-translate's system instruction (set at setup only): names / terms kept, a polite register, the
// Thai particle of the voice's gender only when it speaks Thai
TEST(livelang_translate_instruction) {
    char si[512];
    const int n = livelang::translateInstruction(si, sizeof(si), "th", 0);
    CHECK(n > 0 && n < (int)sizeof(si));  // never cut
    CHECK(strstr(si, "iPhone") != nullptr);
    CHECK(strstr(si, "never translate or transliterate") != nullptr);
    CHECK(strstr(si, "\"ค่ะ\"") != nullptr);
    CHECK(strstr(si, "ครับ") == nullptr);
    livelang::translateInstruction(si, sizeof(si), "th", 1);
    CHECK(strstr(si, "\"ครับ\"") != nullptr);
    CHECK(strstr(si, "ค่ะ") == nullptr);
    livelang::translateInstruction(si, sizeof(si), "th", 2);  // neutral: no particle
    CHECK(strstr(si, "ค่ะ") == nullptr && strstr(si, "ครับ") == nullptr);
    livelang::translateInstruction(si, sizeof(si), "en", 0);  // not Thai: no particle
    CHECK(strstr(si, "In Thai") == nullptr);
    CHECK(strstr(si, "polite") != nullptr);
    livelang::translateInstruction(si, sizeof(si), nullptr, 0);
    CHECK(strstr(si, "In Thai") == nullptr);
}

// T212: the interpreter's languages and the phrases that end the interpreter / meeting notes
TEST(livelang_codes_and_stop_words) {
    CHECK(!strcmp(livelang::find("ja")->code, "ja"));
    CHECK(!strcmp(livelang::find("JA-jp")->code, "ja"));
    CHECK(!strcmp(livelang::find("Japanese")->code, "ja"));
    CHECK(!strcmp(livelang::find("ญี่ปุ่น")->code, "ja"));
    CHECK(!strcmp(livelang::find("ภาษาจีนกลาง")->code, "zh"));
    CHECK(!strcmp(livelang::find("zh-CN")->code, "zh"));
    CHECK(!strcmp(livelang::find("cn")->code, "zh"));
    CHECK(!strcmp(livelang::find("อังกฤษ")->code, "en"));
    CHECK(livelang::find("klingon") == nullptr);
    CHECK(livelang::find("") == nullptr);
    CHECK(!strcmp(livelang::label("ko"), "เกาหลี"));
    CHECK(!strcmp(livelang::label("xx"), "xx"));  // not in the table: the code itself
    // spaces between the Thai words (the transcript splits them) and either mode's own phrases only
    CHECK(livelang::stopWord("โอเค หยุด แปล ได้แล้ว", false));
    CHECK(livelang::stopWord("Please STOP translating now", false));
    CHECK(!livelang::stopWord("แปลประโยคนี้หน่อย", false));
    CHECK(!livelang::stopWord("หยุดแปล", true));
    CHECK(livelang::stopWord("วันนี้พอแค่นี้ จบการประชุมครับ", true));
    CHECK(livelang::stopWord("หยุด จด ก่อน", true));
    CHECK(!livelang::stopWord("จดตัวเลขนี้ไว้", true));
    // T247: what the user's Spotpear heard - "ปิดโหมดแล้วไปภาษา" / its translation "Turn off the mode"
    CHECK(livelang::stopWord("ปิดโหมดแล้วไปภาษา", false));
    CHECK(livelang::stopWord(" Turn off the mode and go to language", false));
    CHECK(!livelang::stopWord("ปิดโหมดแปล", true));  // the meeting notes keep their own phrases
    CHECK(livelang::stopWord("ปิดโหมด ล่าม", false));
    CHECK(!livelang::stopWord("ปิดโหมดเครื่องบินด้วยนะ", false));  // said to the other person
    // "หยุดแป๊บ" (a misheard "หยุดแปล") only when it is the whole piece heard - people say it to each other too
    CHECK(livelang::stopWordAlone("หยุดแป๊บ"));
    CHECK(livelang::stopWordAlone(" หยุด แป๊บ."));
    CHECK(!livelang::stopWordAlone("เดี๋ยวหยุดแป๊บนึงนะ"));
    CHECK(!livelang::stopWordAlone("สวัสดี"));
    CHECK(!livelang::stopWord("หยุดแป๊บ", false));
    CHECK(!livelang::stopWord(nullptr, true));
    // T238: the translation of the stop phrase (Live Translate said it for "หยุดแปลได้แล้ว") and more ways to say it
    CHECK(livelang::stopWord(" Stop translating now.", false));
    CHECK(livelang::stopWord("Please stop interpreting", false));
    CHECK(livelang::stopWord("ช่วยหยุด การแปล ก่อน", false));
    CHECK(livelang::stopWord("ออกจากโหมดล่ามได้เลย", false));
    CHECK(!livelang::stopWord(" Translate", false));  // what it said for a misheard "หยุดแปล" ("You" + "แปล")
    CHECK(!livelang::stopWord("I stopped by the station", false));

    // T251: the reply says the interpreter is on (the user's board: said without calling live_translate)
    std::string to, fr;
    CHECK(livelang::claimsInterpreterOn("ฉันเปิดโหมดแปลภาษาไทยเป็นภาษาอังกฤษให้แล้วนะคะ พูดต่อได้เลยค่ะ ถ้าต้องการ "
                                        "หยุดแปลแค่บอกว่า หยุดแปลนะคะ", to, fr));
    CHECK(to == "en" && fr == "th");
    CHECK(livelang::claimsInterpreterOn("เปิด โหมดล่าม ภาษาญี่ปุ่น ให้เรียบร้อยค่ะ", to, fr));
    CHECK(to == "ja" && fr.empty());
    CHECK(livelang::claimsInterpreterOn("ได้เลยค่ะ เปิดโหมดแปลภาษาจีนเป็นภาษาไทยให้แล้ว", to, fr));
    CHECK(to == "th" && fr == "zh");
    CHECK(livelang::claimsInterpreterOn("เปิดโหมดแปลให้แล้วค่ะ พูดได้เลย", to, fr));  // no language named
    CHECK(to.empty() && fr.empty());
    CHECK(livelang::claimsInterpreterOn("I've turned on the interpreter, Thai to Korean.", to, fr));
    CHECK(to == "ko" && fr == "th");
    CHECK(!livelang::claimsInterpreterOn("ฉันออกจากโหมดแปลภาษาให้เรียบร้อยแล้วนะคะ", to, fr));  // the way out
    CHECK(!livelang::claimsInterpreterOn("ปิดโหมดแปลให้แล้วค่ะ", to, fr));
    CHECK(!livelang::claimsInterpreterOn("ยังเปิดโหมดแปลไม่ได้ค่ะ ลองใหม่นะคะ", to, fr));
    CHECK(!livelang::claimsInterpreterOn("อยากให้เปิดโหมดแปลไหมคะ แล้วแปลเป็นภาษาอะไรดี", to, fr));  // an offer
    CHECK(!livelang::claimsInterpreterOn("เดี๋ยวเปิดโหมดแปลให้นะคะ", to, fr));  // no "done" in it
    CHECK(!livelang::claimsInterpreterOn("ฉันเปิดโหมดภาษาอังกฤษให้แล้วค่ะ", to, fr));  // its own language
    CHECK(!livelang::claimsInterpreterOn("The interpreter is not on yet.", to, fr));
    CHECK(!livelang::claimsInterpreterOn("สวัสดีค่ะบอส", to, fr));
    CHECK(!livelang::claimsInterpreterOn(nullptr, to, fr));

    // both are toolbox tools: one line each in use_tool, called as use_tool {name, args}
    ltm::MemoryStore memory;
    ltm::EpisodicLog episodes;
    sched::Scheduler scheduler;
    todo::TaskList tasks;
    struct NoDevice : DeviceOps {
        uint32_t nowEpoch() override { return kNow; }
        bool setLedColor(const char*) override { return true; }
        int setVolume(int v) override { return v; }
        int setBrightness(int v) override { return v; }
        int volume() override { return 50; }
        int brightness() override { return 50; }
        int micGain() override { return 3; }
        void configureDevice(const DeviceChange&, JsonObject) override {}
        void fillStatus(JsonObject) override {}
        bool setExpression(const char*) override { return true; }
        void requestSleep() override {}
        void requestMicMute() override {}
        bool stopRadio() override { return false; }
        const char* playRadio(const char*, JsonObject) override { return nullptr; }
        const char* playMusic(const char*, JsonObject) override { return nullptr; }
        bool applyAssistantChange(const AssistantChange&, JsonObject) override { return true; }
        void describeAssistant(JsonObject) override {}
    } dev;
    AgentTools tools(memory, episodes, scheduler, tasks, dev, kOff);
    CHECK_EQ(tools.findTool("live_translate"), 2);
    CHECK_EQ(tools.findTool("meeting_notes"), 2);
    JsonDocument r;
    JsonDocument a;
    a["target"] = "ja";
    CHECK(!tools.execute("live_translate", a.as<JsonObjectConst>(), r.to<JsonObject>()));  // the default: not on this device
    CHECK(std::string(r["error"] | "").find("not available") != std::string::npos);
    a.clear();
    a["action"] = "summarise";
    r.clear();
    CHECK(!tools.execute("meeting_notes", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(std::string(r["error"] | "").find("start, list, read or delete") != std::string::npos);
    a["action"] = "delete";  // T241: the AI deletes them too - which one it must say
    r.clear();
    CHECK(!tools.execute("meeting_notes", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(std::string(r["error"] | "").find("give id") != std::string::npos);
    a["all"] = true;  // (this device has no meeting notes)
    r.clear();
    CHECK(!tools.execute("meeting_notes", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(std::string(r["error"] | "").find("not available") != std::string::npos);
}

// T241: the meeting notes' SMART finals are the paragraph so far each time - merged, not written again and again
// (the finals of a 2-minute test on the board, 2026-11-28); the interpreter's pieces joined into sentences
TEST(livetext_paragraphs_and_captions) {
    const char* finals[] = {
        "ผ่านมาห้าปีแล้วนะ",
        "ผ่านมาห้าปีแล้วนะ เธอเนี่ยที่จริงแล้วเกลียดพ่อตัวเอง",
        "ผ่านมาห้าปีแล้วนะ เธอเนี่ยที่จริงแล้วเกลียดพ่อตัวเอง ตอนที่เธอเล่าเรื่องพ่อให้ฟังตรงช่องรับบริการ",
        "How cry",
        "How cry? Comporting.",
        "คดีฆาตกรรมที่เกี่ยวข้องกับพฤ",
        "คดีฆาตกรรมที่เกี่ยวข้องกับพฤติการณ์ที่คล้ายคลึงกันเกิดขึ้นอย่างต่อเนื่องในเมืองเล็กๆ แห่งหนึ่ง "
        "สร้างความหวาดกลัวให้กับชาวเมืองเป็นอย่างมาก ตำรวจท้องที่พยายามสืบสวนหาตัวคนร้ายแต่ก็ยังไม่สามารถจับกุมใครได้ "
        "จนกระทั่งมีพยานปากสำคัญคนหนึ่งอ้างว่าตนเองเห็นเหตุการณ์ทั้งหมดและสามารถระบุตัวฆาตกรได้",
        // SMART re-worded it (shorter words) and went on: still that paragraph
        "คดีฆาตกรรมที่มีพฤติการณ์คล้ายคลึงกันเกิดขึ้นต่อเนื่องในเมืองเล็กๆ สร้างความหวาดกลัวให้ชาวเมืองอย่างมาก "
        "ตำรวจท้องที่พยายามสืบสวนแต่ยังจับกุมใครไม่ได้ จนกระทั่งมีพยานปากสำคัญอ้างว่าเห็นเหตุการณ์ทั้งหมดและระบุตัวฆาตกรได้ "
        "ไม่ว่ายังไงก็ต้องไม่ปล่อยให้มีเหยื่อมากไปกว่านี้",
        "วันนี้เราจะคุยเรื่องงบประมาณไตรมาสหน้า",
        "ฝ่ายขายขอเพิ่มงบโฆษณาอีกห้าแสนบาท",
    };
    std::vector<std::string> paras;
    for (const char* f : finals) {
        if (!paras.empty() && livetext::revises(paras.back().c_str(), f)) paras.back() = f;
        else paras.push_back(f);
    }
    CHECK_EQ(paras.size(), (size_t)5);
    CHECK(paras[0] == finals[2]);
    CHECK(paras[1] == finals[4]);
    CHECK(paras[2] == finals[7]);
    CHECK(paras[3] == finals[8]);
    CHECK(!livetext::revises("แล้วก็ประชุมเสร็จตอนบ่ายสาม", "แล้วก็ไปกินข้าวกันที่ร้านหน้าออฟฟิศ"));  // same first words
    CHECK(!livetext::revises(finals[6], finals[5]));  // much shorter: not a replacement for it
    CHECK(!livetext::revises("", "x") && !livetext::revises("x", ""));
    CHECK(livetext::revises("Hello", "hello, world"));

    // the interpreter's pieces (as Live Translate sent them on the board, live_t4 / live_watch logs)
    std::string s;
    livetext::join(s, " this period.", false);
    CHECK(s == "this period.");
    livetext::join(s, " So open", livetext::endsSentence(s.data(), s.size()));
    CHECK(s == "this period.\nSo open");
    livetext::join(s, "it.", false);  // no space of its own: one is added between two English words
    CHECK(s == "this period.\nSo open it.");
    s = "I didn't find the topic that starts with";
    livetext::join(s, "\"Language Lesson\"", false);
    livetext::join(s, "followed by", false);
    livetext::join(s, "\"in progress.\"", false);
    CHECK(s == "I didn't find the topic that starts with \"Language Lesson\" followed by \"in progress.\"");
    CHECK(livetext::endsSentence(s.data(), s.size()));
    s = "พบหัวข้อที่ขึ้น";
    livetext::join(s, "ต้นด้วยบทเรียน", false);  // Thai: no space (the piece ended inside ขึ้นต้น)
    CHECK(s == "พบหัวข้อที่ขึ้นต้นด้วยบทเรียน");
    livetext::join(s, "ฉันหิวข้าวแล้ว", true);
    CHECK(s == "พบหัวข้อที่ขึ้นต้นด้วยบทเรียน\nฉันหิวข้าวแล้ว");
    s = "it";
    livetext::join(s, "'s fine", false);
    livetext::join(s, ", really", false);
    CHECK(s == "it's fine, really");
    s = "ฉันหิวข้าวแล้ว";
    livetext::join(s, "Hello there.", false);  // Thai then English: a space (they ran together on the board)
    livetext::join(s, "ครับ", false);
    CHECK(s == "ฉันหิวข้าวแล้ว Hello there. ครับ");
    s = "ราคา";
    livetext::join(s, "(บาท)", false);  // not before punctuation
    CHECK(s == "ราคา(บาท)");
    s = "x  ";
    livetext::join(s, "   ", true);  // nothing to add: nothing changes
    CHECK(s == "x  ");
    CHECK(!livetext::endsSentence("so open", 7));
    CHECK(livetext::endsSentence("何ですか？", strlen("何ですか？")));
    CHECK(livetext::endsSentence("Done! ", 6));
    CHECK(!livetext::endsSentence("", 0));

    char when[32];
    livetext::whenOf("20261128-0019.txt", when, sizeof(when));
    CHECK(!strcmp(when, "28/11/2026 00:19"));
    livetext::whenOf("20261128-0019-2.txt", when, sizeof(when));
    CHECK(!strcmp(when, "28/11/2026 00:19"));
    livetext::whenOf("meeting-123.txt", when, sizeof(when));
    CHECK(!strcmp(when, "meeting-123.txt"));
    CHECK(livetext::safeName("20261128-0019.txt"));
    CHECK(livetext::safeName("meeting-123.txt"));
    CHECK(!livetext::safeName("../secrets.txt"));
    CHECK(!livetext::safeName("a/b.txt"));
    CHECK(!livetext::safeName("x.json"));
    CHECK(!livetext::safeName(nullptr));
}

// T214: the language lessons' plain rules - the review boxes, the streak, the spoken sentence's score, the drill lines
TEST(lesson_schedule_score_and_tool) {
    // Leitner boxes: right = one box up (1, 2, 4, 8, 16 days), wrong = box 0 again today
    lesson::Review rv = lesson::review(0, true, 100);
    CHECK(rv.box == 1 && rv.due == 101);
    rv = lesson::review(3, true, 100);
    CHECK(rv.box == 4 && rv.due == 108);
    rv = lesson::review(5, true, 100);
    CHECK(rv.box == 5 && rv.due == 116);
    rv = lesson::review(4, false, 100);
    CHECK(rv.box == 0 && rv.due == 100);
    CHECK_EQ(lesson::nextStreak(0, 100, 0), (uint16_t)1);
    CHECK_EQ(lesson::nextStreak(99, 100, 4), (uint16_t)5);
    CHECK_EQ(lesson::nextStreak(100, 100, 5), (uint16_t)5);  // twice in a day
    CHECK_EQ(lesson::nextStreak(97, 100, 9), (uint16_t)1);   // a gap
    // 2025-10-14 16:00 Bangkok = day 20375 (local), 23:30 UTC the day before is already the 14th in Bangkok
    CHECK_EQ(lesson::dayNumber(kNow, kOff), (uint32_t)20375);
    CHECK_EQ(lesson::dayNumber(1760398200u, kOff), (uint32_t)20375);

    // Japanese: by character, punctuation not counted
    lesson::Score s = lesson::score("私は寿司を食べます。", "私は寿司を食べます");
    CHECK_EQ(s.pct, 100);
    CHECK(s.missed.empty());
    s = lesson::score("私は寿司を食べます。", "私は寿司食べます");  // を not heard: 2*8/(9+8)
    CHECK_EQ(s.pct, 94);
    CHECK(s.missed == "を");
    CHECK_EQ(s.tokens, (size_t)9);
    // English: by word, case and punctuation ignored; two gaps are two runs
    s = lesson::score("Where is the station?", "where is station");
    CHECK_EQ(s.pct, 86);
    CHECK(s.missed == "the");
    s = lesson::score("I would like a cup of coffee", "I like a cup coffee");
    CHECK(s.missed == "would / of");
    s = lesson::score("Where is the station?", "");
    CHECK_EQ(s.pct, 0);
    // Korean / Chinese by character, Vietnamese / French by word (accents kept: "ou" is not "où")
    CHECK_EQ(lesson::score("안녕하세요.", "안녕 하세요").pct, 100);
    CHECK_EQ(lesson::score("你好，谢谢！", "你好谢谢").pct, 100);
    CHECK_EQ(lesson::score("Xin chào", "xin chào.").pct, 100);
    s = lesson::score("Où est la gare", "ou est la gare");
    CHECK_EQ(s.pct, 75);
    CHECK(s.missed == "où");
    CHECK_EQ(lesson::score("ДОБРЫЙ день", "добрый день").pct, 100);  // Cyrillic case folded
    CHECK_EQ(lesson::score("ＡＢＣ１２３", "abc123").pct, 100);           // full-width letters / digits
    CHECK_EQ(lesson::score("。！？", "anything").tokens, (size_t)0);     // nothing to say

    // drill lines: "text | reading | meaning", one per line or ';', empty / punctuation-only lines dropped, at most 8
    const auto items = lesson::parseItems("食べる | taberu | กิน\n 飲む|nomu|ดื่ม ; ; 。\nHello");
    CHECK_EQ(items.size(), (size_t)3);
    CHECK(items[0].text == "食べる" && items[0].reading == "taberu" && items[0].meaning == "กิน");
    CHECK(items[1].text == "飲む" && items[1].reading == "nomu" && items[1].meaning == "ดื่ม");
    CHECK(items[2].text == "Hello" && items[2].reading.empty());
    CHECK_EQ(lesson::parseItems("a;b;c;d;e;f;g;h;i;j").size(), (size_t)8);

    // transcribe-live's language codes (BCP-47 with a region; Chinese is cmn-Hans-CN)
    CHECK(!strcmp(livelang::find("จีน")->transcribe, "cmn-Hans-CN"));
    CHECK(!strcmp(livelang::find("ja")->transcribe, "ja-JP"));
    CHECK(!strcmp(livelang::find("ลาว")->transcribe, ""));  // not offered: detected

    // the tool: actions checked, the flags read from true / "true" / 1, the drill's lines given as a list
    ltm::MemoryStore memory;
    ltm::EpisodicLog episodes;
    sched::Scheduler scheduler;
    todo::TaskList tasks;
    struct LessonDevice : DeviceOps {
        LessonArgs last;
        std::string items;
        uint32_t nowEpoch() override { return kNow; }
        bool setLedColor(const char*) override { return true; }
        int setVolume(int v) override { return v; }
        int setBrightness(int v) override { return v; }
        int volume() override { return 50; }
        int brightness() override { return 50; }
        int micGain() override { return 3; }
        void configureDevice(const DeviceChange&, JsonObject) override {}
        void fillStatus(JsonObject) override {}
        bool setExpression(const char*) override { return true; }
        void requestSleep() override {}
        void requestMicMute() override {}
        bool stopRadio() override { return false; }
        const char* playRadio(const char*, JsonObject) override { return nullptr; }
        const char* playMusic(const char*, JsonObject) override { return nullptr; }
        bool applyAssistantChange(const AssistantChange&, JsonObject) override { return true; }
        void describeAssistant(JsonObject) override {}
        const char* languageLesson(const LessonArgs& a, JsonObject r) override {
            last = a;
            items = a.items;
            r["ok"] = true;
            return nullptr;
        }
    } dev;
    AgentTools tools(memory, episodes, scheduler, tasks, dev, kOff);
    CHECK_EQ(tools.findTool("language_lesson"), 2);  // in the toolbox
    JsonDocument a, r;
    a["action"] = "teach";
    CHECK(!tools.execute("language_lesson", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(std::string(r["error"] | "").find("start, show, review") != std::string::npos);
    a.clear();
    a["action"] = "review";
    a["text"] = "食べる";
    a["correct"] = "true";
    r.clear();
    CHECK(tools.execute("language_lesson", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(!strcmp(dev.last.action, "review") && dev.last.correct == 1 && dev.last.save == -1 && dev.last.on == -1);
    a.clear();
    a["action"] = "show";
    a["text"] = "飲む";
    a["save"] = false;
    a["lang"] = "ja";
    r.clear();
    CHECK(tools.execute("language_lesson", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(dev.last.save == 0 && !strcmp(dev.last.lang, "ja") && !*dev.last.reading);
    a.clear();
    a["action"] = "drill";
    JsonArray list = a["items"].to<JsonArray>();
    list.add("食べる | taberu | กิน");
    JsonObject o = list.add<JsonObject>();
    o["text"] = "飲む";
    o["reading"] = "nomu";
    o["meaning"] = "ดื่ม";
    r.clear();
    CHECK(tools.execute("language_lesson", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(dev.items == "食べる | taberu | กิน\n飲む | nomu | ดื่ม");
    CHECK_EQ(lesson::parseItems(dev.items).size(), (size_t)2);
    // 3.1 Flash Live left "action" out (seen on the board): the arguments say which
    a.clear();
    a["text"] = "食べる (taberu)";
    a["correct"] = true;
    r.clear();
    CHECK(tools.execute("language_lesson", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(!strcmp(dev.last.action, "review"));
    a.clear();
    a["items"] = "これ | kore | นี่";
    CHECK(tools.execute("language_lesson", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(!strcmp(dev.last.action, "drill"));
    a.clear();
    a["lang"] = "ko";
    CHECK(tools.execute("language_lesson", a.as<JsonObjectConst>(), r.to<JsonObject>()));
    CHECK(!strcmp(dev.last.action, "start"));
}

TEST(speech_pacer_follows_playback) {
    CHECK_EQ(SpeechPacer::letters("ทองคำ ok"), (uint32_t)7);  // code points, spaces not counted
    SpeechPacer p;
    PsString out;
    const uint32_t bpc = SpeechPacer::kDefaultBytesPerChar;
    // gemini-3.8-live: all the words come at once, at the start of the reply's audio (pos 1000)
    p.beginReply(1000);
    p.add(1000, "ราคาทองคำ");  // 9 characters
    p.add(1000, "ส่วนอากาศ");  // 9 more (incl. the marks)
    p.add(1000, "ข่าว");
    const uint32_t weatherAt = 1000 + 9 * bpc, newsAt = 1000 + (9 + SpeechPacer::letters("ส่วนอากาศ")) * bpc;
    CHECK(p.take(1000, out, 0) && out == "ราคาทองคำ");  // the first words: right away
    CHECK(!p.take(weatherAt - 1, out, 0));               // the weather: once the gold part has been said
    CHECK(p.take(weatherAt, out, 0) && out == "ส่วนอากาศ");
    CHECK(!p.take(newsAt - 1, out, 0) && p.pending() == 1);
    // generationComplete: the reply was slower than guessed (2x): the waiting words move to the measured place
    const uint32_t chars = 9 + SpeechPacer::letters("ส่วนอากาศ") + SpeechPacer::letters("ข่าว");
    p.endReply(1000 + chars * bpc * 2);
    CHECK(!p.take(newsAt, out, 0));
    CHECK(p.take(1000 + (newsAt - 1000) * 2, out, 0) && out == "ข่าว");
    CHECK(p.bytesPerChar() > bpc * 3 / 2);  // learned for the next reply
    // lead: shown a moment before the speaker gets there
    p.beginReply(500000);
    p.add(500000, "abcdefghijklmnopqrstuvwxyz");
    p.add(500000, "next");
    const uint32_t nextAt = 500000 + 26 * p.bytesPerChar();
    CHECK(p.take(500000, out) && !p.take(nextAt - SpeechPacer::kLeadBytes - 1, out));
    CHECK(p.take(nextAt - SpeechPacer::kLeadBytes, out) && out == "next");
    // interrupted: what is left shows now, the next reply starts fresh
    p.add(600000, "x");
    p.add(600000, "rest of it");
    p.flush(610000);
    CHECK(p.take(610000, out, 0) && p.take(610000, out, 0) && out == "rest of it" && !p.pending());
    // the counter wraps (uint32 voice bytes)
    p.clear();
    p.beginReply(0xFFFFFF00u);
    p.add(0xFFFFFF00u, "a");
    p.add(0xFFFFFF00u, "b");  // 1 character later: past the wrap
    CHECK(p.take(0xFFFFFF00u, out, 0) && !p.take(0xFFFFFFF0u, out, 0));
    CHECK(p.take(0xFFFFFF00u + p.bytesPerChar(), out, 0) && out == "b");
    // full: the newest fragment grows instead of losing words
    p.clear();
    for (int i = 0; i < SpeechPacer::kSlots + 3; i++) p.add(0, "x");
    CHECK_EQ(p.pending(), SpeechPacer::kSlots);
    size_t n = 0;
    while (p.take(0xFFFFFFu, out, 0)) n += out.size();
    CHECK_EQ(n, (size_t)(SpeechPacer::kSlots + 3));
}
