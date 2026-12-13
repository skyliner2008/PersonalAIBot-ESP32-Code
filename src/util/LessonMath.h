/**
 * @file LessonMath.h
 * @brief T214: the language lessons' plain rules (host tested) - the review schedule of the learner's words, the
 *        study streak, and the score of one spoken sentence against the sentence it should have been
 * @see wiki/11-Data-Tools-and-Cards.md (language_lesson) · agent/AgentLessons.cpp
 *
 * Pronunciation is judged by what Gemini Transcribe Live heard: the transcript is compared with the target sentence,
 * token by token (characters for Japanese / Chinese / Korean / Thai, words for scripts with spaces). The score says
 * how much of the sentence came across, not how native it sounded - the model may still guess a word said badly.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace lesson {

// ------------------------------------------------------------ review schedule (Leitner boxes)
constexpr uint8_t kTopBox = 5;

/** Days until the next review for a word in `box` (0 = again today). */
inline uint16_t intervalDays(uint8_t box) {
    static const uint8_t kDays[kTopBox + 1] = {0, 1, 2, 4, 8, 16};
    return kDays[box > kTopBox ? kTopBox : box];
}

/** The local day number (days since 1970 in the board's time zone). */
inline uint32_t dayNumber(uint32_t epoch, int32_t utcOffsetSec) {
    return (uint32_t)(((int64_t)epoch + utcOffsetSec) / 86400);
}

struct Review {
    uint8_t box;
    uint32_t due;  // day number
};

/** A quiz answer: right = one box up (a longer wait), wrong = back to box 0 (asked again today). */
inline Review review(uint8_t box, bool correct, uint32_t today) {
    if (!correct) return {0, today};
    const uint8_t b = box >= kTopBox ? kTopBox : (uint8_t)(box + 1);
    return {b, today + intervalDays(b)};
}

/** Study days in a row after studying `today` (lastDay = the previous study day, 0 = never). */
inline uint16_t nextStreak(uint32_t lastDay, uint32_t today, uint16_t streak) {
    if (lastDay == today) return streak ? streak : 1;
    if (lastDay && lastDay + 1 == today) return (uint16_t)(streak + 1);
    return 1;
}

// ------------------------------------------------------------ spoken sentence score
namespace detail {

inline uint32_t nextCp(const std::string& s, size_t& i) {
    const uint8_t b = (uint8_t)s[i++];
    if (b < 0x80) return b;
    int extra = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0;
    uint32_t cp = b & (0x3F >> extra);
    while (extra-- > 0 && i < s.size() && ((uint8_t)s[i] & 0xC0) == 0x80) cp = (cp << 6) | ((uint8_t)s[i++] & 0x3F);
    return cp;
}

inline void putCp(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

/** Punctuation and symbols of every script the lessons use (they are not said). */
inline bool isPunct(uint32_t cp) {
    if (cp < 0x80) return (cp >= 0x21 && cp <= 0x2F) || (cp >= 0x3A && cp <= 0x40) || (cp >= 0x5B && cp <= 0x60) ||
                          (cp >= 0x7B && cp <= 0x7E);
    if (cp >= 0x00A1 && cp <= 0x00BF) return true;  // ¡ ¿ « » ...
    if (cp >= 0x2000 && cp <= 0x206F) return true;  // dashes, quotes, ellipsis
    if (cp >= 0x3000 && cp <= 0x303F) return cp != 0x3005 && cp != 0x3006;  // 、。「」 (not 々 〆)
    if (cp == 0x30FB) return true;                                         // ・
    if (cp >= 0xFF01 && cp <= 0xFF0F) return true;                         // ！＂＃ ... ／
    if (cp >= 0xFF1A && cp <= 0xFF20) return true;                         // ：；＜＝＞？＠
    if (cp >= 0xFF3B && cp <= 0xFF40) return true;
    if (cp >= 0xFF5B && cp <= 0xFF65) return true;
    return false;
}

inline bool isSpace(uint32_t cp) { return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x3000 || cp == 0xA0; }

/** Lower case (ASCII, Latin-1, Greek, Cyrillic) and full-width letters / digits to ASCII. */
inline uint32_t fold(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0xFF10 && cp <= 0xFF19) return cp - 0xFF10 + '0';
    if (cp >= 0xFF21 && cp <= 0xFF3A) return cp - 0xFF21 + 'a';
    if (cp >= 0xFF41 && cp <= 0xFF5A) return cp - 0xFF41 + 'a';
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 32;
    if (cp >= 0x0391 && cp <= 0x03A9) return cp + 32;
    if (cp >= 0x0410 && cp <= 0x042F) return cp + 32;
    if (cp >= 0x0400 && cp <= 0x040F) return cp + 80;
    return cp;
}

/** Scripts written without spaces between words: compared character by character. */
inline bool isCharScript(uint32_t cp) {
    return (cp >= 0x0E00 && cp <= 0x0EFF) ||  // Thai, Lao
           (cp >= 0x1000 && cp <= 0x109F) ||  // Myanmar
           (cp >= 0x1780 && cp <= 0x17FF) ||  // Khmer
           (cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x3130 && cp <= 0x318F) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
           (cp >= 0x3040 && cp <= 0x30FF) ||  // kana
           (cp >= 0x3400 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF);
}

}  // namespace detail

struct Tokens {
    std::vector<std::string> t;
    bool chars = false;  // one token per character (else per word)
};

/** Split a sentence for scoring; chars = by character (the target's script decides, see score()). */
inline Tokens tokenize(const std::string& s, bool chars, size_t maxTokens = 160) {
    Tokens out;
    out.chars = chars;
    std::string word;
    size_t i = 0;
    while (i < s.size() && out.t.size() < maxTokens) {
        const uint32_t cp = detail::fold(detail::nextCp(s, i));
        const bool brk = detail::isSpace(cp) || detail::isPunct(cp);
        if (chars) {
            if (brk) continue;
            std::string one;
            detail::putCp(one, cp);
            out.t.push_back(one);
            continue;
        }
        if (brk) {
            if (!word.empty()) out.t.push_back(word);
            word.clear();
        } else {
            detail::putCp(word, cp);
        }
    }
    if (!word.empty() && out.t.size() < maxTokens) out.t.push_back(word);
    return out;
}

/** Does the sentence use a script written without spaces? (then it is scored by character) */
inline bool charScript(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        if (detail::isCharScript(detail::nextCp(s, i))) return true;
    }
    return false;
}

struct Score {
    int pct = 0;          // 0-100: how much of the target came across (and nothing much added)
    std::string missed;   // the target's parts not heard, runs separated by " / " (empty = all heard)
    size_t tokens = 0;    // the target's tokens (0 = nothing to score)
};

/**
 * `heard` (the transcript) against `target`: the longest common subsequence of their tokens L;
 * pct = 2L / (target + heard) - a missing word and a word too many cost the same.
 */
inline Score score(const std::string& target, const std::string& heard) {
    Score r;
    const bool chars = charScript(target);
    const Tokens a = tokenize(target, chars), b = tokenize(heard, chars);
    const size_t n = a.t.size(), m = b.t.size();
    r.tokens = n;
    if (!n) return r;
    if (!m) {
        r.pct = 0;
        r.missed = target;
        return r;
    }
    std::vector<uint16_t> L((n + 1) * (m + 1), 0);
    auto at = [&](size_t i, size_t j) -> uint16_t& { return L[i * (m + 1) + j]; };
    for (size_t i = n; i-- > 0;) {
        for (size_t j = m; j-- > 0;) {
            at(i, j) = a.t[i] == b.t[j] ? (uint16_t)(at(i + 1, j + 1) + 1)
                                        : (at(i + 1, j) > at(i, j + 1) ? at(i + 1, j) : at(i, j + 1));
        }
    }
    const size_t common = at(0, 0);
    r.pct = (int)((200 * common + (n + m) / 2) / (n + m));
    // the target's tokens outside the common subsequence, as runs
    size_t i = 0, j = 0;
    bool inRun = false;
    auto miss = [&](const std::string& tok) {
        if (!inRun && !r.missed.empty()) r.missed += " / ";
        else if (inRun && !chars) r.missed += ' ';
        r.missed += tok;
        inRun = true;
    };
    while (i < n) {
        if (j < m && a.t[i] == b.t[j]) {
            i++, j++;
            inRun = false;
        } else if (j < m && at(i, j + 1) >= at(i + 1, j)) {
            j++;
        } else {
            miss(a.t[i]);
            i++;
        }
    }
    return r;
}

/** One drill line "text | reading | meaning" (reading / meaning may be missing). */
struct Item {
    std::string text, reading, meaning;
};

inline std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '"')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '"')) b--;
    return s.substr(a, b - a);
}

/** The drill's sentences: one per line (or separated by ';'), fields by '|'. At most `max`. */
inline std::vector<Item> parseItems(const std::string& s, size_t max = 8) {
    std::vector<Item> out;
    size_t from = 0;
    while (from <= s.size() && out.size() < max) {
        size_t end = s.find_first_of("\n;", from);
        if (end == std::string::npos) end = s.size();
        const std::string line = s.substr(from, end - from);
        from = end + 1;
        Item it;
        size_t p1 = line.find('|');
        it.text = trim(line.substr(0, p1));
        if (p1 != std::string::npos) {
            const size_t p2 = line.find('|', p1 + 1);
            it.reading = trim(line.substr(p1 + 1, p2 == std::string::npos ? std::string::npos : p2 - p1 - 1));
            if (p2 != std::string::npos) it.meaning = trim(line.substr(p2 + 1));
        }
        if (!it.text.empty() && tokenize(it.text, charScript(it.text)).t.size()) out.push_back(it);
        if (end >= s.size()) break;
    }
    return out;
}

}  // namespace lesson
