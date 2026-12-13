/**
 * @file ScriptFont.h
 * @brief Which font draws a code point on the screen (T213): Thai + ASCII, Latin extended / Cyrillic, Japanese,
 *        Chinese, Korean - plain logic, shared by the UI (ui/MultiFont) and the host tests
 * @see wiki/06-Avatar-and-Thai-UI.md
 *
 * A Han character has one code point but is written a little differently in Japan, China and Korea, and the three
 * CJK fonts overlap. The language in use (interpreter mode, a lesson) says which font is asked first; the others
 * are the fallback for characters the first one lacks.
 */

#pragma once

#include <stdint.h>
#include <string.h>

#include <atomic>

namespace scriptfont {

enum Script : uint8_t {
    Base,    // the Thai VLW font: ASCII, Thai, general punctuation
    Ext,     // Latin-1, Latin Extended-A, pinyin tone letters, Vietnamese, Cyrillic
    Kana,    // hiragana / katakana: always the Japanese font
    Hangul,  // syllables + jamo: always the Korean font
    Han,     // ideographs, CJK punctuation, full-width forms: the preferred CJK font first
};

enum Cjk : uint8_t { Ja, Cn, Kr };

inline Script scriptOf(uint32_t cp) {
    if (cp < 0x80 || (cp >= 0x0E00 && cp <= 0x0E7F)) return Base;
    if (cp < 0x2000) return Ext;   // U+00A0..U+1FFF: Latin, Greek, Cyrillic ... Vietnamese (U+1Exx)
    if (cp < 0x2E80) return Base;  // dashes, quotes, bullet, ellipsis, currency signs
    if ((cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0x3130 && cp <= 0x318F)) return Hangul;
    if ((cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0x31F0 && cp <= 0x31FF)) return Kana;
    return Han;
}

/** "ja", "ja-JP", "zh", "zh-CN", "cmn", "yue", "ko", "ko-KR" -> its font; anything else -> fallback. */
inline Cjk cjkForLanguage(const char* code, Cjk fallback) {
    if (!code) return fallback;
    auto starts = [code](const char* p) {
        const size_t n = strlen(p);
        if (strlen(code) < n) return false;
        for (size_t i = 0; i < n; i++) {
            const char c = code[i] >= 'A' && code[i] <= 'Z' ? (char)(code[i] + 32) : code[i];
            if (c != p[i]) return false;
        }
        return code[n] == 0 || code[n] == '-' || code[n] == '_';
    };
    if (starts("ja")) return Ja;
    if (starts("zh") || starts("cmn") || starts("yue")) return Cn;
    if (starts("ko")) return Kr;
    return fallback;
}

/** The three CJK fonts in the order to try them for a Han character: Ja Cn Kr / Cn Ja Kr / Kr Ja Cn. */
inline void hanOrder(Cjk first, Cjk out[3]) {
    out[0] = first;
    out[1] = first == Ja ? Cn : Ja;
    out[2] = first == Kr ? Cn : Kr;
}

inline std::atomic<uint8_t>& preferredStore() {
    static std::atomic<uint8_t> v{(uint8_t)Ja};
    return v;
}
/** The CJK font asked first for Han characters (any task may set it; the UI task reads it per glyph). */
inline void setPreferred(Cjk c) { preferredStore().store((uint8_t)c); }
inline Cjk preferred() { return (Cjk)preferredStore().load(); }

}  // namespace scriptfont
