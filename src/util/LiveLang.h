/**
 * @file LiveLang.h
 * @brief T212: the interpreter / meeting modes' small rules (host tested): a language the user named -> its
 *        BCP-47 code for Gemini Live Translate, its Thai name for the screen, and the spoken phrases that end a mode
 * @see wiki/11-Data-Tools-and-Cards.md (live_translate, meeting_notes) · AgentLiveModes.cpp
 */

#pragma once

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <string>

namespace livelang {

struct Lang {
    const char* code;        // what translationConfig.targetLanguageCode takes
    const char* th;          // shown / said
    const char* en;          // also accepted from the model
    const char* transcribe;  // T214: inputAudioTranscription.languageCodes of transcribe-live ("" = not listed: detect)
};

inline const Lang* table(size_t& n) {
    // transcribe-live's codes are BCP-47 with a region (its docs list them; "es-ES" is not there, Chinese is cmn-Hans-CN)
    static const Lang kLangs[] = {
        {"th", "ไทย", "thai", "th-TH"},          {"en", "อังกฤษ", "english", "en-US"},
        {"ja", "ญี่ปุ่น", "japanese", "ja-JP"},     {"zh", "จีน", "chinese", "cmn-Hans-CN"},
        {"ko", "เกาหลี", "korean", "ko-KR"},      {"fr", "ฝรั่งเศส", "french", "fr-FR"},
        {"de", "เยอรมัน", "german", "de-DE"},     {"es", "สเปน", "spanish", "es-US"},
        {"it", "อิตาลี", "italian", "it-IT"},      {"pt", "โปรตุเกส", "portuguese", "pt-BR"},
        {"ru", "รัสเซีย", "russian", "ru-RU"},     {"vi", "เวียดนาม", "vietnamese", "vi-VN"},
        {"lo", "ลาว", "lao", ""},                {"my", "พม่า", "burmese", "my-MM"},
        {"km", "เขมร", "khmer", "km-KH"},         {"ms", "มาเลย์", "malay", "ms-MY"},
        {"id", "อินโดนีเซีย", "indonesian", "id-ID"}, {"fil", "ฟิลิปปินส์", "filipino", "fil-PH"},
        {"hi", "ฮินดี", "hindi", "hi-IN"},        {"ar", "อาหรับ", "arabic", "ar-EG"},
        {"tr", "ตุรกี", "turkish", "tr-TR"},       {"nl", "ดัตช์", "dutch", "nl-NL"},
        {"bn", "เบงกาลี", "bengali", "bn-BD"},
    };
    n = sizeof(kLangs) / sizeof(kLangs[0]);
    return kLangs;
}

inline std::string lower(const char* s) {
    std::string out;
    for (; s && *s; s++) out += (char)tolower((unsigned char)*s);
    return out;
}

/** "ja", "JA", "ja-JP", "ญี่ปุ่น", "ภาษาญี่ปุ่น", "Japanese" -> the entry; nullptr = not known. */
inline const Lang* find(const char* name) {
    if (!name || !*name) return nullptr;
    std::string s = lower(name);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    size_t n;
    const Lang* t = table(n);
    const size_t dash = s.find_first_of("-_");
    const std::string base = dash == std::string::npos ? s : s.substr(0, dash);
    for (size_t i = 0; i < n; i++) {
        if (base == t[i].code || s == t[i].en) return &t[i];
    }
    if (s == "cn" || s == "mandarin") return find("zh");
    if (s == "jp") return find("ja");
    if (s == "kr") return find("ko");
    for (size_t i = 0; i < n; i++) {  // a Thai name inside the words ("ภาษาญี่ปุ่น", "จีนกลาง")
        if (s.find(t[i].th) != std::string::npos) return &t[i];
    }
    return nullptr;
}

/** The Thai name for a code (the code itself if it is not in the table). */
inline const char* label(const char* code) {
    const Lang* l = find(code);
    return l ? l->th : (code ? code : "");
}

/**
 * What the user said (a transcript) asks to end the mode: the phrases are compared without spaces (the
 * transcripts split Thai words: "หยุด แปล"). meeting = the meeting notes' phrases, else the interpreter's.
 */
inline bool stopWord(const char* heard, bool meeting) {
    if (!heard || !*heard) return false;
    std::string s;
    for (const char* p = heard; *p; p++) {
        if (*p != ' ' && *p != '\n' && *p != '\t') s += (char)tolower((unsigned char)*p);
    }
    // T238: also as the translation says them ("Stop translating now.") - the model misheard a short "หยุดแปล"
    // T247: "ปิดโหมดแล้วไปภาษา" (a misheard "ปิดโหมดแปลภาษา") / "Turn off the mode" (the user, the Spotpear 1.54) - not
    // "ปิดโหมด" alone: "ปิดโหมดเครื่องบินด้วยนะ" said to the other person must not end it
    static const char* const kTranslate[] = {"หยุดแปล", "เลิกแปล", "ปิดโหมดแปล", "ปิดโหมดล่าม", "ปิดโหมดภาษา",
                                             "ปิดโหมดการแปล", "ปิดโหมดแล้วไปภาษา", "ออกจากโหมดแปล", "ปิดล่าม",
                                             "หยุดล่าม", "หยุดการแปล", "จบการแปล", "ปิดการแปล", "ออกจากโหมดล่าม",
                                             "stoptranslat", "stopinterpret", "stopthetranslat", "turnoffthemode",
                                             "turnofftranslat", "turnoffthetranslat", nullptr};
    static const char* const kMeeting[] = {"จบการประชุม", "จบประชุม", "หยุดจด", "เลิกจด", "หยุดบันทึก",
                                           "จบการบันทึก", "เลิกบันทึก", "stoprecording", "stoptranscrib", nullptr};
    for (const char* const* w = meeting ? kMeeting : kTranslate; *w; w++) {
        if (s.find(*w) != std::string::npos) return true;
    }
    return false;
}

/**
 * T247: the interpreter heard a short "หยุดแปล" as "หยุดแป๊บ" ("hold on a second", the user's board) - a phrase people
 * also say to each other, so it ends the mode only when it is all of one heard piece (said to the device on its own).
 */
inline bool stopWordAlone(const char* piece) {
    if (!piece) return false;
    std::string s;
    for (const char* p = piece; *p; p++) {
        if (*p != ' ' && *p != '\n' && *p != '\t' && *p != '.' && *p != '!' && *p != '?' && *p != ',') s += *p;
    }
    static const char* const kAlone[] = {"หยุดแป๊บ", "หยุดแปป", "หยุดแป๊ป", "หยุดแปบ", "หยุดแป้บ", nullptr};
    for (const char* const* w = kAlone; *w; w++) {
        if (s == *w) return true;
    }
    return false;
}

/**
 * T251: the assistant's reply says it has turned the interpreter on ("ฉันเปิดโหมดแปลภาษาไทยเป็นภาษาอังกฤษให้แล้วนะคะ") -
 * on the user's board it said so without calling live_translate (a misheard request, "แอดมินเพจภาษา", and the same
 * words it had said after the real call a minute before), and nothing was translated. True = such a claim: an "on"
 * phrase with "แล้ว" / "เรียบร้อย" after it (no question in between) and no "ไม่" anywhere ("ยังเปิดโหมดแปลไม่ได้").
 * target / from = the codes it named ("เป็นภาษาX" / "into X" = the target, another language named = from), "" = none.
 */
inline bool claimsInterpreterOn(const char* reply, std::string& target, std::string& from) {
    target.clear();
    from.clear();
    if (!reply || !*reply) return false;
    std::string s;  // no spaces, lower case (the transcript splits Thai words)
    for (const char* p = reply; *p; p++) {
        if (*p != ' ' && *p != '\n' && *p != '\t') s += (char)tolower((unsigned char)*p);
    }
    if (s.find("ไม่") != std::string::npos || s.find("not") != std::string::npos ||
        s.find("n't") != std::string::npos) {
        return false;
    }
    static const char* const kThai[] = {"เปิดโหมดแปล", "เปิดโหมดล่าม", "เปิดโหมดการแปล", "เปิดล่าม", "เปิดการแปล",
                                        "เปิดตัวแปล", "เปิดระบบแปล", nullptr};  // (not "เปิดโหมดภาษาX": its own language)
    static const char* const kEnglish[] = {"interpreterison", "interpretermodeison", "translationmodeison",
                                           "interpreterisnowon", "translationisnowon", "turnedontheinterpreter",
                                           "turnedoninterpreter", "turnedonthetranslat", "turnedontranslat",
                                           "switchedontheinterpreter", "startedtheinterpreter", nullptr};
    size_t at = std::string::npos, end = 0;
    for (const char* const* w = kThai; *w; w++) {
        const size_t i = s.find(*w);
        if (i == std::string::npos || i >= at) continue;
        // done, not offered: "แล้ว" / "เรียบร้อย" follows, with no question before it ("เปิดโหมดแปลไหมคะ แล้ว...")
        size_t done = s.find("แล้ว", i);
        const size_t tidy = s.find("เรียบร้อย", i);
        if (tidy < done) done = tidy;
        if (done == std::string::npos || done - i > 240) continue;
        const std::string between = s.substr(i, done - i);
        if (between.find("ไหม") != std::string::npos || between.find("มั้ย") != std::string::npos ||
            between.find('?') != std::string::npos) {
            continue;
        }
        at = i;
        end = i + strlen(*w);
    }
    for (const char* const* w = kEnglish; *w; w++) {
        const size_t i = s.find(*w);
        if (i != std::string::npos && i < at) {
            at = i;
            end = i;  // (English names the languages before or after: look at all of it)
        }
    }
    if (at == std::string::npos) return false;
    // the languages it named (Thai names after "ภาษา", English names whole)
    size_t n;
    const Lang* t = table(n);
    // Thai: from a little before the phrase ("แปลภาษาไทยเป็นภาษาอังกฤษ เปิดโหมดล่ามให้แล้ว" - UTF-8 resynchronises, a cut
    // character cannot match) · English: all of it
    const std::string tail = s.substr(at == end ? 0 : (at > 90 ? at - 90 : 0));
    for (size_t i = 0; i < n && target.empty(); i++) {
        const std::string into[] = {std::string("เป็นภาษา") + t[i].th, std::string("into") + t[i].en,
                                    std::string("to") + t[i].en};
        for (const std::string& k : into) {
            if (tail.find(k) != std::string::npos) {
                target = t[i].code;
                break;
            }
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (target == t[i].code) continue;
        if (tail.find(std::string("ภาษา") + t[i].th) == std::string::npos && tail.find(t[i].en) == std::string::npos) {
            continue;
        }
        if (target.empty() && strcmp(t[i].code, "th") != 0) {
            target = t[i].code;  // one language named, not Thai: what it speaks out ("เปิดโหมดล่ามภาษาญี่ปุ่นให้แล้ว")
        } else if (from.empty()) {
            from = t[i].code;
        }
    }
    return true;
}

/**
 * T272: the system instruction of a gemini-4-live-translate session. The model takes one at setup only (never
 * mid-session - a swap's new session builds it again for the new direction), and only audio comes in after it: names
 * and terms kept as they are, a polite register, and in Thai the ending particle of the voice that speaks (gender:
 * 0 female, 1 male, other neutral - none). The 3.5 preview gets none (as before T272). Returns snprintf's length.
 */
inline int translateInstruction(char* out, size_t size, const char* target, int gender) {
    const bool thai = target && !strcmp(target, "th");
    const char* particle = !thai          ? ""
                           : gender == 0 ? " In Thai, end sentences with the polite particle \"ค่ะ\" (\"คะ\" in questions)."
                           : gender == 1 ? " In Thai, end sentences with the polite particle \"ครับ\"."
                                         : "";
    return snprintf(out, size,
                    "Only translate what you hear; never answer it or add words of your own. Keep brand, product, "
                    "company and people's names, ticker symbols and technical terms in their original form (e.g. "
                    "iPhone, Google, XAUUSD, RSI) - never translate or transliterate them. Use a polite, natural "
                    "spoken register.%s",
                    particle);
}

}  // namespace livelang
