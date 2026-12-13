/**
 * @file NewsTone.h
 * @brief The tone of a headline (T160, market_analysis combined): +1 bullish, -1 bearish, 0 neither / both
 * @see the PersonalAIBot app's NewsTone.kt (its English words, judged as whole words: "high" is not "highlight")
 *
 * Thai has no spaces between words: its words are looked for as they are, the ones that are parts of other words
 * left out ("ขึ้น" is in too many words; "ปรับขึ้น" is not).
 */

#pragma once

#include <ctype.h>
#include <string.h>

#include <string>

namespace newstone {

namespace detail {

inline bool wordAt(const std::string& s, size_t at, size_t len) {
    const bool before = at == 0 || !isalnum((unsigned char)s[at - 1]);
    const bool after = at + len >= s.size() || !isalnum((unsigned char)s[at + len]);
    return before && after;
}

/** Any of the words (a word may end in one of `ends`: "surge" -> "surges", "surged"). */
inline bool hasWord(const std::string& lower, const char* const* words) {
    static const char* const kEnds[] = {"", "s", "es", "d", "ed", "ing", nullptr};
    for (const char* const* w = words; *w; w++) {
        for (const char* const* e = kEnds; *e; e++) {
            const std::string word = std::string(*w) + *e;
            for (size_t at = lower.find(word); at != std::string::npos; at = lower.find(word, at + 1)) {
                if (wordAt(lower, at, word.size())) return true;
            }
        }
    }
    return false;
}

inline bool hasText(const std::string& s, const char* const* words) {
    for (const char* const* w = words; *w; w++) {
        if (s.find(*w) != std::string::npos) return true;
    }
    return false;
}

}  // namespace detail

inline int tone(const char* text) {
    static const char* const kBullEn[] = {"surge", "surging", "bull", "bullish", "jump", "rally", "rallies", "rallied",
                                          "gain", "high", "positive", "boom", "buy", "upward", "breakout", "ath",
                                          "soar", "rebound", "inflow", "record high", "beat", nullptr};
    static const char* const kBearEn[] = {"fall", "fell", "drop", "dropped", "bear", "bearish", "crash", "loss",
                                          "losses", "low", "negative", "slump", "sell", "selloff", "sell-off",
                                          "plunge", "plunging", "risk", "warning", "caution", "dip", "dipped",
                                          "tumble", "slide", "outflow", "miss", nullptr};
    static const char* const kBullTh[] = {"พุ่ง", "ทะยาน", "ปรับขึ้น", "บวก", "ฟื้น", "แข็งค่า", "สูงสุดเป็นประวัติการณ์",
                                          "ทำนิวไฮ", "เด้ง", "ซื้อสุทธิ", "กำไรเพิ่ม", "กำไรโต", "เติบโต", "ดีกว่าคาด", nullptr};
    static const char* const kBearTh[] = {"ร่วง", "ดิ่ง", "ติดลบ", "ขาดทุน", "ทรุด", "ปรับลง", "อ่อนค่า", "เทขาย",
                                          "ขายสุทธิ", "กังวล", "ความเสี่ยง", "แย่กว่าคาด", "กำไรลด", "หดตัว", "ถูกกดดัน",
                                          nullptr};
    std::string lower(text ? text : "");
    for (char& c : lower) c = (char)tolower((unsigned char)c);
    const bool bull = detail::hasWord(lower, kBullEn) || detail::hasText(lower, kBullTh);
    const bool bear = detail::hasWord(lower, kBearEn) || detail::hasText(lower, kBearTh);
    return bull == bear ? 0 : (bull ? 1 : -1);
}

}  // namespace newstone
