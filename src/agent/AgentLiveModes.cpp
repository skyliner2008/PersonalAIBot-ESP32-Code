/**
 * @file AgentLiveModes.cpp
 * @brief T212: Gemini 3.5 Live Translate (interpreter) and Transcribe Live (meeting notes) on the board - a session of
 *        that model in place of the assistant's, started by a tool once its reply is over, back to the assistant
 *        (the same conversation: its resumption handle is kept) when the user says so, taps, or stops talking
 * @see wiki/11-Data-Tools-and-Cards.md · util/LiveLang.h (languages, stop phrases - host tested)
 *
 * The user (2026-11-16): tools that use the models "Gemini 3.5 Transcribe Live" and "Gemini 3.5 Live Translate".
 * Neither model takes tools (translate: audio in -> translated audio out + both transcripts; transcribe: audio in ->
 * text only, interim + final), so they cannot be tools inside the assistant's session: the board switches sessions.
 *   - live_translate: mic -> the translate model -> speaker; captions of both sides. A tap swaps the direction,
 *     "หยุดแปล" (heard in the input transcript) or 3 minutes of silence ends it.
 *   - meeting_notes start: mic -> the transcribe model (SMART: no fillers, punctuation); the finals go to
 *     <agent dir>/meetings/YYYYMMDD-HHMM.txt, the running words to the screen. "จบการประชุม", a tap or 15 minutes of
 *     silence ends it; a session is renewed every 8 minutes (the model allows 10). list / read give the text back to
 *     the assistant to summarise.
 *   - T241: SMART's final is the paragraph so far each time (cleaned, sometimes re-worded): it replaces the paragraph
 *     open, rewritten in place in the file (util/LiveText.h tells it from a new one) - the notes had every sentence
 *     several times over. The file: a header line, then "\n[HH:MM] paragraph\n" each (a blank line between them).
 *     delete (the assistant, or the list on the language screen) removes saved ones; the screen shows them as text.
 *   - T241: the interpreter's captions get a space where two English words meet and a new line where a sentence
 *     ended (its punctuation, or the speaker talking again after a pause) - Thai ran on as one line.
 */

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

#include "../util/LiveLang.h"
#include "../util/LiveText.h"
#include "../util/ScriptFont.h"
#include "../util/Utf8.h"
#include "AgentInternal.h"

namespace {

// T269: gemini-4-live-translate with instant voice replication (no speechConfig) + audioStreamEnd
// replayed earlier utterances ("How are you today?") and drifted male/female. Locking the output voice
// via speechConfig.voiceConfig.prebuiltVoiceConfig.voiceName disables voice replication (0/8 repeats,
// steady voice matching _cfg.voice) and keeps continuous streaming without audioStreamEnd.
constexpr const char* kTranslateModelPrimary = "models/gemini-4-live-translate";
constexpr const char* kTranslateModelFallback = "models/gemini-3.5-live-translate-preview";
constexpr const char* kTranscribeModel = "models/gemini-3.5-transcribe-live";
constexpr uint32_t kTranslateIdleMs = 3 * 60000;  // nothing heard this long: back to the assistant
constexpr uint32_t kMeetingIdleMs = 15 * 60000;
constexpr uint32_t kMeetingMaxMs = 3 * 3600000u;
constexpr uint32_t kRotateMs = 8 * 60000;         // transcribe-live: up to 10 minutes per session
constexpr size_t kReadPart = 12000;               // meeting_notes read: bytes per part (~4,000 Thai characters)
constexpr size_t kMeetKeep = 48 * 1024;           // the meeting in memory (all of it when there is no storage)
constexpr size_t kHeardKeep = 240;                // the last words, for the stop phrases

// the last `keep` bytes of s, cut on a character boundary
void keepTail(PsString& s, size_t keep) {
    if (s.size() <= keep) return;
    const size_t from = utf8::alignForward(s.c_str(), s.size(), s.size() - keep);
    s.erase(0, from);
}

size_t countChars(const char* s) {
    size_t n = 0;
    for (; *s; s++) n += !utf8::isContinuation((uint8_t)*s);
    return n;
}

// the header line only ("บันทึกประชุม 16/11/2026 21:00" = 55 bytes); a paragraph adds 11 or more
constexpr long kEmptyMeetingBytes = 58;
constexpr uint32_t kResumeLagMs = 600;  // T241: a piece this soon after the speaker talks again is the last sentence's

// meetings, newest first (the names are YYYYMMDD-HHMM.txt); one with nothing written is removed (not `keep`: the
// one being written)
void listMeetings(const char* dir, std::vector<String>& out, const char* keep = "") {
    DIR* d = opendir(dir);
    if (!d) return;
    std::vector<String> empty;
    while (dirent* e = readdir(d)) {
        const String n = e->d_name;
        if (!n.endsWith(".txt")) continue;
        struct stat st;
        const String p = String(dir) + "/" + n;
        if (!stat(p.c_str(), &st) && st.st_size < kEmptyMeetingBytes && n != keep) empty.push_back(p);
        else out.push_back(n);
    }
    closedir(d);
    for (const String& p : empty) remove(p.c_str());
    std::sort(out.begin(), out.end(), [](const String& a, const String& b) { return a > b; });
}

}  // namespace

// ============================================================ T241: the saved meetings on the language screen

size_t AgentController::uiMeetings(std::vector<UiMeeting>& out) {  // UI task (reads the card)
    out.clear();
    if (_storage->kind() == StorageKind::None) return 0;
    char dir[128], active[40];
    snprintf(dir, sizeof(dir), "%s/meetings", _storage->agentDir());
    portENTER_CRITICAL(&_uiLiveLock);
    memcpy(active, _meetFile, sizeof(active));
    portEXIT_CRITICAL(&_uiLiveLock);
    std::vector<String> files;
    listMeetings(dir, files, active);
    out.reserve(files.size());
    for (const String& n : files) {
        out.emplace_back();
        UiMeeting& m = out.back();
        snprintf(m.name, sizeof(m.name), "%s", n.c_str());
        livetext::whenOf(m.name, m.when, sizeof(m.when));
        struct stat st;
        const String p = String(dir) + "/" + n;
        if (!stat(p.c_str(), &st)) m.bytes = (uint32_t)st.st_size;
        m.recording = !strcmp(m.name, active);
    }
    return out.size();
}

long AgentController::uiMeetingText(const char* name, std::string& out, size_t maxBytes) {  // UI task
    out.clear();
    if (_storage->kind() == StorageKind::None || !livetext::safeName(name)) return -1;
    char path[192];
    snprintf(path, sizeof(path), "%s/meetings/%s", _storage->agentDir(), name);
    FILE* f = fopen(path, "r");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    const size_t want = size > 0 ? ((size_t)size < maxBytes ? (size_t)size : maxBytes) : 0;
    out.resize(want);  // (PSRAM: more than 4 KB)
    const size_t got = want ? fread(&out[0], 1, want, f) : 0;
    fclose(f);
    out.resize(utf8::completeLength(out.data(), got));
    return size;
}

const char* AgentController::uiDeleteMeeting(const char* name) {  // UI task
    if (_storage->kind() == StorageKind::None) return "ไม่มีที่เก็บไฟล์";
    if (!livetext::safeName(name)) return "ชื่อไฟล์ไม่ถูกต้อง";
    portENTER_CRITICAL(&_uiLiveLock);
    const bool active = !strcmp(name, _meetFile);
    portEXIT_CRITICAL(&_uiLiveLock);
    if (active) return "กำลังจดอยู่ หยุดจดก่อน";
    char path[192];
    snprintf(path, sizeof(path), "%s/meetings/%s", _storage->agentDir(), name);
    if (remove(path) != 0) return "ลบไม่สำเร็จ";
    Serial.printf("[Live] meeting notes deleted on the screen: %s\n", name);
    return nullptr;
}

// ============================================================ the tools (agent task)

const char* AgentController::startTranslate(const char* target, const char* from, JsonObject r) {
    const livelang::Lang* t = livelang::find(target);
    if (!t) return "unknown language: give a code such as en, ja, zh, ko, fr, de, vi";
    const livelang::Lang* f = livelang::find(from && *from ? from : "th");
    if (!f) f = livelang::find("th");
    if (!strcmp(t->code, f->code)) return "target and from are the same language";
    if (liveActive()) return "a live mode is already on";
    snprintf(_liveTarget, sizeof(_liveTarget), "%s", t->code);
    snprintf(_liveFrom, sizeof(_liveFrom), "%s", f->code);
    _livePending = LiveMode::Translate;
    _livePendingUi = false;
    _livePendingAt = millis();
    r["mode"] = "โหมดแปลภาษา (Gemini 4 Live Translate)";  // T258/T266/T269: not "interpreter" (it said that as "ลาม")
    r["model"] = "gemini-4-live-translate";
    r["speaks"] = t->th;
    r["from"] = f->th;
    r["starts"] = "after this reply";
    char note[520];
    snprintf(note, sizeof(note),
             "บอกผู้ใช้สั้นๆ 1-2 ประโยค: ตั้งแต่ประโยคถัดไปจะแปลภาษา%sเป็นภาษา%s พูดจบแล้วเครื่องจะพูดคำแปลต่อ %s "
             "ระหว่างนั้นคุณจะไม่ได้ยินอะไร",
             f->th, t->th,
             // T247: a board without touch swaps / stops with its BOOT key (T259: the Zhengchen camera holds it to stop)
#if defined(BOARD_ZHENGCHEN)
             "กดปุ่ม BOOT 1 ครั้ง = สลับทิศ (แปลกลับ) กดค้าง หรือพูดว่า \"หยุดแปล\" = กลับมาคุยกับคุณ");
#else
             _noTouch ? "กดปุ่ม BOOT 1 ครั้ง = สลับทิศ (แปลกลับ) กด 2 ครั้งติดกัน หรือพูดว่า \"หยุดแปล\" = กลับมาคุยกับคุณ"
                      : "แตะจอ = สลับทิศ (แปลกลับ) พูดว่า \"หยุดแปล\" หรือเรียกชื่อคุณ = กลับมาคุยกับคุณ");
#endif
    r["note"] = note;
    return nullptr;
}

const char* AgentController::meetingNotes(const char* action, int id, int part, const char* words, JsonObject r) {
    const bool stored = _storage->kind() != StorageKind::None;
    char dir[128];
    snprintf(dir, sizeof(dir), "%s/meetings", stored ? _storage->agentDir() : "");
    if (!strcmp(action, "start")) {
        if (liveActive()) return "a live mode is already on";
        _meetWords = words ? words : "";
        _livePending = LiveMode::Meeting;
        _livePendingUi = false;
        _livePendingAt = millis();
        r["mode"] = "meeting notes (Gemini Transcribe Live)";
        r["starts"] = "after this reply";
        r["saved_to"] = stored ? "the device's storage" : "memory only until it is switched off (no SD card / flash)";
        r["note"] = "บอกผู้ใช้สั้นๆ 1-2 ประโยค: เริ่มจดตั้งแต่ประโยคถัดไป ข้อความขึ้นบนจอ พูดว่า \"จบการประชุม\" หรือแตะจอ "
                    "= หยุดจด แล้วให้คุณสรุปได้ ระหว่างนั้นคุณจะไม่ได้ยินอะไร";
        return nullptr;
    }
    std::vector<String> files;
    if (stored) listMeetings(dir, files, _meetFile);
    const bool memOnly = files.empty() && !_meetText.empty();  // no storage: this boot's meeting only
    if (!strcmp(action, "delete")) {  // T241
        if (memOnly) {
            if (id != 1 && id != -1) return "no meeting with that id";
            _meetText.clear();
            _meetChars = _meetDoneChars = 0;
            r["deleted"] = 1;
            r["note"] = "ลบแล้ว บอกผู้ใช้สั้นๆ";
            return nullptr;
        }
        if (files.empty() && _meetDeleted.empty()) return "no saved meeting yet";
        // the numbers the list gave stay this turn: the files deleted in the last 20 s keep their place (the assistant
        // sent "delete id 1" and "delete id 2" together - the second would have hit the one that was 3)
        if (sinceMs(millis(), _meetDeletedAt) > 20000) _meetDeleted.clear();
        std::vector<String> ids = files;
        for (const String& g : _meetDeleted) {
            if (std::find(ids.begin(), ids.end(), g) == ids.end()) ids.push_back(g);
        }
        std::sort(ids.begin(), ids.end(), [](const String& a, const String& b) { return a > b; });
        if (id != -1 && (id < 1 || (size_t)id > ids.size())) return "no meeting with that id (list again)";
        JsonArray gone = r["deleted"].to<JsonArray>();
        int failed = 0;
        for (size_t i = 0; i < ids.size(); i++) {
            if (id != -1 && (int)i + 1 != id) continue;
            const String& n = ids[i];
            char when[32];
            livetext::whenOf(n.c_str(), when, sizeof(when));
            if (std::find(_meetDeleted.begin(), _meetDeleted.end(), n) != _meetDeleted.end()) {
                gone.add(when);  // (deleted a moment ago)
                continue;
            }
            const String p = String(dir) + "/" + n;
            if (remove(p.c_str()) != 0) {
                failed++;
                continue;
            }
            _meetDeleted.push_back(n);
            gone.add(when);
            Serial.printf("[Live] meeting notes deleted by the assistant: %s\n", n.c_str());
        }
        _meetDeletedAt = millis();
        if (!gone.size()) return "could not delete it";
        size_t left = 0;
        for (const String& n : files) left += std::find(_meetDeleted.begin(), _meetDeleted.end(), n) == _meetDeleted.end();
        r["left"] = (int)left;
        if (failed) r["failed"] = failed;
        r["note"] = "ลบแล้ว (กู้คืนไม่ได้) บอกผู้ใช้สั้นๆ";
        return nullptr;
    }
    if (!strcmp(action, "list")) {
        JsonArray arr = r["meetings"].to<JsonArray>();
        for (size_t i = 0; i < files.size() && i < 10; i++) {
            JsonObject o = arr.add<JsonObject>();
            o["id"] = (int)i + 1;
            const String& n = files[i];  // YYYYMMDD-HHMM.txt
            char when[32];
            livetext::whenOf(n.c_str(), when, sizeof(when));
            o["when"] = when;
            struct stat st;
            const String p = String(dir) + "/" + n;
            if (!stat(p.c_str(), &st)) o["kb"] = (int)((st.st_size + 1023) / 1024);
        }
        if (memOnly) {
            JsonObject o = arr.add<JsonObject>();
            o["id"] = 1;
            o["when"] = "this session (not saved: no storage)";
        }
        r["count"] = (int)arr.size();
        if (!arr.size()) r["note"] = "ยังไม่มีบันทึกประชุม (เริ่มได้ด้วย action start)";
        return nullptr;
    }
    // read
    PsString text;
    String name;
    if (memOnly) {
        if (id != 1) return "no meeting with that id";
        text = _meetText;
        name = "memory";
    } else {
        if (id < 1 || (size_t)id > files.size()) return files.empty() ? "no saved meeting yet" : "no meeting with that id";
        name = files[id - 1];
        const String p = String(dir) + "/" + name;
        FILE* f = fopen(p.c_str(), "r");
        if (!f) return "cannot open the meeting file";
        fseek(f, 0, SEEK_END);
        const long size = ftell(f);
        const size_t parts = size > 0 ? (size_t)((size + kReadPart - 1) / kReadPart) : 1;
        if (part < 1) part = 1;
        if ((size_t)part > parts) part = (int)parts;
        const long from = (long)(part - 1) * (long)kReadPart;
        fseek(f, from, SEEK_SET);
        text.resize(kReadPart + 4);
        const size_t got = fread(&text[0], 1, kReadPart + 4, f);  // a little past: the cut is moved to a boundary
        fclose(f);
        text.resize(got);
        const size_t start = from ? utf8::alignForward(text.c_str(), text.size(), 0) : 0;
        size_t len = text.size() - start;
        if ((size_t)part < parts) len = utf8::clampToBoundary(text.c_str() + start, len, kReadPart - start);
        text = PsString(text.c_str() + start, len);
        r["part"] = part;
        r["parts"] = (int)parts;
        if ((size_t)part < parts) {
            char more[120];
            snprintf(more, sizeof(more), "ยังมีต่อ: เรียก read part %d ก่อนสรุป", part + 1);
            r["more"] = more;
        }
    }
    r["id"] = id;
    r["file"] = name;
    r["text"] = text.c_str();
    r["note"] = "สรุปให้ผู้ใช้ฟังเป็นภาษาพูด: หัวข้อที่คุย ข้อสรุป/การตัดสินใจ และสิ่งที่ต้องทำต่อ (ใคร เมื่อไร ถ้ามี) "
                "ถ้ายาวให้เล่าเฉพาะประเด็นสำคัญ ไม่ต้องอ่านทั้งหมด";
    return nullptr;
}

// ============================================================ T238: the language screen (ui/LangScreen.cpp)

void AgentController::uiLiveState(UiLiveState& out) {  // UI task
    portENTER_CRITICAL(&_uiLiveLock);
    out = _uiLive;
    portEXIT_CRITICAL(&_uiLiveLock);
}

void AgentController::uiLiveCommand(const UiLiveCmd& c) {  // UI task: done by the agent task
    portENTER_CRITICAL(&_uiLiveLock);
    _uiCmd = c;
    portEXIT_CRITICAL(&_uiLiveLock);
    post(CMD_UI_LIVE);
}

void AgentController::doUiLiveCommand() {
    UiLiveCmd c;
    portENTER_CRITICAL(&_uiLiveLock);
    c = _uiCmd;
    portEXIT_CRITICAL(&_uiLiveLock);
    JsonDocument doc(JsonPsramAllocator::instance());
    JsonObject r = doc.to<JsonObject>();
    const char* why = nullptr;
    switch (c.op) {
        case UiLiveCmd::StartInterpreter:
        case UiLiveCmd::StartMeeting:
            if (_sleeping) wake(false);
            if (_holdUntil || _fatalError) retryNow();
            why = c.op == UiLiveCmd::StartMeeting ? meetingNotes("start", 1, 1, "", r) : startTranslate(c.target, c.from, r);
            if (!why) {  // no reply to wait for: as soon as the assistant is quiet
                _livePendingAt = millis() - 1500;
                _livePendingUi = true;
            }
            break;
        case UiLiveCmd::Swap:
            if (liveActive()) post(CMD_TAP);  // the interpreter swaps, the drill skips (a tap on the face)
            break;
        case UiLiveCmd::Stop:
            if (_livePending != LiveMode::Off && !liveActive()) {
                _livePending = LiveMode::Off;
                _face->setSystemText("", 1);
            }
            liveStop("แตะปุ่มหยุด");
            break;
    }
    Serial.printf("[Live] screen: %s%s%s\n",
                  c.op == UiLiveCmd::StartInterpreter ? "start interpreter"
                  : c.op == UiLiveCmd::StartMeeting   ? "start meeting notes"
                  : c.op == UiLiveCmd::Swap           ? "swap"
                                                      : "stop",
                  why ? " - " : "", why ? why : "");
    if (why) _face->setHint(why, 2500);
    publishLiveState();
}

// the end of `s` (at most cap - 1 bytes, cut on a character boundary) into out
static void copyTail(const PsString& s, char* out, size_t cap) {
    size_t from = s.size() > cap - 1 ? utf8::alignForward(s.c_str(), s.size(), s.size() - (cap - 1)) : 0;
    snprintf(out, cap, "%s", s.c_str() + from);
}

void AgentController::publishLiveState() {  // agent task, with the status (250 ms)
    UiLiveState st;
    const LiveMode m = liveActive() ? _liveMode : _livePending;
    st.mode = m == LiveMode::Translate ? UiLiveState::Interpreter
              : m == LiveMode::Meeting ? UiLiveState::Meeting
              : m == LiveMode::Drill   ? UiLiveState::Drill
                                       : UiLiveState::None;
    st.pending = !liveActive() && _livePending != LiveMode::Off;
    snprintf(st.from, sizeof(st.from), "%s", _liveFrom);
    snprintf(st.target, sizeof(st.target), "%s", _liveTarget);
    if (liveActive()) {
        const uint32_t now = millis();
        st.seconds = sinceMs(now, _liveSince) / 1000;
        if (!_gemini.isReady()) st.voice = UiLiveState::Connecting;
        else if (_audio->msSinceLoud() < 400) st.voice = UiLiveState::Speaking;  // (the stream plays silence too)
        else if (_audio->playbackHeld() && _audio->playbackBuffered() > 48 * _audio->livePrebufferMs())
            st.voice = UiLiveState::Waiting;  // the user talks, a translation waits
        else if (_liveVoiceAt && sinceMs(now, _liveVoiceAt) < 700) st.voice = UiLiveState::UserTalking;
        else st.voice = UiLiveState::Listening;
        if (_liveMode == LiveMode::Meeting) {
            st.chars = _meetChars;
            PsString cap;
            meetingCaption(cap, sizeof(st.heard) - 1);  // T241: a line per paragraph (was run on with ' ')
            copyTail(cap, st.heard, sizeof(st.heard));
        } else {
            copyTail(_liveHeard, st.heard, sizeof(st.heard));
            copyTail(_liveSaid, st.said, sizeof(st.said));
        }
    }
    lessonUiInfo(st);
    portENTER_CRITICAL(&_uiLiveLock);
    _uiLive = st;
    portEXIT_CRITICAL(&_uiLiveLock);
}

// ============================================================ switching (agent task, from the loop)

void AgentController::handleLiveModes(uint32_t now) {
    if (_livePending != LiveMode::Off) {
        const uint32_t waited = sinceMs(now, _livePendingAt);
        const bool replyOver = !_audio->isPlaying() && sinceMs(now, _lastAgentAudio) > 800 && !_webPending;
        // the reply about the switch first (it comes after the tool result; a console call has none)
        if (_sleeping) {
            _livePending = LiveMode::Off;
        // T238: a tap on the screen waits for no answer - not even one to the user's last words (it waited 14 s for
        // the assistant to answer a noise it never answered)
        } else if (waited > 1500 && replyOver &&
                   (_livePendingUi || ((!_awaitToolAnswer || waited > 12000) && (!_awaitingReply || waited > 15000)))) {
            enterLiveMode();
        }
    }
    if (!liveActive()) return;
    noteActivity();  // no sleep / clock face while a mode is on
    if (_liveStopPending) {
        leaveLiveMode(_liveStopWhy, _liveStopFailed);
        return;
    }
    if (_liveMode == LiveMode::Drill) {  // T214: the lesson's pronunciation drill (AgentLessons.cpp)
        drillTick(now);
    } else if (_liveMode == LiveMode::Translate && sinceMs(now, _liveHeardAt) > kTranslateIdleMs) {
        leaveLiveMode("ไม่ได้ยินเสียงพูด 3 นาที");
    } else if (_liveMode == LiveMode::Translate && _liveRestartAt && deadline::reached(now, _liveRestartAt)) {
        _liveRestartAt = 0;  // T257: the swaps have stopped - one new session for the direction now shown
        _liveSwapLink = _gemini.connections();  // its setupComplete comes on a link connected after this
        Serial.printf("[Live] new session for %s -> %s\n", _liveFrom, _liveTarget);
        _gemini.restart();
    } else if (_liveMode == LiveMode::Translate) {
        // T238: the voice's way out, once a second while there is something in it (the user: the translation came
        // a sentence late) - buffered ms, playing / held / end flag, the last chunk in, the user's voice
        // ...and the uplink every 2 s (the board's own recording sent from the PC was translated at once: what the
        // board sends reached the model seconds late)
        static uint32_t upAt = 0, upBytes = 0, upDropped = 0, downBytes = 0;
        if (sinceMs(now, upAt) >= 2000) {
            const uint32_t tx = _gemini.txBytes(), dr = _gemini.droppedMessages(), rx = _gemini.audioBytesReceived();
            if (upAt) {
                const uint32_t ms = sinceMs(now, upAt);
                Serial.printf("[Live] link: up %lu B/s%s, send queue space %u, dropped %lu | down audio %lu B/s "
                              "(real time = 48000) | slowest write %lu ms, read %lu ms | own-voice chunks kept back "
                              "that timing alone let through: %lu\n",
                              (unsigned long)((tx - upBytes) * 1000 / ms), _liveHalfRate ? " (8 kHz)" : "",
                              (unsigned)_gemini.outboxSpace(), (unsigned long)(dr - upDropped),
                              (unsigned long)((rx - downBytes) * 1000 / ms), (unsigned long)_gemini.takeSlowWriteMs(),
                              (unsigned long)_gemini.takeSlowReadMs(), (unsigned long)_ownLeaks);
            }
            upAt = now;
            upBytes = tx;
            upDropped = dr;
            downBytes = rx;
        }
        static uint32_t lastLog = 0;
        const size_t buf = _audio->playbackBuffered();
        if ((_audio->msSinceLoud() < 1500 || _audio->playbackHeld()) && sinceMs(now, lastLog) >= 1000) {
            lastLog = now;
            Serial.printf("[Live] voice: %u ms buffered (plays at %u), %s%s%s, last in %lu ms ago, loud %lu ms ago, "
                          "user voice %lu ms ago\n",
                          (unsigned)(buf / 48), (unsigned)_audio->livePrebufferMs(),
                          _audio->isSounding() ? "playing" : "waiting",
                          _audio->playbackHeld() ? ", held" : "", _audio->flushPending() ? ", end" : "",
                          (unsigned long)_audio->msSinceVoiceWrite(), (unsigned long)_audio->msSinceLoud(),
                          (unsigned long)(_liveVoiceAt ? sinceMs(now, _liveVoiceAt) : 0));
            if (_overMaxEcho > 0.0f) {  // what the talk-over check saw while it spoke (tuning AEC_WAKE_ECHO_RATIO)
                Serial.printf("[Live] talk-over check: residual / echo max %.2f (residual %.4f, echo %.4f), %u talk-overs\n",
                              _overMaxRatio, _overMaxLevel, _overMaxEcho, (unsigned)_talkOvers);
                _overMaxRatio = _overMaxLevel = _overMaxEcho = 0.0f;
            }
        }
    } else if (_liveMode == LiveMode::Meeting) {
        if (sinceMs(now, _liveHeardAt) > kMeetingIdleMs) leaveLiveMode("ไม่ได้ยินเสียงพูด 15 นาที");
        else if (sinceMs(now, _liveSince) > kMeetingMaxMs) leaveLiveMode("ครบ 3 ชั่วโมง");
        else if (_gemini.isReady() && sinceMs(now, _liveSessionAt) > kRotateMs) {
            // transcribe-live closes a session at 10 minutes: a new one in a pause (what is still interim is kept)
            if (sinceMs(now, _liveVoiceAt) > 1200 || sinceMs(now, _liveSessionAt) > kRotateMs + 60000) {
                meetingFlush();  // (the new session's text starts afresh: a new paragraph)
                Serial.println("[Live] meeting: a new transcribe session (10-minute limit)");
                _liveSessionAt = now;
                _gemini.restart();
            }
        }
    }
}

void AgentController::enterLiveMode() {
    const LiveMode m = _livePending;
    _livePending = LiveMode::Off;
    if (gRadio.active()) stopRadio();
    flushUserTurn();
    flushAgentTurn(false);
    _awaitingReply = false;
    _awaitToolAnswer = false;
    _nudgeAt = 0;
    _followUp.cancel();
    _liveMode = m;
    _liveSince = _liveHeardAt = _liveSessionAt = millis();
    _liveFails = 0;
    _liveTranslateTried = false;
    _liveTranslateFallback = false;
    _liveStopPending = false;
    _liveStopFailed = false;
    _liveHeard.clear();
    _liveSaid.clear();
    _liveHalfRate = _liveLinkSlow;  // T238: 16 kHz until the uplink falls behind (then 8 kHz for this boot)
    _liveSlowSince = 0;
    _liveVoiceAt = 0;
    _liveStreamEnded = true;
    _liveVoiced = 0;
    _overVotes = _overPreN = _overPreHead = 0;
    _overMaxRatio = _overMaxLevel = _overMaxEcho = 0.0f;
    _talkOvers = 0;
    _ownTail = 0;
    _ownLeaks = 0;
    _liveResumeAt = _liveSaidAt = 0;  // T241
    _liveDrop = false;  // T257
    _liveRestartAt = 0;
    _audio->setLivePlayback(m == LiveMode::Translate);  // T238: a fixed jitter buffer, the voice after the speaker
    _audio->setPlaybackHold(false);
    char buf[200];
    if (m == LiveMode::Meeting) {
        _meetText.clear();
        _meetInterim.clear();
        _meetPara.clear();
        _meetChars = _meetDoneChars = 0;
        _meetParaOff = _meetFileEnd = 0;
        _meetTruncWarned = false;
        _meetPath.clear();
        const uint32_t epoch = nowEpoch();
        char base[32], name[40], when[40] = "";
        if (epoch) {
            const timefmt::Civil c = timefmt::toCivil(epoch, TIME_UTC_OFFSET_SEC);
            snprintf(base, sizeof(base), "%04d%02d%02d-%02d%02d", c.year, c.month, c.day, c.hour, c.minute);
            snprintf(when, sizeof(when), "%02d/%02d/%04d %02d:%02d", c.day, c.month, c.year, c.hour, c.minute);
        } else {
            snprintf(base, sizeof(base), "meeting-%lu", (unsigned long)(millis() / 1000));
        }
        snprintf(name, sizeof(name), "%s.txt", base);
        if (_storage->kind() != StorageKind::None) {
            char dir[128];
            snprintf(dir, sizeof(dir), "%s/meetings", _storage->agentDir());
            mkdir(dir, 0775);
            struct stat st;
            // T241: a second meeting started in the same minute wrote over the first ("w"): -2, -3...
            for (int k = 2; k < 10; k++) {
                const String p = String(dir) + "/" + name;
                if (stat(p.c_str(), &st) != 0) break;
                snprintf(name, sizeof(name), "%s-%d.txt", base, k);
            }
            _meetPath = dir;
            _meetPath += "/";
            _meetPath += name;
            FILE* f = fopen(_meetPath.c_str(), "w");
            if (f) {
                fprintf(f, "บันทึกประชุม %s\n", when);  // (each paragraph: "\n[HH:MM] ...\n" - a blank line before it)
                _meetFileEnd = ftell(f);
                fclose(f);
                portENTER_CRITICAL(&_uiLiveLock);
                snprintf(_meetFile, sizeof(_meetFile), "%s", name);
                portEXIT_CRITICAL(&_uiLiveLock);
            } else {
                Serial.printf("[Live] cannot write %s - the meeting stays in memory\n", _meetPath.c_str());
                _meetPath.clear();
            }
        }
        _face->setSystemText("จดบันทึกประชุม: พูดได้เลย • พูด \"จบการประชุม\" หรือแตะจอ = หยุด", 0);
        Serial.printf("[Live] meeting notes on -> %s\n", _meetPath.empty() ? "(memory)" : _meetPath.c_str());
    } else if (m == LiveMode::Drill) {
        drillEnter();
    } else {
        snprintf(buf, sizeof(buf), "แปล: %s → %s • %s", livelang::label(_liveFrom), livelang::label(_liveTarget),
                 interpHowTo());
        _face->setSystemText(buf, 0);
        // T213: Han characters in the captions come from the font of the language being translated
        scriptfont::setPreferred(
            scriptfont::cjkForLanguage(_liveTarget, scriptfont::cjkForLanguage(_liveFrom, scriptfont::preferred())));
        Serial.printf("[Live] interpreter on: %s -> %s\n", _liveFrom, _liveTarget);
    }
    _gemini.restart();  // buildSetup() now builds the mode's setup
}

void AgentController::leaveLiveMode(const char* why, bool failed) {
    const LiveMode was = _liveMode;
    if (was == LiveMode::Off) return;
    _liveMode = LiveMode::Off;
    _liveLeftAt = millis();  // T251
    _liveDrop = false;  // T257 (the assistant's own drop below takes over)
    _liveRestartAt = 0;
    _liveStopPending = false;
    _liveStopFailed = false;
    _audio->clearPlayback();
    _audio->setLivePlayback(false);  // T238
    _liveHalfRate = false;
    _audio->setPlaybackHold(false);
    _dropAudio = true;  // T223: what the mode's session still sends is not the assistant's (until its session is ready)
    _dropSince = millis();
    const uint32_t mins = (sinceMs(millis(), _liveSince) + 30000) / 60000;
    PsString msg;
    if (was == LiveMode::Translate) {
        // T258: no "ล่าม" for it to say back (every board said "ปิดโหมดลามให้แล้วค่ะ")
        msg = failed ? "[ระบบ] เปิดโหมดแปลภาษาไม่สำเร็จ (" : "[ระบบ] ออกจากโหมดแปลภาษาแล้ว (";
        msg += why;
        // T251: it said "เปิดโหมดแปลให้แล้ว" the next time without calling the tool (its own earlier words, replayed)
        msg += ") — บอกผู้ใช้สั้นๆ 1 ประโยค · ขอแปลอีก = เรียก use_tool live_translate ใหม่ทุกครั้ง (พูดว่าเปิดแล้วเฉยๆ ไม่เปิด)";
        _face->setSystemText(failed ? "เปิดโหมดแปลภาษาไม่สำเร็จ" : "ออกจากโหมดแปลภาษาแล้ว", 4000);
    } else if (was == LiveMode::Drill) {
        drillLeave(msg, why, failed);  // T214: the scores for the assistant + the result card
        _face->setSystemText(failed ? "เริ่มฝึกออกเสียงไม่สำเร็จ" : "จบการฝึกออกเสียงแล้ว", 4000);
    } else {
        meetingFlush();  // the last words, not finalised yet
        portENTER_CRITICAL(&_uiLiveLock);
        _meetFile[0] = '\0';  // (the screen may delete it now)
        portEXIT_CRITICAL(&_uiLiveLock);
        if (!_meetChars && !_meetPath.empty()) {  // nothing was said: no empty file left behind
            remove(_meetPath.c_str());
            _meetPath.clear();
        }
        msg = failed ? "[ระบบ] เริ่มจดบันทึกประชุมไม่สำเร็จ (" : "[ระบบ] จบการจดบันทึกประชุมแล้ว (";
        msg += why;
        msg += ")";
        if (!failed && !_meetChars) {
            msg += ": ไม่ได้ยินเสียงพูดเลย ไม่ได้เก็บไฟล์ — บอกผู้ใช้สั้นๆ 1 ประโยค";
        } else if (!failed) {
            char b[260];
            snprintf(b, sizeof(b),
                     ": ยาว %lu นาที %lu ตัวอักษร %s — บอกผู้ใช้สั้นๆ แล้วถามว่าจะให้สรุปไหม (สรุป = use_tool meeting_notes "
                     "action read id 1)",
                     (unsigned long)mins, (unsigned long)_meetChars,
                     _meetPath.empty() ? "(ไม่มีที่เก็บไฟล์: อยู่ในหน่วยความจำจนปิดเครื่อง)" : "เก็บไว้ในเครื่องแล้ว");
            msg += b;
        } else {
            msg += " — บอกผู้ใช้สั้นๆ 1 ประโยค";
        }
        _face->setSystemText(failed ? "เริ่มจดบันทึกไม่สำเร็จ" : "จบการจดบันทึกแล้ว", 4000);
    }
    Serial.printf("[Live] %s off (%s%s)\n",
                  was == LiveMode::Translate ? "interpreter" : was == LiveMode::Drill ? "drill" : "meeting notes", why,
                  failed ? ", failed" : "");
    announce(msg);
    if (!_sleeping && _gemini.started()) _gemini.restart();  // the assistant's session (resumed: same conversation)
}

// T251: the reply said the interpreter is on, but no live_translate came - the user's board: a misheard request
// ("แอดมินเพจภาษา") got the very words it had said after the real call a minute before, and the next sentence went to
// the assistant ("ได้บ้างไม่ได้บ้าง"). Make the words true, with the languages it named (else the last ones / th -> en),
// as if it had called the tool: it starts once the reply has been spoken. (onTurnComplete, before the turn is flushed.)
void AgentController::checkInterpreterClaim() {
    if (liveActive() || _livePending != LiveMode::Off || _sleeping || _sleepPending) return;
    if (_liveLeftAt && sinceMs(millis(), _liveLeftAt) < 10000) return;  // its words about the mode that just ended
    std::string to, from;
    if (!livelang::claimsInterpreterOn(_agentTurn.c_str(), to, from)) return;
    const char* prev = strcmp(_liveTarget, "th") ? _liveTarget : _liveFrom;  // the last one's other language
    if (!strcmp(prev, "th")) prev = "en";
    if (to.empty()) to = prev;
    if (from.empty()) from = to == "th" ? prev : "th";
    JsonDocument doc(JsonPsramAllocator::instance());
    const char* why = startTranslate(to.c_str(), from.c_str(), doc.to<JsonObject>());
    Serial.printf("[Live] the reply said the interpreter is on, but live_translate was not called - %s (%s -> %s)\n",
                  why ? why : "starting it", from.c_str(), to.c_str());
}

// ============================================================ the session (GeminiListener, agent task)

void AgentController::buildLiveSetup(JsonObject setup) {
    JsonObject gen = setup["generationConfig"].to<JsonObject>();
    if (_liveMode == LiveMode::Translate) {
        if (!_liveTranslateFallback) _liveTranslateTried = true;
        const char* model = _liveTranslateFallback ? kTranslateModelFallback : kTranslateModelPrimary;
        setup["model"] = model;
        gen["responseModalities"].to<JsonArray>().add("AUDIO");
        const persona::VoiceInfo* vi = persona::findVoice(_cfg.voice);
        const char* voiceName = vi ? vi->name : (_cfg.voice[0] ? _cfg.voice : "Aoede");
        if (!_liveTranslateFallback) {  // T269: G4 supports preset voice (stops male/female drift & repeat hallucination)
            gen["speechConfig"]["voiceConfig"]["prebuiltVoiceConfig"]["voiceName"] = voiceName;
            // T272: 4 Live Translate takes a system instruction at setup (names / terms kept, polite register)
            char si[512];
            livelang::translateInstruction(si, sizeof(si), _liveTarget, _cfg.gender);
            setup["systemInstruction"]["parts"][0]["text"] = (const char*)si;  // (copied)
        }
        JsonObject tc = gen["translationConfig"].to<JsonObject>();
        tc["targetLanguageCode"] = _liveTarget;
        tc["echoTargetLanguage"] = false;  // speech already in the target language: silence (no echo of the other side)
        setup["inputAudioTranscription"].to<JsonObject>();
        setup["outputAudioTranscription"].to<JsonObject>();
        Serial.printf("[Live] setup: %s -> %s, voice %s%s\n", model, _liveTarget,
                      _liveTranslateFallback ? "(replicated)" : voiceName,
                      _liveTranslateFallback ? " (FALLBACK)" : "");
        return;
    }
    setup["model"] = kTranscribeModel;
    gen["responseModalities"].to<JsonArray>().add("TEXT");
    JsonObject t = setup["inputAudioTranscription"].to<JsonObject>();
    t["mode"] = "SMART";  // no fillers, self-corrections resolved, punctuation
    if (_liveMode == LiveMode::Drill) {  // T214: the lesson's language only; no custom words (they would be "heard")
        const char* code = drillTranscribeCode();
        JsonArray lc = t["languageCodes"].to<JsonArray>();
        if (*code) lc.add(code);
        Serial.printf("[Live] setup: %s, SMART, %s (drill)\n", kTranscribeModel, *code ? code : "detected");
        return;
    }
    t["languageCodes"].to<JsonArray>();  // empty = detected (Thai and English mixed)
    int words = 0;
    if (!_meetWords.empty()) {
        JsonArray v = t["customVocabulary"].to<JsonArray>();
        const char* s = _meetWords.c_str();
        while (*s && words < 100) {
            while (*s == ' ' || *s == ',') s++;
            const char* e = s;
            while (*e && *e != ',') e++;
            const char* end = e;
            while (end > s && end[-1] == ' ') end--;
            if (end > s) {
                v.add(std::string(s, end - s));
                words++;
            }
            s = e;
        }
    }
    Serial.printf("[Live] setup: %s, SMART, %d custom words\n", kTranscribeModel, words);
}

void AgentController::liveOnInput(const char* text) {
    if (_liveDrop) {  // T257: the old direction's session, after a swap
        _liveDropped++;
        return;
    }
    const uint32_t now = millis(), prevAt = _liveHeardAt;
    _liveHeardAt = now;
    noteActivity();
    Serial.printf("[Live] heard: %s\n", text);  // T223: what the mode heard (the reason it ended is logged too)
    if (_liveMode == LiveMode::Drill) return drillHeard(text);  // T214 (no stop phrases: the lesson's language)
    const bool meeting = _liveMode == LiveMode::Meeting;
    if (meeting) {
        _liveHeard += text;  // (only the stop phrases read it)
    } else {
        // T241: the speaker's caption - a new line for a new sentence: its punctuation, the speaker talking again
        // after a pause (the board ended the stream), or nothing heard for 6 s; Thai pieces join with no space
        const bool resumed = _liveResumeAt && sinceMs(now, _liveResumeAt) >= kResumeLagMs;
        livetext::join(_liveHeard, text,
                       resumed || livetext::endsSentence(_liveHeard.data(), _liveHeard.size()) ||
                           sinceMs(now, prevAt) > 6000);
        if (resumed) _liveResumeAt = 0;
    }
    keepTail(_liveHeard, kHeardKeep);
    if (livelang::stopWord(_liveHeard.c_str(), meeting) || (!meeting && livelang::stopWordAlone(text))) {
        liveStop("ผู้ใช้สั่งหยุด");
    }
    if (!meeting) {
        _face->pushTranscript('u', text);
        return;
    }
    meetingAppend(text);
    _meetInterim.clear();
    liveCaption();
}

void AgentController::onInterimTranscript(const char* text) {
    if (_liveMode == LiveMode::Drill) {  // T214
        _liveHeardAt = millis();
        return drillInterim(text);
    }
    if (_liveMode != LiveMode::Meeting) return;
    _meetInterim = text;
    _liveHeardAt = millis();
    if (livelang::stopWord(text, true)) liveStop("ผู้ใช้สั่งหยุด");
    liveCaption();
}

// T238: the model heard "หยุดแปล" as "You" + "แปล" (a test with spoken audio) but said "Stop translating" for
// "หยุดแปลได้แล้ว": the translation is checked too (a foreigner asking it to stop is fine as well)
void AgentController::liveOnOutput(const char* text) {
    if (_liveMode != LiveMode::Translate || !text) return;
    // T241: a line per sentence of the translation (its punctuation, or a gap: the next sentence's translation)
    const uint32_t now = millis();
    livetext::join(_liveSaid, text,
                   livetext::endsSentence(_liveSaid.data(), _liveSaid.size()) ||
                       (_liveSaidAt && sinceMs(now, _liveSaidAt) > 2500));
    _liveSaidAt = now;
    keepTail(_liveSaid, kHeardKeep);
    if (livelang::stopWord(_liveSaid.c_str(), false)) liveStop("ผู้ใช้สั่งหยุด");
}

void AgentController::liveStop(const char* why) {
    if (!liveActive() || _liveStopPending) return;
    _liveStopPending = true;
    snprintf(_liveStopWhy, sizeof(_liveStopWhy), "%s", why);
}

// the screen: the end of what was written + the words being said now
void AgentController::liveCaption() {
    PsString cap;
    meetingCaption(cap, 300);
    _face->setSystemText(cap.c_str(), 0);
}

// T241: the end of the notes as the screen shows them - a line per paragraph, no [HH:MM], the words being said now
// after the paragraph open
void AgentController::meetingCaption(PsString& out, size_t keep) {
    out.clear();
    const size_t n = _meetText.size();
    for (size_t i = n > keep ? utf8::alignForward(_meetText.c_str(), n, n - keep) : 0; i < n;) {
        const char* p = _meetText.c_str() + i;
        if (p[0] == '[' && i + 8 <= n && p[3] == ':' && p[6] == ']' && p[7] == ' ') {
            i += 8;  // a paragraph's time
        } else if (p[0] == '\n') {
            if (!out.empty() && out.back() != '\n') out += '\n';
            i++;
        } else {
            out += p[0];
            i++;
        }
    }
    livetext::join(out, _meetPara.c_str(), true);
    if (!_meetInterim.empty()) {
        const char* w = _meetInterim.c_str();
        while (*w == ' ') w++;
        if (*w && !out.empty() && out.back() != '\n') out += ' ';
        out += w;
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    keepTail(out, keep);
}

// T241: the paragraph open, at its place in the file - it grows / is re-worded, so what came after it is cut off
void AgentController::meetingWritePara() {
    if (_meetPath.empty() || _meetPara.empty()) return;
    FILE* f = fopen(_meetPath.c_str(), "r+");
    if (!f) return;
    fseek(f, _meetParaOff, SEEK_SET);
    fprintf(f, "\n%s%s\n", _meetParaStamp, _meetPara.c_str());
    fflush(f);
    long end = ftell(f);
    if (end < _meetFileEnd) {  // shorter than before (SMART cleaned it up)
        if (ftruncate(fileno(f), end) != 0) {
            if (!_meetTruncWarned) {
                _meetTruncWarned = true;
                Serial.printf("[Live] meeting: cannot shorten the file (errno %d) - spaces instead\n", errno);
            }
            for (long k = end; k < _meetFileEnd - 1; k++) fputc(' ', f);  // the old words' tail: blanked out
            fputc('\n', f);
            end = _meetFileEnd;
        }
    }
    fclose(f);
    _meetFileEnd = end;
}

// a final from transcribe-live: the paragraph open again (grown / re-worded: it replaces it) or a new one
void AgentController::meetingAppend(const char* text) {
    if (!text) return;
    while (*text == ' ') text++;
    if (!*text) return;
    if (_meetPara.empty() || !livetext::revises(_meetPara.c_str(), text)) {
        meetingClosePara();
        _meetParaStamp[0] = '\0';
        if (const uint32_t epoch = nowEpoch()) {
            const timefmt::Civil c = timefmt::toCivil(epoch, TIME_UTC_OFFSET_SEC);
            snprintf(_meetParaStamp, sizeof(_meetParaStamp), "[%02d:%02d] ", c.hour, c.minute);
        }
        _meetParaOff = _meetFileEnd;
    }
    _meetPara = text;
    _meetChars = _meetDoneChars + countChars(_meetPara.c_str());
    meetingWritePara();
}

// the paragraph open is done: into the meeting kept in memory
void AgentController::meetingClosePara() {
    if (_meetPara.empty()) return;
    _meetText += "\n";
    _meetText += _meetParaStamp;
    _meetText += _meetPara;
    _meetText += "\n";
    keepTail(_meetText, kMeetKeep);
    _meetDoneChars += countChars(_meetPara.c_str());
    _meetPara.clear();
}

// a transcribe session ends (renewed / the meeting is over): the words not finalised yet go on the paragraph open
void AgentController::meetingFlush() {
    const char* w = _meetInterim.c_str();
    while (*w == ' ') w++;
    if (*w) {
        if (_meetPara.empty()) {
            meetingAppend(w);
        } else {
            _meetPara += ' ';
            _meetPara += w;
            _meetChars = _meetDoneChars + countChars(_meetPara.c_str());
            meetingWritePara();
        }
    }
    _meetInterim.clear();
    meetingClosePara();
}
