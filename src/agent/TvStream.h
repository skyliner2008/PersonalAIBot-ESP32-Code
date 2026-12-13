/**
 * @file TvStream.h
 * @brief T192: the live price of the charts market_anticipation watches - ONE TradingView websocket kept open.
 * @see wiki/11-Data-Tools-and-Cards.md
 *
 * TradingView's chart websocket keeps sending after `series_completed`: a `du` with the bar still forming about once a
 * second, a `timescale_update` with the next bar the moment the last one closes, a `~h~` heartbeat every 10 s (echoed).
 * The stream holds one M1 series per watched symbol (300 bars + the live one, PSRAM) and
 *  - says when an M1 bar closed (takeClosed): the watch runs then, a second after the close, not on a minute tick;
 *  - gives the price of now (snapshot / price);
 *  - reads other timeframes over the same connection (fetch): no new TLS connect per read - a phone hotspot had
 *    its connects refused for minutes when two boards opened one every minute (T190);
 *  - watches price levels (setLevels / takeHit): a view's TP / SL, a key level - told the second it is reached.
 * Its own task (the web task is busy for seconds in a tool call; the heartbeat must be answered).
 */

#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>

#include <vector>

#include "../util/LiveWatch.h"
#include "../util/MarketMath.h"

namespace tvstream {

/** A history read over the open connection. */
struct Fetch {
    String symbol;                 // EXCHANGE:SYMBOL
    const char* resolution = "5";  // TradingView's: "1", "5", "15", "60", "240"
    uint16_t bars = 0;
    mkt::Bars out;
    bool ok = false;
    String name, err;
};

using Level = livewatch::Level;  // a price the stream watches (util/LiveWatch.h)
struct LevelHit {
    String symbol;
    Level level;
    double price = 0;   // the price that reached it
    uint32_t atMs = 0;  // millis()
};

/** A fast move: the price went `moveAtr` x the given ATR within the window. */
struct FastMove {
    String symbol;
    double from = 0, to = 0;
    uint32_t seconds = 0;
};

void begin();
/** Pause / resume the TradingView WebSocket (e.g. during OTA download to free internal RAM and Wi-Fi bandwidth). */
void setPaused(bool paused);
/** The symbols to stream (EXCHANGE:SYMBOL); an empty list closes the connection. */
void setSymbols(const std::vector<String>& symbols);
bool connected();
/** Connected and this symbol's price is no older than 30 s. */
bool live(const String& symbol);
/** The symbol's M1 bars (the newest still forming), the last price and its age. False = not live. */
bool snapshot(const String& symbol, mkt::Bars& m1, double& price, uint32_t& ageMs, String* name = nullptr);
bool price(const String& symbol, double& price, uint32_t& ageMs);
/** History over the open connection; false = not connected / busy / timed out (the caller reads it its old way). */
bool fetch(std::vector<Fetch>& reqs, uint32_t timeoutMs);
/** True once after an M1 bar of any symbol closed (the watch runs then). */
bool takeClosed();
/** Replaces the symbol's levels (reached levels are dropped: each is told once). */
void setLevels(const String& symbol, const std::vector<Level>& levels);
bool takeHit(LevelHit& out);
/** A move of `distance` (price units, 0 = off) within `windowSec` is told once, then not again for `quietSec`. */
void setFastMove(const String& symbol, double distance, uint32_t windowSec, uint32_t quietSec);
bool takeFastMove(FastMove& out);
/** For the console (`stream`). */
void describe(JsonObject o);

}  // namespace tvstream
