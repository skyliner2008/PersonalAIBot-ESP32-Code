/**
 * @file LiveText.h
 * @brief T241: the live modes' text (host tested) - the interpreter's captions joined into sentences (a space where
 *        two words of a spaced script meet, a new line where a sentence ended), and the meeting notes' SMART
 *        transcripts merged into paragraphs instead of being written again and again
 * @see AgentLiveModes.cpp · wiki/11-Data-Tools-and-Cards.md (live_translate, meeting_notes)
 *
 * The user (2026-11-28): the meeting notes and the interpreter's captions ran on, "ไม่มีเว้นวรรค หรือขึ้นบรรทัดใหม่".
 *   - transcribe-live SMART sends, as its final, the paragraph so far each time (cleaned, sometimes re-worded) - not
 *     the new words (its docs: "the cumulative ... transcript ... which replaces the client's active transcript
 *     buffer"). Written as they came, a 2-minute test file had the same sentences 5 times over. `revises` tells the
 *     paragraph again (it replaces the one open) from a new one (the model starts afresh now and then).
 *   - Live Translate's transcripts come in pieces of a few words: Thai with no spaces between them (and a piece
 *     may end inside a word: "ขึ้น" + "ต้น"), English mostly with a leading space ("I checked" had none). Only the
 *     time between them tells sentences apart - the caller decides the new lines, `join` adds the piece.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "Utf8.h"

namespace livetext {

/** A script written with spaces between its words (Latin, Greek, Cyrillic, Arabic, Hebrew, Indic, Vietnamese,
 *  Hangul) - Thai, Lao, Burmese, Khmer, Chinese and Japanese are not. */
inline bool spacedScript(uint32_t cp) {
    if (cp >= 0x0E00 && cp <= 0x0EFF) return false;  // Thai, Lao
    if (cp < 0x0E00) return true;                    // Latin ... Indic
    if (cp >= 0x1000 && cp <= 0x109F) return false;  // Burmese
    if (cp >= 0x1780 && cp <= 0x17FF) return false;  // Khmer
    if (cp >= 0x1E00 && cp <= 0x206F) return true;   // Vietnamese, Greek extended, general punctuation (“ ” …)
    if (cp >= 0xAC00 && cp <= 0xD7AF) return true;   // Hangul
    return false;                                    // CJK, kana, ...
}

/** The words before and after a piece boundary need a space between them (both sides spaced script, no space yet,
 *  the second does not start with punctuation that belongs to the word before). */
inline bool needsSpace(uint32_t last, uint32_t first) {
    if (!last || !first || last == ' ' || last == '\n' || first == ' ' || first == '\n') return false;
    // Thai next to a Latin word: a space too ("ฉันหิวข้าวแล้ว" + "Hello there." ran together on the board)
    auto thai = [](uint32_t cp) { return cp >= 0x0E01 && cp <= 0x0E5B; };
    auto latin = [](uint32_t cp) {
        return (cp >= '0' && cp <= '9') || ((cp | 0x20) >= 'a' && (cp | 0x20) <= 'z') || (cp >= 0xC0 && cp <= 0x24F);
    };
    if ((thai(last) && latin(first)) || (latin(last) && thai(first))) return true;
    if (thai(first) && last < 0x80 && strchr(".,!?;:)\"", (int)last)) return true;  // "Hello there." + "ครับ"
    if (!spacedScript(last) || !spacedScript(first)) return false;
    if (last < 0x80 && strchr("([{/-", (int)last)) return false;
    if (last == 0x201C || last == 0x2018) return false;  // “ ‘
    if (first < 0x80 && strchr(".,!?;:)]}%'/-", (int)first)) return false;
    if (first == 0x201D || first == 0x2019 || first == 0x2026) return false;  // ” ’ …
    return true;
}

/** The last code point of s[0..len). */
inline uint32_t lastCodePoint(const char* s, size_t len) {
    if (!len) return 0;
    size_t i = len - 1;
    while (i > 0 && utf8::isContinuation((uint8_t)s[i])) i--;
    return utf8::next(s, len, i);
}

/** s[0..len) ends a sentence: . ? ! … 。 ？ ！ ؟ (spaces and closing quotes / brackets after it do not count). */
inline bool endsSentence(const char* s, size_t len) {
    while (len) {
        const uint32_t cp = lastCodePoint(s, len);
        size_t start = len - 1;
        while (start > 0 && utf8::isContinuation((uint8_t)s[start])) start--;
        if (cp == ' ' || cp == '\n' || cp == '"' || cp == '\'' || cp == ')' || cp == 0x201D || cp == 0x2019 ||
            cp == 0x300D || cp == 0x300F) {
            len = start;
            continue;
        }
        return cp == '.' || cp == '?' || cp == '!' || cp == 0x2026 || cp == 0x3002 || cp == 0xFF1F || cp == 0xFF01 ||
               cp == 0x061F;
    }
    return false;
}

/**
 * Add a transcript piece to `s` (std::string or PsString): on a new line (`newLine`, and only when s has text), else
 * with a space where two words of a spaced script would touch. A line never starts with spaces.
 */
template <class Str>
void join(Str& s, const char* piece, bool newLine) {
    if (!piece) return;
    const bool lineStart = s.empty() || s.back() == '\n' || newLine;
    if (lineStart) {
        while (*piece == ' ') piece++;
    }
    if (!*piece) return;
    if (!s.empty() && s.back() != '\n') {
        if (newLine) {
            while (!s.empty() && s.back() == ' ') s.pop_back();
            s += '\n';
        } else {
            size_t i = 0;
            const uint32_t first = utf8::next(piece, strlen(piece), i);
            if (needsSpace(lastCodePoint(s.data(), s.size()), first)) s += ' ';
        }
    }
    s += piece;
}

// ---------------------------------------------------------------- the meeting notes' paragraphs

/** Letters and digits only (spaces and punctuation are what SMART changes most), at most `cap` of them. */
inline void letters(const char* s, std::vector<uint32_t>& out, size_t cap) {
    out.clear();
    const size_t len = strlen(s);
    size_t i = 0;
    while (i < len && out.size() < cap) {
        const uint32_t cp = utf8::next(s, len, i);
        if (cp < 0x80 && !((cp >= '0' && cp <= '9') || ((cp | 0x20) >= 'a' && (cp | 0x20) <= 'z'))) continue;
        if (cp == 0x2026 || (cp >= 0x2010 && cp <= 0x205F) || (cp >= 0x3000 && cp <= 0x3003) || cp == 0xFF01 ||
            cp == 0xFF0C || cp == 0xFF1F || cp == utf8::kReplacement) {
            continue;  // dashes, quotes, … 、 。 ！ ， ？
        }
        out.push_back(cp < 0x80 ? (cp | 0x20) : cp);  // (A = a)
    }
}

/**
 * `next` (a SMART final) is the paragraph `cur` again - grown, cleaned or re-worded - so it replaces it; false = a
 * new paragraph. Most of cur's letter pairs are in next, and next is not much shorter (the first 1,500 letters of
 * each: a long paragraph starts the same).
 */
inline bool revises(const char* cur, const char* next) {
    if (!cur || !next || !*cur || !*next) return false;
    constexpr size_t kCap = 1500;
    std::vector<uint32_t> a, b;
    letters(cur, a, kCap);
    letters(next, b, kCap);
    if (a.empty() || b.empty()) return false;
    if (b.size() * 2 < a.size()) return false;  // much shorter: another paragraph (or most of it said again)
    if (a.size() == 1) return std::find(b.begin(), b.end(), a[0]) != b.end();
    std::vector<uint32_t> pairs;  // next's letter pairs (BMP: 16 + 16 bits), sorted
    pairs.reserve(b.size());
    for (size_t i = 1; i < b.size(); i++) pairs.push_back(((b[i - 1] & 0xFFFF) << 16) | (b[i] & 0xFFFF));
    std::sort(pairs.begin(), pairs.end());
    size_t hit = 0;
    for (size_t i = 1; i < a.size(); i++) {
        const uint32_t k = ((a[i - 1] & 0xFFFF) << 16) | (a[i] & 0xFFFF);
        if (std::binary_search(pairs.begin(), pairs.end(), k)) hit++;
    }
    return hit * 10 >= (a.size() - 1) * 6;  // 60 %
}

/** "20261128-0019.txt" (also "-2.txt" for a second one that minute) -> "28/11/2026 00:19"; another name as it is. */
inline void whenOf(const char* name, char* out, size_t cap) {
    const size_t n = name ? strlen(name) : 0;
    bool ok = n >= 13 && name[8] == '-';
    for (size_t i = 0; ok && i < 13; i++) {
        if (i != 8 && (name[i] < '0' || name[i] > '9')) ok = false;
    }
    if (!ok) {
        snprintf(out, cap, "%s", name ? name : "");
        return;
    }
    snprintf(out, cap, "%.2s/%.2s/%.4s %.2s:%.2s", name + 6, name + 4, name, name + 9, name + 11);
}

/** A meeting file's name that a delete / read may take: "<letters, digits, - _>.txt", no path. */
inline bool safeName(const char* name) {
    const size_t n = name ? strlen(name) : 0;
    if (n < 5 || n > 40 || strcmp(name + n - 4, ".txt") != 0) return false;
    for (size_t i = 0; i + 4 < n; i++) {
        const char c = name[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

}  // namespace livetext
