/**
 * @file SpeechPacer.h
 * @brief T210: the assistant's words reach the screen when the speaker says them, not when they arrive
 *
 * The transcript used to go to the screen as it arrived: the speech bubble ran ahead of the voice, and the info
 * cards - which follow the words (several tools in one answer) - jumped to the last topic before the first one was
 * said (the user: "สิ่งที่แสดงบนหน้าจอ กับ สิ่งที่พูดไม่ตรงกัน").
 *
 * The arrival time says nothing on its own: gemini-3.8-live sent a whole 24 s reply's transcript in its first
 * 1.4 s (with ~50 of its ~120 audio chunks; `trace on`, 2026-11-16). So a reply's words are placed by proportion:
 * character k (spaces not counted) is said about k x bytesPerChar voice bytes after the reply's first audio.
 * bytesPerChar is measured at generationComplete (all of the reply's audio and words are in) - the words still
 * waiting are moved to the measured places - and learned for the next reply (until then: the last replies' rate).
 * take() hands a fragment out once the speaker has played up to its place (less `lead`). Host tested.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "PsramAlloc.h"

class SpeechPacer {
public:
    static constexpr int kSlots = 24;
    /** ~0.3 s of 24 kHz 16-bit mono: the words show as they start, the card a moment before its topic. */
    static constexpr uint32_t kLeadBytes = 24000 * 2 * 3 / 10;
    /** Thai at gemini's pace, measured: a 24 s reply of ~250 characters = ~4,600 bytes a character. */
    static constexpr uint32_t kDefaultBytesPerChar = 4600;

    /** The reply's first audio (no-op while a reply is open: its words may have come first). */
    void beginReply(uint32_t audioPos) {
        if (_open) return;
        _open = true;
        _start = audioPos;
        _chars = 0;
        _reply++;
    }

    /** A transcript fragment of the open reply (opens one at `audioPos` if its words come before its audio). */
    void add(uint32_t audioPos, const char* text) {
        if (!text || !*text) return;
        beginReply(audioPos);
        const uint32_t at = _chars;
        _chars += letters(text);
        if (_n == kSlots) {  // full: join the newest (shown a little later, never lost)
            _items[(_head + _n - 1) % kSlots].text += text;
            return;
        }
        Item& it = _items[(_head + _n) % kSlots];
        it.reply = _reply;
        it.pos = _start + at * _bytesPerChar;
        it.text = text;
        _n++;
    }

    /** generationComplete: all of the reply's audio (`audioEnd`) and words are in - measure, move, learn. */
    void endReply(uint32_t audioEnd) {
        if (!_open) return;
        _open = false;
        const uint32_t bytes = audioEnd - _start;
        if (_chars < 20 || bytes < 48000) return;  // too short to measure ("ค่ะ")
        uint32_t bpc = bytes / _chars;
        if (bpc < 1500) bpc = 1500;    // (the words of a reply cut short)
        if (bpc > 12000) bpc = 12000;
        for (int i = 0; i < _n; i++) {
            Item& it = _items[(_head + i) % kSlots];
            if (it.reply == _reply) it.pos = _start + (uint32_t)((uint64_t)(it.pos - _start) * bpc / _bytesPerChar);
        }
        _bytesPerChar = (_bytesPerChar + bpc * 3) / 4;  // the next reply's guess: mostly this pace
    }

    /** The next fragment the speaker has reached (`played` voice bytes, wrap-safe). False = none due yet. */
    bool take(uint32_t played, PsString& out, uint32_t lead = kLeadBytes) {
        if (!_n) return false;
        Item& it = _items[_head];
        if ((int32_t)(played + lead - it.pos) < 0) return false;
        out.swap(it.text);
        it.text.clear();
        _head = (_head + 1) % kSlots;
        _n--;
        return true;
    }

    /** Interrupted (the user talked over it): what is left shows now, the next reply starts fresh. */
    void flush(uint32_t audioPos) {
        _open = false;
        for (int i = 0; i < _n; i++) _items[(_head + i) % kSlots].pos = audioPos;
    }

    void clear() {
        for (Item& it : _items) it.text.clear();
        _head = _n = 0;
        _open = false;
    }
    int pending() const { return _n; }
    uint32_t bytesPerChar() const { return _bytesPerChar; }

    /** Characters (UTF-8 code points) without spaces: Thai vowel / tone marks count, they take time too. */
    static uint32_t letters(const char* s) {
        uint32_t n = 0;
        for (; *s; s++) {
            const unsigned char c = (unsigned char)*s;
            if ((c & 0xC0) != 0x80 && c != ' ' && c != '\n') n++;
        }
        return n;
    }

private:
    struct Item {
        uint32_t reply = 0;
        uint32_t pos = 0;
        PsString text;
    };
    Item _items[kSlots];
    int _head = 0, _n = 0;
    bool _open = false;
    uint32_t _start = 0, _chars = 0, _reply = 0;
    uint32_t _bytesPerChar = kDefaultBytesPerChar;
};
