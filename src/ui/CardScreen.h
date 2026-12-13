/**
 * @file CardScreen.h
 * @brief Full-screen info cards (weather, oil prices, market quotes, news) shown while the assistant speaks
 * @see wiki/11-Data-Tools-and-Cards.md
 *
 * The web-tools task fills a CardData and calls gCard.show(); the UI task pushes the card over the
 * face (only from the face, never over a menu) and closes it after ~30 s or on a tap.
 */

#pragma once

#include <math.h>

#include "UiManager.h"

// T215: this card screen draws CardData::Lesson (AgentLessons.cpp fills it; the P4 build, without it, a text card)
#define CARD_LESSON_VIEW 1

struct CardData {
    enum Kind : uint8_t { None, Weather, Oil, Quotes, News, Text, Table, Analysis, Graph, Bars, Candles, Lesson } kind = None;
    char title[72] = "";
    char subtitle[96] = "";
    // ---- text card: optional big line + wrapped paragraph ----
    char big[48] = "";
    char body[720] = "";
    // ---- analysis card: TradingView rating -1 (strong sell) .. +1 (strong buy), -9 = none ----
    float gauge = -9;
    // ---- T214 (language lessons) ----
    bool bright = false;  // text card: the paragraph in white also under a big line (the sentence to say)
    bool live = false;    // a tap goes to the agent (the drill's "next sentence") instead of closing the card

    // ---- T215: the language lesson's own card (kind Lesson): colour, icons, the word large ----
    struct LessonView {
        enum View : uint8_t { Word, Drill, Stats, Result } view = Word;
        int8_t verdict = 0;           // Word: 1 right, -1 not yet (review), 0 = shown / a new word
        int8_t box = -1;              // Word: the Leitner box 0-5 (-1 = not saved)
        int8_t score = -1;            // Drill: the last try's %, -1 = listening; Result: the average
        uint8_t step = 0, steps = 0;  // Drill: sentence step+1 of steps
        bool retry = false;           // Drill: the second try
        char text[160] = "";          // the word / sentence in its own script (or its reading on a screen without it)
        char reading[120] = "";
        char meaning[120] = "";
        char heard[160] = "";         // Drill: what transcribe-live heard
        char missed[64] = "";         // Drill: the parts it did not hear
        char badge[64] = "";          // Word: the pill ("คำใหม่", "ถูกต้อง"); Stats: the level ("A1")
        char foot[96] = "";           // the line at the bottom
        // Stats: tiles in row[0..3] (name = label, extra = value, color = the tile's colour, value = icon id)
        // Result: one row per sentence (name = the sentence, value = its % or -1)
    } ls;

    // ---- weather ----
    struct Day {
        char label[16];  // "วันนี้", "ศ."
        int8_t code;     // WMO weather code
        int8_t pop;      // max precipitation probability %
        float tmax, tmin;
    };
    struct WeatherInfo {
        float temp = 0, feels = 0, wind = 0, rain = 0;
        int16_t humidity = 0, pm25 = -1, aqi = -1;
        int8_t code = 0;
        bool isDay = true;
        uint8_t days = 0;
        Day day[5];
    } w;

    // ---- graph: one line over time (a station's water level) with dashed reference lines (T100) ----
    struct Series {
        static constexpr int kMax = 60;
        uint8_t n = 0;
        float v[kMax];
        float ref[3] = {NAN, NAN, NAN};   // bank / warning / critical level (NAN = none)
        char from[17] = "", to[17] = "";  // "2026-10-24 00:00" .. "2026-10-25 22:30"
        char unit[16] = "";               // "ม.รทก."
        uint16_t color = 0;               // line colour (0 = accent)
    } g;

    // ---- candles (market_chart, T142): the last bars + EMA20 / EMA50 + support / resistance ----
    struct Chart {
        static constexpr int kMax = 60;
        uint8_t n = 0;
        float o[kMax], h[kMax], l[kMax], c[kMax];
        float ema20[kMax], ema50[kMax];  // NAN = not enough history yet
        float support[2] = {NAN, NAN}, resistance[2] = {NAN, NAN};
        uint32_t from = 0, to = 0;       // first / last bar (unix)
        bool intraday = false;           // the time labels show the hour
        // SMC (T143): order block / FVG boxes from bar `from` to the right edge, behind the candles
        struct Zone {
            float top = NAN, bottom = NAN;
            uint8_t from = 0;
            bool bull = true, ob = true;  // demand / supply; order block / fair value gap
        } zone[4];
        bool smc = false;                // legend: the boxes instead of the EMAs
    } k;

    // ---- rows: oil / quotes / news / bars (value, extra = value text, color) ----
    struct Row {
        char name[180];   // product / instrument / headline (~60 Thai characters)
        char extra[32];   // symbol, source, currency ...
        float value = 0;  // price
        float change = 0, changePct = 0;
        float next = 0;   // oil: tomorrow's price (0 = unknown)
        float high = 0, low = 0, open = 0;
        float rsi = -1, rating = -9;  // rating: TradingView Recommend.All (-1..1), -9 = none
        float perf[4] = {0, 0, 0, 0};  // 1W, 1M, 3M, 1Y %
        bool hasPerf = false;
        uint16_t color = 0;            // table / analysis: colour of `extra` (0 = default)
    };
    static constexpr int kMaxRows = 8;
    uint8_t rows = 0;
    Row row[kMaxRows];
};

class CardScreen : public Screen {
public:
    void begin();

    // ---- any task ----
    /** T210: a card that comes within kBatchMs of the last one (several tools in one answer) waits in a queue. */
    void show(const CardData& d, uint32_t holdMs = 30000);
    /** T214: this card now, in place of whatever is up or waiting (a lesson's word, the drill's next sentence). */
    void replace(const CardData& d, uint32_t holdMs);
    bool hasPending() const { return _pending; }
    /**
     * T210: the assistant's words as the speaker says them (agent task, SpeechPacer): the queued card they are
     * about comes to the front (the user: what the screen showed and what was said did not match - the last
     * result's card covered the others before the first was even spoken).
     */
    void hearSpeech(const char* words);
    /** The model asked for new lookups: unless a card came in the last moment, the next one starts a new answer. */
    void newAnswer() {
        if (_lastShowAt && millis() - _lastShowAt > 4000) _lastShowAt = 0;
    }

    // ---- UI task ----
    void activate();                    // take the pending card
    bool expired(uint32_t now) const { return (int32_t)(now - _closeAt) > 0; }

    void onTouch(const TouchEvent& e) override;
    void draw(LGFX_Sprite& c) override;

private:
    SemaphoreHandle_t _lock = nullptr;
    CardData _next;
    CardData _cur;
    volatile bool _pending = false;
    uint32_t _hold = 30000;
    uint32_t _closeAt = 0;
    // T210 (like P4's T149): the cards of one answer; the one up front is `_next` (pending) or `_cur`
    static constexpr uint32_t kBatchMs = 15000;
    static constexpr int kQueue = 3;
    struct Queued {
        CardData d;
        bool shown;
    };
    Queued _queue[kQueue];
    int _qn = 0;
    uint32_t _lastShowAt = 0;
    CardData _swap;
    char _speech[384] = "";  // the words said since this batch's first card (newest kept, no spaces)
    bool _frontSpoken = false;  // the card up front was talked about (it does not come back once swapped out)
    /** How far into _speech this card was last talked about (-1 = not at all). */
    int mentionedAt(const CardData& d) const;

    void drawWeather(LGFX_Sprite& c);
    void drawOil(LGFX_Sprite& c);
    void drawQuote(LGFX_Sprite& c);
    void drawQuotes(LGFX_Sprite& c);
    void drawNews(LGFX_Sprite& c);
    void drawText(LGFX_Sprite& c);
    void drawTable(LGFX_Sprite& c);
    void drawAnalysis(LGFX_Sprite& c);
    void drawGraph(LGFX_Sprite& c);
    void drawBars(LGFX_Sprite& c);
    void drawCandles(LGFX_Sprite& c);
    void drawLesson(LGFX_Sprite& c);  // T215 (CardLesson.cpp)
    void drawLessonWord(LGFX_Sprite& c);
    void drawLessonDrill(LGFX_Sprite& c);
    void drawLessonStats(LGFX_Sprite& c);
    void drawLessonResult(LGFX_Sprite& c);
    void drawHeader(LGFX_Sprite& c);
    /** Thai-aware wrap (syllables) with the sprite's metrics; returns the y after the last line. */
    int drawWrapped(LGFX_Sprite& c, const char* text, int x, int y, int w, int maxLines, int lineH, uint16_t color);
};

extern CardScreen& gCard;  // the object lives in PSRAM (T113)

namespace wx {
/** WMO weather code -> Thai description. */
const char* describe(int code);
/** Draw a weather icon (sun / moon / clouds / rain / storm / fog / snow) centred at (cx, cy). */
void drawIcon(LGFX_Sprite& c, int cx, int cy, int size, int code, bool isDay);
}  // namespace wx
