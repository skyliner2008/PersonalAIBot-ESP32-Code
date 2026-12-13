/**
 * @file AgentLessons.cpp
 * @brief T214: language lessons - the assistant is the teacher; the board keeps the learner's profile and words,
 *        shows each word / sentence on the screen, and scores a pronunciation drill on Gemini Transcribe Live
 * @see wiki/11-Data-Tools-and-Cards.md (language_lesson) · util/LessonMath.h (schedule, streak, score - host tested)
 *
 * The user (2026-11-17): "ออกแบบฟังก์ชันสอนภาษา เป็นเหมือนโปรแกรมฝึกภาษาต่างๆ สำหรับการเรียนรู้".
 *   - start: the profile <agent dir>/lang/<code>.json (level, streak, days, minutes, the words with their review box
 *     and day, drill results) + the teaching rules for the assistant, given back with the words due today.
 *   - show: a word / sentence on a card (the screen shows Japanese, Chinese, Korean, accented Latin: T213);
 *     save = it goes into the learner's words (at most 300).
 *   - review: the answer to a quiz on a word moves it between the boxes (1, 2, 4, 8, 16 days; wrong = today again).
 *   - drill: the board switches to transcribe-live (as the meeting notes do, AgentLiveModes.cpp) with the language's
 *     code; each sentence is on the card, the transcript is compared with it (characters / words) - two tries, a tap
 *     skips - and the results go back to the assistant to teach the sentences that scored low.
 *   - listen: the assistant's words are not shown (listening practice), back with listen on=false, stop or 15 min.
 */

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>

#include <algorithm>
#include <new>
#include <string>

#include "../ui/CardScreen.h"
#include "../util/LessonMath.h"
#include "../util/LiveLang.h"
#include "../util/ScriptFont.h"
#include "../util/Utf8.h"
#include "AgentInternal.h"
#if __has_include("../ui/MultiFont.h")
#include "../ui/MultiFont.h"  // UI_LANG_FONTS: the screen draws Japanese / Chinese / Korean / accented Latin (T213)
#endif
#ifndef UI_LANG_FONTS
#define UI_LANG_FONTS 0  // (the ESP32-P4's screen: Thai + ASCII only - the cards show the reading instead)
#endif

namespace {
constexpr size_t kMaxWords = 300;           // the learner's words per language
constexpr int kPass = 70;                   // drill: a sentence is done at this score (or after two tries)
constexpr uint32_t kEvalDelayMs = 1500;     // the last final waits this long for more words of the same try
constexpr uint32_t kResultMs = 2800;        // the score stays up this long before the next sentence
constexpr uint32_t kItemIdleMs = 45000;     // nothing said for a sentence this long: skipped
constexpr uint32_t kDrillMaxMs = 9 * 60000; // transcribe-live closes a session at 10 minutes
constexpr uint32_t kHideMaxMs = 15 * 60000; // listening practice: the captions come back by themselves
constexpr size_t kWeakKeep = 12;            // sentences that scored low, kept for the next lesson
}  // namespace

struct LessonState {
    char lang[8] = "";    // the lesson on now ("" = none)
    char loaded[8] = "";  // the language whose profile is in `doc`
    JsonDocument doc{JsonPsramAllocator::instance()};
    uint32_t startedMs = 0;
    uint16_t reviewed = 0, right = 0, added = 0;
    bool hideCaptions = false;
    uint32_t hideSince = 0;
    CardData card;  // built here (PSRAM), copied by the card screen: ~5 KB is too much for the agent task's stack

    // ---- the drill ----
    struct Item {
        PsString text, reading, meaning, heard, missed;
        int best = -1;  // -1 = not said
        uint8_t tries = 0;
    };
    static constexpr int kMax = 8;
    Item items[kMax];
    int count = 0, cur = 0;
    PsString pending, interim;      // this try's final words / the words being said
    PsString lastHeard, lastMissed; // the last try (on the card)
    int lastPct = -1;
    bool retry = false;
    uint32_t evalAt = 0, nextAt = 0, itemAt = 0, cardAt = 0;
    bool cardDirty = false;
};

namespace {

// `src` into a fixed field, cut on a character boundary
void put(char* dst, size_t cap, const char* src) {
    const size_t len = utf8::clampToBoundary(src, strlen(src), cap - 1);
    memcpy(dst, src, len);
    dst[len] = '\0';
}

void textCard(CardData& c, const char* title, const char* subtitle, const char* big, const char* body, bool bright,
              bool live) {
    c.kind = CardData::Text;
    put(c.title, sizeof(c.title), title);
    put(c.subtitle, sizeof(c.subtitle), subtitle);
    put(c.big, sizeof(c.big), big);
    put(c.body, sizeof(c.body), body);
    c.bright = bright;
    c.live = live;
    c.rows = 0;
    c.gauge = -9;
}

#ifdef CARD_LESSON_VIEW
// T215 (S3): the lesson's own card - colour panels, icons, the word large (ui/CardLesson.cpp). Icon ids there:
// 1 flame, 2 book, 3 review, 4 mic, 5 clock, 6 check, 7 star.
CardData::LessonView& lessonCard(CardData& c, CardData::LessonView::View v, const char* title) {
    c.kind = CardData::Lesson;
    put(c.title, sizeof(c.title), title);
    c.subtitle[0] = c.big[0] = c.body[0] = '\0';
    c.bright = c.live = false;
    c.rows = 0;
    c.gauge = -9;
    memset(&c.ls, 0, sizeof(c.ls));
    c.ls.view = v;
    c.ls.box = c.ls.score = -1;
    return c.ls;
}

void tile(CardData& c, int icon, const char* label, const char* value, uint16_t color) {
    if (c.rows >= 4) return;
    CardData::Row& r = c.row[c.rows++];
    put(r.name, sizeof(r.name), label);
    put(r.extra, sizeof(r.extra), value);
    r.value = (float)icon;
    r.color = color;
}

constexpr uint16_t kTileOrange = 0xFC60, kTileBlue = 0x14BF, kTileTeal = 0x0576, kTilePurple = 0x699F,
                   kTileGreen = 0x3DEE, kTileAmber = 0xD460;
#endif

// the words compared as the drill compares them (no punctuation, case, spaces): "食べる。" = "食べる"
std::string wordKey(const char* s) {
    const std::string str(s);
    const lesson::Tokens t = lesson::tokenize(str, lesson::charScript(str));
    std::string k;
    for (const std::string& p : t.t) {
        if (!k.empty() && !t.chars) k += ' ';
        k += p;
    }
    return k;
}

JsonObject findWord(JsonArray words, const char* text) {
    // "食べる (taberu)": the model adds the reading to the word it quizzed - the word is what comes before it
    std::string t(text);
    const size_t paren = std::min(t.find(" ("), std::min(t.find("（"), t.find('(')));
    if (paren != std::string::npos && paren > 0) t.erase(paren);
    text = t.c_str();
    const std::string key = wordKey(text);
    if (key.empty()) return JsonObject();
    for (JsonObject w : words) {
        if (wordKey(w["t"] | "") == key) return w;
        const char* r = w["r"] | "";
        if (*r && !strcasecmp(r, text)) return w;
    }
    return JsonObject();
}

/** The words due by `today` (box first, then the longest waiting): up to `max` into `out`; returns how many are due. */
int dueWords(JsonArray words, uint32_t today, size_t max, JsonArray out, JsonObject skip = JsonObject()) {
    std::vector<std::pair<uint32_t, JsonObject>> due;
    for (JsonObject w : words) {
        if (w == skip) continue;
        const uint32_t d = w["d"] | 0u;
        if (d <= today) due.push_back({((uint32_t)(w["b"] | 0) << 24) | (d & 0xFFFFFF), w});
    }
    std::sort(due.begin(), due.end(), [](const std::pair<uint32_t, JsonObject>& a, const std::pair<uint32_t, JsonObject>& b) {
        return a.first < b.first;
    });
    for (size_t i = 0; i < due.size() && i < max && !out.isNull(); i++) {
        JsonObject w = due[i].second;
        PsString s = w["t"] | "";
        const char* r = w["r"] | "";
        const char* m = w["m"] | "";
        if (*r) (s += " (") += r, s += ")";
        if (*m) (s += " = ") += m;
        out.add(s.c_str());
    }
    return (int)due.size();
}

const char* langTh(const char* code) { return livelang::label(code); }

/** Can this screen draw `s`? (the S3 with the T213 fonts: anything the lessons use; else ASCII + Thai + punctuation) */
bool drawable(const char* s) {
#if UI_LANG_FONTS
    (void)s;
    return true;
#else
    const size_t len = strlen(s);
    size_t i = 0;
    while (i < len) {
        const uint32_t cp = utf8::next(s, len, i);
        if (!(cp < 0x80 || (cp >= 0x0E00 && cp <= 0x0E7F) || (cp >= 0x2010 && cp <= 0x2026))) return false;
    }
    return true;
#endif
}

/** A word for the card: in its own script when the screen draws it, else its reading. */
const char* onScreen(const char* text, const char* reading) {
    return drawable(text) || !*reading ? text : reading;
}

/** How to teach with this tool (start, or the first call of a lesson that was not started). */
PsString lessonRules(const char* th, const char* level) {
    PsString rules;
    rules += "คุณเป็นครูสอนภาษา";
    rules += th;
    rules += " ผู้เรียนเป็นคนไทย ระดับ ";
    rules += *level ? level : "ยังไม่รู้";
    // T224: "speak <lang>, Thai when asked" made an A1 learner's lesson mostly English (seen on the S3)
    rules += "\n1) ";
    if (!*level || level[0] == 'A') {
        rules += "พูดภาษาไทยเป็นหลัก: อธิบาย ชม แก้ ถาม สั่ง เป็นไทยทั้งหมด ใช้ภาษา";
        rules += th;
        rules += "เฉพาะคำ/ประโยคที่กำลังสอนหรือถาม (พูดช้าและชัด) ห้ามพูดภาษา";
        rules += th;
        rules += "ยาวๆ ที่ผู้เรียนยังฟังไม่ออก";
    } else if (level[0] == 'B') {
        rules += "พูดภาษา";
        rules += th;
        rules += "ประโยคสั้นง่าย อธิบายความหมาย/ไวยากรณ์และแก้คำผิดเป็นไทย";
    } else {
        rules += "พูดภาษา";
        rules += th;
        rules += "เป็นหลัก แปล/อธิบายเป็นไทยเมื่อผู้เรียนไม่เข้าใจหรือขอ";
    }
    rules += "\n2) ผู้เรียนพูดผิด: ทวนแบบที่ถูกสั้นๆ 1 ครั้ง ไม่บรรยายยาว แล้วคุยต่อ";
    // T224: show came a turn late (after the learner repeated), so the screen showed the previous word
    rules += "\n3) คำ/ประโยคใหม่: เรียก show ก่อนแล้วค่อยพูดคำนั้น (show เป็นสิ่งแรกในคำตอบที่แนะนำคำนั้น "
             "ไม่ใช่หลังผู้เรียนพูดตาม ไม่งั้นจอโชว์คำเก่า) text=ตัวเขียนจริง reading=คำอ่านอักษรโรมัน "
             "meaning=ความหมายไทย (save=true = เก็บเข้าคลังคำของผู้เรียน) แล้วพูดให้ฟังและให้พูดตาม";
    rules += "\n4) ทบทวนคำใน due: ถามทีละคำ (ทีละ 1 คำเท่านั้น) สลับไทย→";
    rules += th;
    rules += " กับ ";
    rules += th;
    rules += "→ไทย ผู้เรียนตอบแล้วเรียก review text=คำนั้น (ไม่ต้องใส่คำอ่าน) correct=true/false (จอเฉลย)";
    rules += "\n5) ฝึกออกเสียง: drill items=3-8 บรรทัด 'text | reading | meaning' ระดับเดียวกับผู้เรียน "
             "เครื่องฟังและให้คะแนนเอง แล้วส่งผลกลับมาให้คุณสอนต่อ";
    rules += "\n6) ฝึกฟัง: listen on=true (ซ่อนซับ) เล่าเรื่องสั้น ถามความเข้าใจ แล้ว listen on=false";
    rules += "\n7) ยังไม่รู้ระดับ: ถาม 5 ข้อจากง่ายไปยาก (ตัวคำถามเป็นภาษา";
    rules += th;
    rules += " บอกลำดับข้อและชมเป็นไทย) แล้วเรียก progress level=A1-C2";
    rules += "\n8) ผู้เรียนจะพอ: stop แล้วสรุปสั้นๆ ชวนตั้งเตือนทบทวนทุกวัน (set_reminder repeat=daily ai_task)";
    rules += "\nทุกครั้งที่เรียก language_lesson ต้องใส่ action";
    return rules;
}

}  // namespace

LessonState& AgentController::lesson() {
    if (!_lesson) {
        void* p = psramMalloc(sizeof(LessonState));
        _lesson = p ? new (p) LessonState() : new LessonState();
    }
    return *_lesson;
}

bool AgentController::lessonOpen(const char* code) {
    LessonState& L = lesson();
    if (!strcmp(L.loaded, code)) return true;
    L.doc.clear();
    snprintf(L.loaded, sizeof(L.loaded), "%s", code);
    if (_storage->kind() != StorageKind::None) {
        char path[160];
        snprintf(path, sizeof(path), "%s/lang/%s.json", _storage->agentDir(), code);
        if (FILE* f = fopen(path, "r")) {
            fseek(f, 0, SEEK_END);
            const long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (size > 0 && size < 256 * 1024) {
                PsString buf;
                buf.resize((size_t)size);
                buf.resize(fread(&buf[0], 1, (size_t)size, f));
                if (deserializeJson(L.doc, buf.c_str(), buf.size())) {
                    Serial.printf("[Lesson] %s is not valid JSON - a new profile\n", path);
                    L.doc.clear();
                }
            }
            fclose(f);
        }
    }
    if (!L.doc["lang"].is<const char*>()) L.doc["lang"] = code;
    if (!L.doc["words"].is<JsonArray>()) L.doc["words"].to<JsonArray>();
    return true;
}

void AgentController::lessonSave() {
    if (!_lesson || !_lesson->loaded[0] || _storage->kind() == StorageKind::None) return;
    char path[160];
    snprintf(path, sizeof(path), "%s/lang", _storage->agentDir());
    mkdir(path, 0775);
    snprintf(path, sizeof(path), "%s/lang/%s.json", _storage->agentDir(), _lesson->loaded);
    PsString body;
    body.resize(measureJson(_lesson->doc) + 1);
    body.resize(serializeJson(_lesson->doc, &body[0], body.size()));
    FILE* f = fopen(path, "w");
    if (!f) {
        Serial.printf("[Lesson] cannot write %s\n", path);
        return;
    }
    fwrite(body.data(), 1, body.size(), f);
    fclose(f);
}

bool AgentController::lessonHidesCaptions() {
    if (!_lesson || !_lesson->hideCaptions) return false;
    if (sinceMs(millis(), _lesson->hideSince) > kHideMaxMs) {
        _lesson->hideCaptions = false;
        return false;
    }
    return true;
}

void AgentController::lessonCaptionsOn() {
    if (_lesson) _lesson->hideCaptions = false;
}

void AgentController::lessonPrompt(PsString& p) {
    if (!_lesson || !_lesson->lang[0]) return;
    const livelang::Lang* lang = livelang::find(_lesson->lang);
    if (!lang) return;
    p += "\n## บทเรียนภาษา";
    p += lang->th;
    p += " กำลังดำเนินอยู่ (ยังไม่จบ: สอนต่อตามกติกานี้จนผู้เรียนบอกว่าพอ แล้วเรียก language_lesson action stop "
         "— ผู้เรียนถามเรื่องอื่นก็ตอบได้ แล้วกลับมาสอนต่อ)\n";
    p += lessonRules(lang->th, _lesson->doc["level"] | "");
    p += "\n";
}

// T238: for the language screen - the lesson on now (and its minutes), else the language learned last
void AgentController::lessonUiInfo(UiLiveState& st) {
    if (!_lesson) return;  // no lesson since boot: the screen offers its own default
    const LessonState& L = *_lesson;
    snprintf(st.lessonLang, sizeof(st.lessonLang), "%s", L.lang);
    snprintf(st.lastLesson, sizeof(st.lastLesson), "%s", L.lang[0] ? L.lang : L.loaded);
    if (L.lang[0] && L.startedMs) st.lessonMinutes = (uint16_t)((millis() - L.startedMs) / 60000);
}

void AgentController::lessonEndQuietly() {
    if (!_lesson || !_lesson->lang[0]) return;
    LessonState& L = *_lesson;
    const uint32_t mins = L.startedMs ? (millis() - L.startedMs + 30000) / 60000 : 0;
    if (!strcmp(L.loaded, L.lang)) {
        L.doc["minutes"] = (L.doc["minutes"] | 0) + (int)mins;
        lessonSave();
    }
    Serial.printf("[Lesson] %s over (asleep): %u min, %u reviewed\n", L.lang, (unsigned)mins, (unsigned)L.reviewed);
    L.lang[0] = '\0';
    L.startedMs = 0;
    L.hideCaptions = false;
}

// ============================================================ the tool (agent task)

const char* AgentController::languageLesson(const LessonArgs& a, JsonObject r) {
    LessonState& L = lesson();
    const char* act = a.action;

    if (!strcmp(act, "listen")) {  // needs no profile
        const bool on = a.on != 0;
        L.hideCaptions = on;
        L.hideSince = millis();
        r["your_captions"] = on ? "hidden until listen on=false, stop, or 15 minutes" : "shown again";
        if (on) {
            r["note"] = "ฝึกฟัง: เล่าเรื่องสั้นหรือบทสนทนาตามระดับผู้เรียน พูดช้าและชัด แล้วถามความเข้าใจ 2-3 ข้อ "
                        "(ตอบเป็นไทยได้) เฉลยแล้วเรียก listen on=false";
            _face->setSystemText("ฝึกฟัง: ซ่อนข้อความของผู้ช่วย", 4000);
        }
        return nullptr;
    }

    // the language: given, else the lesson on now, else the one learned last (agent/lang/current: kept over a reboot)
    const bool stored = _storage->kind() != StorageKind::None;
    char currentPath[160];
    snprintf(currentPath, sizeof(currentPath), "%s/lang/current", stored ? _storage->agentDir() : "");
    const livelang::Lang* lang = nullptr;
    if (*a.lang) {
        lang = livelang::find(a.lang);
        if (!lang) return "unknown language: give a code such as en, ja, zh, ko, fr, de, es, vi";
        if (!strcmp(lang->code, "th")) return "the learner speaks Thai: lang is the foreign language to learn";
    } else if (L.lang[0]) {
        lang = livelang::find(L.lang);
    } else if (stored) {
        if (FILE* f = fopen(currentPath, "r")) {
            char code[8] = "";
            if (fgets(code, sizeof(code), f)) {
                code[strcspn(code, "\r\n ")] = '\0';
                lang = livelang::find(code);
            }
            fclose(f);
        }
        if (!lang) {  // no "current" yet: the profile written last
            char dir[150];
            snprintf(dir, sizeof(dir), "%s/lang", _storage->agentDir());
            if (DIR* d = opendir(dir)) {
                time_t newest = 0;
                while (dirent* e = readdir(d)) {
                    const char* n = e->d_name;
                    const size_t len = strlen(n);
                    if (len < 6 || len > 10 || strcmp(n + len - 5, ".json")) continue;
                    char p[200], code[8];
                    snprintf(p, sizeof(p), "%s/%s", dir, n);
                    snprintf(code, sizeof(code), "%.*s", (int)(len - 5), n);
                    struct stat st;
                    if (!stat(p, &st) && st.st_mtime >= newest && livelang::find(code)) {
                        newest = st.st_mtime;
                        lang = livelang::find(code);
                    }
                }
                closedir(d);
            }
        }
    }
    if (!lang) return "no lesson yet: call action start with lang (the language to learn)";
    if (!strcmp(act, "stop") && !L.lang[0]) return "no lesson is on";
    lessonOpen(lang->code);
    // show / review / drill without start (a reboot, a new session): the lesson starts quietly - and the rules go
    // with this answer, so the assistant teaches by them all the same
    const bool fresh = strcmp(act, "start") && (!L.lang[0] || strcmp(L.lang, lang->code));
    if (!L.lang[0] || strcmp(L.lang, lang->code)) {
        snprintf(L.lang, sizeof(L.lang), "%s", lang->code);
        wantPromptRefresh();  // T223: the rules go into the system prompt (they outlive the sliding window there)
        L.startedMs = millis();
        L.reviewed = L.right = L.added = 0;
        if (stored) {
            char dir[150];
            snprintf(dir, sizeof(dir), "%s/lang", _storage->agentDir());
            mkdir(dir, 0775);
            if (FILE* f = fopen(currentPath, "w")) {
                fputs(lang->code, f);
                fclose(f);
            }
        }
    }
    scriptfont::setPreferred(scriptfont::cjkForLanguage(lang->code, scriptfont::preferred()));
    JsonDocument& doc = L.doc;
    JsonArray words = doc["words"].as<JsonArray>();
    const uint32_t epoch = nowEpoch();
    const uint32_t today = epoch ? lesson::dayNumber(epoch, TIME_UTC_OFFSET_SEC) : (doc["last"] | 1u);
    const char* th = lang->th;
    char title[72], buf[200];

    if (fresh) {  // no start in this conversation: the rules + the words due come with this answer
        PsString rules = lessonRules(th, doc["level"] | "");
        rules += "\n(บทเรียนเริ่มจากคำสั่งนี้: ทำต่อตามกติกาข้างบน)";
        r["rules"] = rules.c_str();
        r["due_count"] = dueWords(words, today, 5, r["due"].to<JsonArray>());
    }

    if (*a.level) {  // a placement chat's result (with any action)
        char lv[3] = {(char)toupper((unsigned char)a.level[0]), a.level[1], 0};
        if (!strchr("ABC", lv[0]) || !lv[0] || (lv[1] != '1' && lv[1] != '2') || (a.level[2] && a.level[2] != ' ')) {
            return "level must be A1, A2, B1, B2, C1 or C2";
        }
        if (strcmp(doc["level"] | "", lv)) wantPromptRefresh();  // T224: the rules (Thai or not) follow the level
        doc["level"] = lv;
        r["level_saved"] = lv;
    }

    auto addWord = [&](const char* text, const char* reading, const char* meaning) -> JsonObject {
        JsonObject w = findWord(words, text);
        if (w.isNull()) {
            if (words.size() >= kMaxWords) {  // full: the best-known word makes room
                size_t drop = 0;
                int top = -1;
                for (size_t i = 0; i < words.size(); i++) {
                    const int b = words[i]["b"] | 0;
                    if (b > top) top = b, drop = i;
                }
                words.remove(drop);
            }
            w = words.add<JsonObject>();
            w["t"] = text;
            w["b"] = 0;
            w["d"] = today;
            w["a"] = today;
            L.added++;
        }
        if (*reading) w["r"] = reading;
        if (*meaning) w["m"] = meaning;
        return w;
    };

    if (!strcmp(act, "start")) {
        const uint32_t last = doc["last"] | 0u;
        const uint16_t streak = lesson::nextStreak(last, today, doc["streak"] | 0);
        if (last != today) doc["days"] = (doc["days"] | 0) + 1;
        doc["streak"] = streak;
        doc["last"] = today;
        if (!doc["since"].is<uint32_t>() && epoch) doc["since"] = epoch;
        L.startedMs = millis();
        L.reviewed = L.right = L.added = 0;
        L.hideCaptions = false;
        const char* level = doc["level"] | "";
        snprintf(buf, sizeof(buf), "%s (%s)", th, lang->code);
        r["language"] = buf;
        r["level"] = *level ? level : "not placed yet";
        r["streak_days"] = streak;
        r["days_studied"] = doc["days"] | 1;
        r["words_saved"] = words.size();
        const int due = dueWords(words, today, 8, r["due"].to<JsonArray>());
        r["due_count"] = due;
        if (doc["weak"].is<JsonArray>() && doc["weak"].size()) {
            JsonArray wk = r["weak_sentences"].to<JsonArray>();
            for (JsonVariant v : doc["weak"].as<JsonArray>()) {
                if (wk.size() < 5) wk.add(v.as<const char*>());
            }
        }
        if (doc["drills"].is<int>()) r["pronunciation_avg"] = doc["drill_avg"] | 0;
        // the teaching rules: the assistant keeps them for the lesson (the session is resumed after a drill)
        PsString rules = lessonRules(th, level);
        rules += "\nเริ่ม: ทักทายสั้นๆ แล้ว";
        if (!*level) rules += "วัดระดับก่อน (ข้อ 7)";
        else if (due) snprintf(buf, sizeof(buf), "ทบทวนคำที่ถึงกำหนด %d คำก่อน (ข้อ 4)", due), rules += buf;
        else rules += "ถามว่าอยากฝึกเรื่องอะไร (เช่น สั่งอาหาร ถามทาง ทำงาน) หรือเสนอบทเรียนตามระดับ";
        r["rules"] = rules.c_str();
        // 3.1 Flash Live quizzed both words and never called review (seen on the board): the step itself, short
        if (*level && due) {
            r["next_step"] = "ถามคำแรกใน due คำเดียว รอผู้เรียนตอบ แล้วต้องเรียก use_tool language_lesson "
                             "{action: review, text: <คำนั้น>, correct: true/false} ทุกครั้งก่อนถามคำต่อไป "
                             "(ไม่เรียก = เครื่องไม่บันทึก ผู้เรียนจะต้องทบทวนคำเดิมซ้ำ)";
        }
        snprintf(title, sizeof(title), "เรียนภาษา%s", th);
        PsString body;
        snprintf(buf, sizeof(buf), "เรียนต่อเนื่อง %u วัน • คำศัพท์ %u คำ\nต้องทบทวนวันนี้ %d คำ", (unsigned)streak,
                 (unsigned)words.size(), due);
        body += buf;
        if (doc["drills"].is<int>()) {
            snprintf(buf, sizeof(buf), "\nคะแนนออกเสียงเฉลี่ย %d%%", doc["drill_avg"] | 0);
            body += buf;
        }
#ifdef CARD_LESSON_VIEW
        {
            CardData::LessonView& v = lessonCard(L.card, CardData::LessonView::Stats, title);
            put(v.badge, sizeof(v.badge), *level ? level : "ยังไม่วัด");
            snprintf(buf, sizeof(buf), "%u", (unsigned)streak);
            tile(L.card, 1, "วันต่อเนื่อง", buf, kTileOrange);
            snprintf(buf, sizeof(buf), "%u", (unsigned)words.size());
            tile(L.card, 2, "คำศัพท์", buf, kTileBlue);
            snprintf(buf, sizeof(buf), "%d", due);
            tile(L.card, 3, "ต้องทบทวน", buf, kTileTeal);
            if (doc["drills"].is<int>()) snprintf(buf, sizeof(buf), "%d%%", doc["drill_avg"] | 0);
            else snprintf(buf, sizeof(buf), "-");
            tile(L.card, 4, "ออกเสียง", buf, kTilePurple);
            if (!*level) snprintf(buf, sizeof(buf), "เริ่มด้วยการวัดระดับสั้นๆ");
            else if (due) snprintf(buf, sizeof(buf), "วันนี้ทบทวน %d คำก่อน แล้วเรียนต่อ", due);
            else snprintf(buf, sizeof(buf), "ทบทวนครบแล้ว พร้อมเรียนบทใหม่");
            put(v.foot, sizeof(v.foot), buf);
        }
#else
        snprintf(buf, sizeof(buf), *level ? "ระดับ %s" : "ยังไม่วัดระดับ", level);  // (big: 47 bytes = 15 Thai letters)
        textCard(L.card, title, "", buf, body.c_str(), false, false);
#endif
        gCard.replace(L.card, 45000);
        lessonSave();
        Serial.printf("[Lesson] start %s: level %s, streak %u, %u words, %d due\n", lang->code, *level ? level : "-",
                      (unsigned)streak, (unsigned)words.size(), due);
        return nullptr;
    }

    if (!strcmp(act, "show")) {
        if (!*a.text) return "text is required (the word or sentence in its own script)";
        bool saved = false;
        if (a.save == 1) {
            addWord(a.text, a.reading, a.meaning);
            saved = true;
            lessonSave();
        }
        snprintf(title, sizeof(title), saved ? "ภาษา%s • คำใหม่" : "ภาษา%s", th);
        PsString body;
        const char* word = onScreen(a.text, a.reading);  // (the reading on a screen without the script)
        const bool shortText = strlen(word) <= 30;
        if (!shortText) body += word;
        if (*a.reading && word != a.reading) (body += body.empty() ? "" : "\n") += a.reading;
        if (*a.meaning) (body += body.empty() ? "= " : "\n= ") += a.meaning;
#ifdef CARD_LESSON_VIEW
        {
            snprintf(title, sizeof(title), "ภาษา%s", th);
            CardData::LessonView& v = lessonCard(L.card, CardData::LessonView::Word, title);
            put(v.text, sizeof(v.text), word);
            if (*a.reading && word != a.reading) put(v.reading, sizeof(v.reading), a.reading);
            put(v.meaning, sizeof(v.meaning), a.meaning);
            if (saved) {
                put(v.badge, sizeof(v.badge), "คำใหม่ • บันทึกแล้ว");
                const JsonObject w = findWord(words, a.text);
                v.box = w.isNull() ? 0 : (int8_t)(w["b"] | 0);
                snprintf(buf, sizeof(buf), "คำศัพท์ %u คำ", (unsigned)words.size());
                put(v.foot, sizeof(v.foot), buf);
            }
        }
#else
        textCard(L.card, title, "", shortText ? word : "", body.c_str(), !shortText, false);
#endif
        gCard.replace(L.card, 60000);
        r["shown"] = true;
        r["saved"] = saved;
        r["words_saved"] = words.size();
        r["next_step"] = "จอแสดงคำนี้แล้ว: พูดคำนี้ให้ฟัง ให้ผู้เรียนพูดตาม (คำถัดไป: show ก่อนพูดเช่นกัน)";  // T224
        return nullptr;
    }

    if (!strcmp(act, "review")) {
        if (!*a.text) return "text is required (the word quizzed)";
        if (a.correct < 0) return "correct (true / false) is required";
        JsonObject w = findWord(words, a.text);
        if (w.isNull()) {
            if (!*a.reading && !*a.meaning) return "not in the learner's words: show it with save=true first";
            w = addWord(a.text, a.reading, a.meaning);
        }
        const bool ok = a.correct == 1;
        const lesson::Review rv = lesson::review(w["b"] | 0, ok, today);
        w["b"] = rv.box;
        w["d"] = rv.due;
        w[ok ? "ok" : "no"] = (w[ok ? "ok" : "no"] | 0) + 1;
        L.reviewed++;
        L.right += ok;
        r["word"] = w["t"] | "";
        r["box"] = rv.box;
        r["next_review_in_days"] = rv.due - today;
        JsonArray next = r["next_due"].to<JsonArray>();
        const int left = dueWords(words, today, 3, next, w);
        r["due_left"] = left;
        if (!ok) r["note"] = "บอกคำตอบที่ถูก + ตัวช่วยจำสั้นๆ (คำนี้กลับมาอีกครั้งท้ายรอบ)";
        r["next_step"] = left ? "ถามคำแรกใน next_due คำเดียว แล้วเรียก review อีกครั้งเมื่อผู้เรียนตอบ"
                              : "ทบทวนครบแล้ว: ชม แล้วเสนอคำ/ประโยคใหม่ตามระดับ (show save=true) หรือฝึกออกเสียง (drill)";
        // the answer on the screen
        snprintf(title, sizeof(title), "ทบทวนคำศัพท์ • %s", ok ? "ถูกต้อง" : "ยังไม่ถูก");
        PsString body;
        const char* rd = w["r"] | "";
        const char* mn = w["m"] | "";
        if (*rd) body += rd;
        if (*mn) (body += body.empty() ? "= " : "\n= ") += mn;
        snprintf(buf, sizeof(buf), ok ? "\nทบทวนอีกครั้งใน %u วัน" : "\nถามอีกครั้งท้ายรอบ", (unsigned)(rv.due - today));
        body += buf;
#ifdef CARD_LESSON_VIEW
        {
            CardData::LessonView& v = lessonCard(L.card, CardData::LessonView::Word, "ทบทวนคำศัพท์");
            const char* shown = onScreen(w["t"] | "", rd);
            put(v.text, sizeof(v.text), shown);
            if (*rd && shown != rd) put(v.reading, sizeof(v.reading), rd);
            put(v.meaning, sizeof(v.meaning), mn);
            v.verdict = ok ? 1 : -1;
            put(v.badge, sizeof(v.badge), ok ? "ถูกต้อง" : "ยังไม่ถูก");
            v.box = (int8_t)rv.box;
            snprintf(buf, sizeof(buf), ok ? "ทบทวนอีกใน %u วัน" : "ถามอีกครั้งท้ายรอบ", (unsigned)(rv.due - today));
            put(v.foot, sizeof(v.foot), buf);
        }
#else
        textCard(L.card, title, "", onScreen(w["t"] | "", rd), body.c_str(), false, false);
#endif
        gCard.replace(L.card, 30000);
        lessonSave();
        return nullptr;
    }

    if (!strcmp(act, "drill")) {
        if (liveActive() || _livePending != LiveMode::Off) return "a live mode is already on";
        const std::vector<lesson::Item> its = lesson::parseItems(std::string(*a.items ? a.items : a.text), LessonState::kMax);
        if (its.empty()) return "items: 3-8 lines 'text | reading | meaning' in the language learned";
        L.count = (int)its.size();
        for (int i = 0; i < L.count; i++) {
            LessonState::Item& it = L.items[i];
            it.text = its[i].text.c_str();
            it.reading = its[i].reading.c_str();
            it.meaning = its[i].meaning.c_str();
            it.heard.clear();
            it.missed.clear();
            it.best = -1;
            it.tries = 0;
        }
        _livePending = LiveMode::Drill;
        _livePendingUi = false;
        _livePendingAt = millis();
        r["mode"] = "pronunciation drill (Gemini Transcribe Live)";
        r["sentences"] = L.count;
        r["starts"] = "after this reply";
        r["note"] = "บอกผู้ใช้สั้นๆ 1-2 ประโยค: จอจะขึ้นประโยคทีละข้อ ให้อ่านออกเสียงทีละประโยค (ลองได้ 2 ครั้ง) "
                    "แตะจอ = ข้าม ระหว่างนั้นคุณจะไม่ได้ยิน คะแนนจะส่งกลับมาให้คุณสอนต่อ";
        return nullptr;
    }

    if (!strcmp(act, "progress")) {
        const char* level = doc["level"] | "";
        int mastered = 0;
        for (JsonObject w : words) mastered += (w["b"] | 0) >= 4;
        snprintf(buf, sizeof(buf), "%s (%s)", th, lang->code);
        r["language"] = buf;
        r["level"] = *level ? level : "not placed yet";
        r["streak_days"] = doc["streak"] | 0;
        r["days_studied"] = doc["days"] | 0;
        r["minutes_studied"] = (doc["minutes"] | 0) + (L.startedMs ? (int)((millis() - L.startedMs) / 60000) : 0);
        r["words_saved"] = words.size();
        r["words_mastered"] = mastered;
        const int due = dueWords(words, today, 8, r["due"].to<JsonArray>());
        r["due_count"] = due;
        if (doc["drills"].is<int>()) {
            r["drills"] = doc["drills"] | 0;
            r["pronunciation_avg"] = doc["drill_avg"] | 0;
        }
        if (L.reviewed) {
            r["reviewed_now"] = L.reviewed;
            r["right_now"] = L.right;
        }
        snprintf(title, sizeof(title), "ผลการเรียนภาษา%s", th);
        PsString body;
        snprintf(buf, sizeof(buf), "เรียนต่อเนื่อง %d วัน • รวม %d วัน\nคำศัพท์ %u คำ (จำได้แล้ว %d) • ต้องทบทวน %d",
                 doc["streak"] | 0, doc["days"] | 0, (unsigned)words.size(), mastered, due);
        body += buf;
        if (doc["drills"].is<int>()) {
            snprintf(buf, sizeof(buf), "\nฝึกออกเสียง %d ครั้ง • เฉลี่ย %d%%", doc["drills"] | 0, doc["drill_avg"] | 0);
            body += buf;
        }
#ifdef CARD_LESSON_VIEW
        {
            CardData::LessonView& v = lessonCard(L.card, CardData::LessonView::Stats, title);
            put(v.badge, sizeof(v.badge), *level ? level : "ยังไม่วัด");
            snprintf(buf, sizeof(buf), "%d", doc["streak"] | 0);
            tile(L.card, 1, "วันต่อเนื่อง", buf, kTileOrange);
            snprintf(buf, sizeof(buf), "%u", (unsigned)words.size());
            tile(L.card, 2, "คำศัพท์", buf, kTileBlue);
            snprintf(buf, sizeof(buf), "%d", mastered);
            tile(L.card, 7, "จำได้แล้ว", buf, kTileGreen);
            if (doc["drills"].is<int>()) snprintf(buf, sizeof(buf), "%d%%", doc["drill_avg"] | 0);
            else snprintf(buf, sizeof(buf), "-");
            tile(L.card, 4, "ออกเสียง", buf, kTilePurple);
            snprintf(buf, sizeof(buf), "เรียนมาแล้ว %d วัน • ต้องทบทวน %d คำ", doc["days"] | 0, due);
            put(v.foot, sizeof(v.foot), buf);
        }
#else
        snprintf(buf, sizeof(buf), *level ? "ระดับ %s" : "ยังไม่วัดระดับ", level);
        textCard(L.card, title, "", buf, body.c_str(), false, false);
#endif
        gCard.replace(L.card, 45000);
        lessonSave();  // (a level given)
        return nullptr;
    }

    // stop
    const uint32_t mins = L.startedMs ? (millis() - L.startedMs + 30000) / 60000 : 0;
    doc["minutes"] = (doc["minutes"] | 0) + (int)mins;
    r["minutes"] = mins;
    r["reviewed"] = L.reviewed;
    r["right"] = L.right;
    r["new_words"] = L.added;
    r["due_tomorrow"] = dueWords(words, today + 1, 0, JsonArray());
    r["note"] = "สรุปสั้นๆ 1-2 ประโยค: วันนี้เรียนอะไร แล้วชวนตั้งเตือนทบทวนทุกวันถ้ายังไม่มี "
                "(set_reminder repeat=daily ai_task='สอนภาษา... ทบทวนคำศัพท์')";
    snprintf(title, sizeof(title), "จบบทเรียนภาษา%s", th);
#ifdef CARD_LESSON_VIEW
    {
        CardData::LessonView& v = lessonCard(L.card, CardData::LessonView::Stats, title);
        const char* level = doc["level"] | "";
        put(v.badge, sizeof(v.badge), *level ? level : "ยังไม่วัด");
        snprintf(buf, sizeof(buf), "%u", (unsigned)mins);
        tile(L.card, 5, "นาที", buf, kTileAmber);
        snprintf(buf, sizeof(buf), "%u", (unsigned)L.reviewed);
        tile(L.card, 3, "ทบทวน", buf, kTileTeal);
        snprintf(buf, sizeof(buf), "%u", (unsigned)L.right);
        tile(L.card, 6, "ตอบถูก", buf, kTileGreen);
        snprintf(buf, sizeof(buf), "%u", (unsigned)L.added);
        tile(L.card, 2, "คำใหม่", buf, kTileBlue);
        snprintf(buf, sizeof(buf), "พรุ่งนี้ทบทวน %d คำ • เจอกันพรุ่งนี้", (int)(r["due_tomorrow"] | 0));
        put(v.foot, sizeof(v.foot), buf);
    }
#else
    snprintf(buf, sizeof(buf), "%u นาที • ทบทวน %u คำ (ถูก %u) • คำใหม่ %u", (unsigned)mins, (unsigned)L.reviewed,
             (unsigned)L.right, (unsigned)L.added);
    textCard(L.card, title, "", "", buf, true, false);
#endif
    gCard.replace(L.card, 30000);
    L.lang[0] = '\0';
    wantPromptRefresh();  // T223: the lesson's rules leave the system prompt
    L.startedMs = 0;
    L.hideCaptions = false;
    lessonSave();
    Serial.printf("[Lesson] stop %s: %u min, %u reviewed\n", lang->code, (unsigned)mins, (unsigned)L.reviewed);
    return nullptr;
}

// ============================================================ the drill (agent task; a live mode, AgentLiveModes.cpp)

const char* AgentController::drillTranscribeCode() const {
    const livelang::Lang* l = _lesson ? livelang::find(_lesson->lang) : nullptr;
    return l ? l->transcribe : "";
}

void AgentController::drillEnter() {
    LessonState& L = lesson();
    L.cur = 0;
    L.pending.clear();
    L.interim.clear();
    L.lastHeard.clear();
    L.lastMissed.clear();
    L.lastPct = -1;
    L.retry = false;
    L.evalAt = L.nextAt = 0;
    L.itemAt = millis();
    drillCard(true);
    _face->setSystemText("ฝึกออกเสียง: อ่านประโยคบนจอ • แตะจอ = ข้าม", 0);
    Serial.printf("[Live] drill on: %s, %d sentences (%s)\n", L.lang, L.count, drillTranscribeCode());
}

// the card of the sentence now: what to say, what was heard, the score
void AgentController::drillCard(bool listening) {
    LessonState& L = lesson();
    if (L.cur >= L.count) return;
    const LessonState::Item& it = L.items[L.cur];
    char title[72], big[48];
#ifdef CARD_LESSON_VIEW
    {
        snprintf(title, sizeof(title), "ฝึกพูด %d/%d", L.cur + 1, L.count);
        CardData::LessonView& v = lessonCard(L.card, CardData::LessonView::Drill, title);
        L.card.live = true;
        v.step = (uint8_t)L.cur;
        v.steps = (uint8_t)L.count;
        put(v.text, sizeof(v.text), onScreen(it.text.c_str(), it.reading.c_str()));
        if (drawable(it.text.c_str())) put(v.reading, sizeof(v.reading), it.reading.c_str());
        put(v.meaning, sizeof(v.meaning), it.meaning.c_str());
        v.retry = L.retry;
        if (listening) {
            PsString now = L.pending;
            if (!L.interim.empty()) (now += now.empty() ? "" : " ") += L.interim;
            put(v.heard, sizeof(v.heard), now.c_str());
            if (L.retry) put(v.missed, sizeof(v.missed), L.lastMissed.c_str());
        } else {
            v.score = (int8_t)L.lastPct;
            put(v.heard, sizeof(v.heard), L.lastHeard.c_str());
            put(v.missed, sizeof(v.missed), L.lastMissed.c_str());
        }
        gCard.replace(L.card, 15 * 60000);
        L.cardAt = millis();
        L.cardDirty = false;
        return;
    }
#endif
    // (no subtitle: the Thai marks of a subtitle line touch the title bar)
    snprintf(title, sizeof(title), "ฝึกพูด %d/%d • แตะจอ = ข้าม", L.cur + 1, L.count);  // (P4: a longer one was cut)
    // a screen without the script (P4): the reading is the line to say, and the transcripts are not shown
    const bool script = drawable(it.text.c_str());
    PsString body = script || it.reading.empty() ? it.text : it.reading;
    if ((script && !it.reading.empty()) || !it.meaning.empty()) {
        body += "\n";
        if (script) body += it.reading;
        if (!it.meaning.empty()) (body += script && !it.reading.empty() ? " = " : "= ") += it.meaning;
    }
    auto said = [&](const PsString& s) -> PsString { return drawable(s.c_str()) ? s : PsString("(ได้ยินแล้ว)"); };
    if (listening) {
        snprintf(big, sizeof(big), "%s", L.retry ? "ลองอีกครั้ง" : "พูดได้เลย");
        PsString now = L.pending;
        if (!L.interim.empty()) (now += now.empty() ? "" : " ") += L.interim;
        if (!now.empty()) (body += "\n\nได้ยิน: ") += said(now);
        else if (L.retry && !L.lastMissed.empty() && drawable(L.lastMissed.c_str())) (body += "\n\nยังขาด: ") += L.lastMissed;
    } else {
        const char* word = L.lastPct >= 90 ? "ยอดเยี่ยม" : L.lastPct >= kPass ? "ดี" : L.nextAt ? "ไปข้อต่อไป" : "ลองอีกครั้ง";
        snprintf(big, sizeof(big), "%d%% %s", L.lastPct, word);
        (body += "\n\nได้ยิน: ") += L.lastHeard.empty() ? PsString("-") : said(L.lastHeard);
        if (!L.lastMissed.empty() && drawable(L.lastMissed.c_str())) (body += "\nยังขาด: ") += L.lastMissed;
    }
    textCard(L.card, title, "", big, body.c_str(), true, true);
    gCard.replace(L.card, 15 * 60000);
    L.cardAt = millis();
    L.cardDirty = false;
}

void AgentController::drillHeard(const char* text) {
    LessonState& L = lesson();
    if (L.cur >= L.count || L.nextAt || !text || !*text) return;  // the result is up: not this sentence's words
    if (!L.pending.empty()) L.pending += ' ';
    L.pending += text;
    L.interim.clear();
    L.evalAt = millis() + kEvalDelayMs;
    L.cardDirty = true;
}

void AgentController::drillInterim(const char* text) {
    LessonState& L = lesson();
    if (L.cur >= L.count || L.nextAt) return;
    L.interim = text ? text : "";
    if (L.evalAt) L.evalAt = millis() + kEvalDelayMs;  // still talking: the try is not over
    L.cardDirty = true;
}

void AgentController::drillSkip() {
    LessonState& L = lesson();
    if (L.cur >= L.count) return;
    Serial.printf("[Live] drill %d/%d skipped (tap)\n", L.cur + 1, L.count);
    L.evalAt = 0;
    L.nextAt = millis();  // the next tick moves on
}

void AgentController::drillTick(uint32_t now) {
    LessonState& L = lesson();
    if (L.cur >= L.count) return leaveLiveMode("ครบทุกประโยค");
    if (sinceMs(now, _liveSince) > kDrillMaxMs) return leaveLiveMode("ครบ 9 นาที");
    if (L.nextAt) {
        if ((int32_t)(now - L.nextAt) < 0) return;
        L.nextAt = 0;
        L.cur++;
        L.itemAt = now;
        L.pending.clear();
        L.interim.clear();
        L.lastHeard.clear();
        L.lastMissed.clear();
        L.lastPct = -1;
        L.retry = false;
        if (L.cur >= L.count) return leaveLiveMode("ครบทุกประโยค");
        drillCard(true);
        return;
    }
    if (L.evalAt && (int32_t)(now - L.evalAt) >= 0) {
        L.evalAt = 0;
        LessonState::Item& it = L.items[L.cur];
        const lesson::Score s = lesson::score(std::string(it.text.c_str()), std::string(L.pending.c_str()));
        it.tries++;
        L.lastPct = s.pct;
        L.lastHeard = L.pending;
        L.lastMissed = s.missed.c_str();
        if (s.pct > it.best) {
            it.best = s.pct;
            it.heard = L.pending;
            it.missed = s.missed.c_str();
        }
        Serial.printf("[Live] drill %d/%d try %u: %d%% (heard \"%s\", missed \"%s\")\n", L.cur + 1, L.count,
                      (unsigned)it.tries, s.pct, L.pending.c_str(), s.missed.c_str());
        L.pending.clear();
        L.interim.clear();
        L.retry = s.pct < kPass && it.tries < 2;
        if (!L.retry) L.nextAt = now + kResultMs;
        drillCard(false);
        return;
    }
    // a sentence nobody says is skipped
    const uint32_t quiet = std::min(sinceMs(now, L.itemAt), sinceMs(now, _liveHeardAt));
    if (L.pending.empty() && L.interim.empty() && quiet > kItemIdleMs) {
        Serial.printf("[Live] drill %d/%d: nothing said for 45 s - next\n", L.cur + 1, L.count);
        L.nextAt = now;
        return;
    }
    if (L.cardDirty && sinceMs(now, L.cardAt) > 300) drillCard(true);
}

void AgentController::drillLeave(PsString& msg, const char* why, bool failed) {
    LessonState& L = lesson();
    const char* th = langTh(L.lang);
    char title[72], buf[260];
    if (failed) {
        msg = "[ระบบ] เริ่มฝึกออกเสียงไม่สำเร็จ (";
        msg += why;
        msg += ") — บอกผู้ใช้สั้นๆ แล้วสอนต่อแบบปกติ (ให้พูดตามคุณแทน)";
        textCard(L.card, "ฝึกออกเสียง", "", "เริ่มไม่สำเร็จ", why, false, false);
        gCard.replace(L.card, 8000);
        return;
    }
    int done = 0, sum = 0;
    PsString lines, cardLines;
    for (int i = 0; i < L.count; i++) {
        const LessonState::Item& it = L.items[i];
        if (it.best >= 0) done++, sum += it.best;
        snprintf(buf, sizeof(buf), "\n%d) ", i + 1);
        lines += buf;
        lines += it.text;
        if (it.best < 0) {
            lines += " — ข้าม/ไม่ได้ยิน";
        } else {
            snprintf(buf, sizeof(buf), " — %d%%", it.best);
            lines += buf;
            if (it.best < kPass || !it.missed.empty()) {
                (lines += " ได้ยินว่า \"") += it.heard;
                lines += "\"";
                if (!it.missed.empty()) (lines += " ขาด: ") += it.missed;
            }
        }
        if (it.best >= 0) snprintf(buf, sizeof(buf), "%s%d%%  ", i ? "\n" : "", it.best);
        else snprintf(buf, sizeof(buf), "%s-  ", i ? "\n" : "");
        cardLines += buf;
        cardLines += onScreen(it.text.c_str(), it.reading.c_str());
    }
    const int avg = done ? (sum + done / 2) / done : -1;
    msg = "[ผลฝึกออกเสียงจากระบบ] ภาษา";
    msg += th;
    if (done) snprintf(buf, sizeof(buf), " %d ประโยค พูด %d เฉลี่ย %d%% (%s):", L.count, done, avg, why);
    else snprintf(buf, sizeof(buf), " %d ประโยค ไม่ได้ยินเสียงพูดเลย (%s):", L.count, why);
    msg += buf;
    msg += lines;
    msg += done ? "\n→ ชมสั้นๆ บอกคะแนนเฉลี่ย แล้วสอนเฉพาะประโยคที่ต่ำกว่า 70% ทีละคำ: พูดช้าๆ ให้ฟัง ให้ผู้เรียนพูดตาม "
                  "(ฝึกซ้ำด้วย drill ได้) คะแนนนี้วัดจากสิ่งที่เครื่องถอดความได้ ไม่ใช่สำเนียง"
                : "\n→ ถามผู้เรียนสั้นๆ ว่าไมค์มีปัญหาไหม หรือจะลองใหม่";
    // the profile: drills, the average over all drills, the sentences to come back to
    if (done && L.loaded[0]) {
        JsonDocument& doc = L.doc;
        const int n = doc["drills"] | 0;
        doc["drill_avg"] = ((doc["drill_avg"] | 0) * n + avg + (n + 1) / 2) / (n + 1);
        doc["drills"] = n + 1;
        JsonArray weak = doc["weak"].is<JsonArray>() ? doc["weak"].as<JsonArray>() : doc["weak"].to<JsonArray>();
        for (int i = 0; i < L.count; i++) {
            const LessonState::Item& it = L.items[i];
            for (size_t k = 0; k < weak.size(); k++) {  // said well now: no longer weak; said badly: to the end
                if (!strcmp(weak[k] | "", it.text.c_str())) {
                    weak.remove(k);
                    break;
                }
            }
            if (it.best >= 0 && it.best < kPass) weak.add(it.text.c_str());
        }
        while (weak.size() > kWeakKeep) weak.remove(0);
        lessonSave();
    }
    snprintf(title, sizeof(title), "ผลฝึกออกเสียง • %s", th);
#ifdef CARD_LESSON_VIEW
    {
        CardData::LessonView& v = lessonCard(L.card, CardData::LessonView::Result, title);
        v.score = (int8_t)(done ? avg : -1);
        snprintf(buf, sizeof(buf), "พูด %d จาก %d ประโยค", done, L.count);
        put(v.foot, sizeof(v.foot), buf);
        for (int i = 0; i < L.count && L.card.rows < CardData::kMaxRows; i++) {
            CardData::Row& row = L.card.row[L.card.rows++];
            put(row.name, sizeof(row.name), onScreen(L.items[i].text.c_str(), L.items[i].reading.c_str()));
            row.value = (float)L.items[i].best;
            row.color = 0;
        }
        gCard.replace(L.card, 60000);
        L.count = 0;
        return;
    }
#endif
    char big[48];
    if (done) snprintf(big, sizeof(big), "เฉลี่ย %d%%", avg);
    else snprintf(big, sizeof(big), "ไม่ได้ยินเสียง");
    textCard(L.card, title, "", big, cardLines.c_str(), true, false);
    gCard.replace(L.card, 60000);
    L.count = 0;
}
