/**
 * @file WakeWordCatalog.h
 * @brief The wake words the board can listen for: one at a time, picked in the settings (T145)
 * @see wiki/14-AEC-WakeWord-Plan.md
 *
 * Every entry is a WakeNet9 model from github.com/espressif/esp-sr (models/srmodels.bin, packed with
 * tools/pack_sr_models.py). They are the same size (~285 KB in flash, ~24 KB of internal RAM in the AFE), so
 * any of them fits where "Jarvis" did - also with Bluetooth OBD. A board updated over the air keeps its old
 * pack: only the words found in its model partition are offered.
 *
 * Settings::wakeWord is an index into this table (NVS "wakeid"); the order never changes, new words go last.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace wakewords {

struct Word {
    const char* key;    // `set wakeword <key>`, Studio / app
    const char* model;  // WakeNet model in the pack
    const char* label;  // shown in the menus
    const char* heard;  // how the live model may write it down (session prompt)
    bool tts;           // trained on synthetic speech: wakes more often on its own (raise the threshold)
};

// ---- helpers (no <ctype.h> / <stdlib.h> locale or errno surprises) ----
inline int atoiSafe(const char* s) {
    int v = 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        v = v * 10 + (*s - '0');
        if (v > 1000) return -1;
    }
    return *s ? -1 : v;
}

inline bool sameNoCase(const char* a, const char* b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
    }
    return *a == *b;
}

inline const Word* all(size_t& count) {
    static const Word kWords[] = {
        {"jarvis", "wn9_jarvis_tts", "Jarvis", "Jarvis, จาวิส", true},
        {"hiesp", "wn9_hiesp", "Hi ESP", "ไฮอีเอสพี, Hi ISP", false},
        {"alexa", "wn9_alexa", "Alexa", "อเล็กซ่า, Alexa", false},
        {"himfive", "wn9_himfive", "Hi M Five", "ไฮเอ็มไฟว์, Hi M5", false},
        {"heygigi", "wn9l_heygigi", "Hey Gigi", "เฮย์จีจี้, Hey Gigi", true},
        {"computer", "wn9_computer_tts", "Computer", "คอมพิวเตอร์, Computer", true},
        {"sophia", "wn9_sophia_tts", "Sophia", "โซเฟีย, Sophia", true},
        {"mycroft", "wn9_mycroft_tts", "Mycroft", "ไมครอฟต์, Mycroft", true},
        {"heywillow", "wn9_heywillow_tts", "Hey Willow", "เฮย์วิลโลว์, Hey Willow", true},
    };
    count = sizeof(kWords) / sizeof(kWords[0]);
    return kWords;
}

inline size_t count() {
    size_t n;
    all(n);
    return n;
}

/** Entry i, or nullptr. */
inline const Word* at(size_t i) {
    size_t n;
    const Word* w = all(n);
    return i < n ? &w[i] : nullptr;
}

/** Index of a key ("alexa"), a label ("Hi ESP", any case) or a number ("2"); -1 if none. */
inline int find(const char* s) {
    if (!s || !*s) return -1;
    size_t n;
    const Word* w = all(n);
    if (s[0] >= '0' && s[0] <= '9') {
        const int i = atoiSafe(s);
        return i >= 0 && (size_t)i < n ? i : -1;
    }
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(s, w[i].key) || sameNoCase(s, w[i].label)) return (int)i;
    }
    return -1;
}

/** Index of a WakeNet model name ("wn9_hiesp"); -1 if it is not in the table. */
inline int findModel(const char* model) {
    if (!model) return -1;
    size_t n;
    const Word* w = all(n);
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(model, w[i].model)) return (int)i;
    }
    return -1;
}

/** The old NVS "wakeword" (0 Jarvis, 1 Hi ESP, 2 both at once - one word now): the new index. */
inline int fromLegacy(int old) { return old == 0 ? 0 : 1; }

// ---- Sensitivity (Settings::wakeThreshold, x100) ----
// The models ship at ~0.59-0.65; 0.63 missed every call in a Thai accent, 0.50 woke 3/3 over the radio (T064) -
// but at 0.50 "Jarvis" also woke by itself from room noise (the user, T145). Lower = wakes more easily.
// T146: a recorded real voice at 0.50 woke 1 time in 4 at the same level (its score sits on the line) - the menu
// went no lower than 0.50, so every change made it worse. ESP-SR takes 0.40 and up.

/** The menu steps 0.40 -> 0.45 -> ... -> 0.70 -> 0.40 (a value between steps goes to the next one up). */
inline uint8_t nextThreshold(uint8_t t) {
    if (t < 40 || t >= 70) return 40;
    return (uint8_t)((t / 5 + 1) * 5);
}

inline const char* sensitivityLabel(uint8_t t) {
    if (t <= 42) return "ตื่นง่ายที่สุด";
    if (t <= 47) return "ตื่นง่ายมาก";
    if (t <= 52) return "ตื่นง่าย";
    if (t <= 57) return "ค่อนข้างง่าย";
    if (t <= 62) return "กลาง";
    if (t <= 67) return "ตื่นยาก";
    return "ตื่นยากสุด";
}

}  // namespace wakewords
