/**
 * @file AnticStats.h
 * @brief T188: the market anticipation dashboard - counts over antic_views.json for a chosen period.
 *
 * Pure (no Arduino), shared by the bell's history screen and host_tests. A view's status follows
 * wake::ViewStatus: 0 Open, 1 TP, 2 SL, 3 Expired (48 bars, no TP/SL), 4 Closed (no levels, measured in ATR).
 * Only a NOTIFY with a side, an SL and a TP is a trade ("ไม้"): win = TP, loss = SL, P/L = the R of TP / SL / Expired.
 */
#pragma once

#include <stdint.h>

namespace anticstats {

enum Period : uint8_t { Today = 0, Days7, Days30, All, kPeriodCount };

inline const char* periodLabel(uint8_t p) {
    switch (p) {
        case Today: return "วันนี้";
        case Days7: return "7 วัน";
        case Days30: return "30 วัน";
        default: return "ทั้งหมด";
    }
}

/** The first second counted: today = local midnight (local = UTC + utcOffset); 0 = everything kept. */
inline uint32_t periodStart(uint8_t p, uint32_t now, int32_t utcOffset) {
    switch (p) {
        case Today: {
            const int64_t local = (int64_t)now + utcOffset;
            return (uint32_t)(local / 86400 * 86400 - utcOffset);
        }
        case Days7: return now > 7u * 86400u ? now - 7u * 86400u : 0;
        case Days30: return now > 30u * 86400u ? now - 30u * 86400u : 0;
        default: return 0;
    }
}

inline bool tradable(bool notify, int8_t bias, double price, double sl, double tp) {
    const double risk = price > sl ? price - sl : sl - price;
    return notify && bias && sl > 0 && tp > 0 && risk > 0;
}

struct Tally {
    int total = 0;    // AI answers in the period
    int skip = 0;     // SKIP
    int notify = 0;   // NOTIFY
    int trades = 0;   // NOTIFY with a side + SL + TP
    int win = 0;      // hit TP
    int sl = 0;       // hit SL
    int expired = 0;  // 48 bars, neither
    int open = 0;     // still followed on the chart
    double sumR = 0;  // P/L of the finished trades, in R (1R = the distance to the SL)
    int finished() const { return win + sl + expired; }
    /** Percent of the trades that hit TP or SL which hit TP; -1 = none yet. */
    int winRatePct() const { return win + sl ? (int)((win * 100 + (win + sl) / 2) / (win + sl)) : -1; }
};

inline void add(Tally& t, bool notify, bool isTrade, uint8_t status, double r) {
    t.total++;
    if (!notify) {
        t.skip++;
        return;
    }
    t.notify++;
    if (!isTrade) return;
    t.trades++;
    switch (status) {
        case 0: t.open++; break;
        case 1: t.win++, t.sumR += r; break;
        case 2: t.sl++, t.sumR += r; break;
        case 3: t.expired++, t.sumR += r; break;
        default: break;
    }
}

}  // namespace anticstats
