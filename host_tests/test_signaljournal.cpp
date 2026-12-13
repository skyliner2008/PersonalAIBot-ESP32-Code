/**
 * @file test_signaljournal.cpp
 * @brief market_signals stats (T160): signals replayed on the candles after them (firmware-p4/src/util/SignalJournal.h)
 */

#include <math.h>

#include "util/SignalJournal.h"
#include "test_framework.h"

namespace {

mkt::Bars bars(std::initializer_list<double> closes, uint32_t t0 = 1790000000u) {
    mkt::Bars b;
    uint32_t t = t0;
    for (double c : closes) {
        mkt::Bar x;
        x.t = t += 3600;
        x.o = c, x.c = c, x.h = c + 0.5, x.l = c - 0.5;
        b.push_back(x);
    }
    return b;
}

}  // namespace

TEST(journal_win_loss_open) {
    const journal::Config cfg;  // stop 1.5 ATR, target 2 ATR
    const uint32_t t = 1790000000u + 3600;  // the first bar's time: the signal, the replay starts after it
    // buy at 100, ATR 2: stop 97, target 104 - the price climbs to 105
    const mkt::Bars up = bars({100, 101, 102, 103, 104, 105});
    journal::Outcome o = journal::evaluate(up, t, +1, 100, 2, cfg);
    CHECK(o.result == journal::Result::Win);
    CHECK(fabs(o.r - 2.0 / 1.5) < 1e-9);
    CHECK_EQ(o.bars, 4);  // after the signal bar: 101, 102, 103 (high 103.5), 104 (high 104.5 >= 104) = the 4th
    // the same buy, the price falls: the stop first
    const mkt::Bars down = bars({100, 99, 98, 97, 96});
    o = journal::evaluate(down, t, +1, 100, 2, cfg);
    CHECK(o.result == journal::Result::Loss);
    CHECK_EQ(o.r, -1.0);
    // a sell on the falling one wins
    CHECK(journal::evaluate(down, t, -1, 100, 2, cfg).result == journal::Result::Win);
    // nothing reached yet: open, with the move so far in R
    const mkt::Bars flat = bars({100, 100.5, 101});
    o = journal::evaluate(flat, t, +1, 100, 2, cfg);
    CHECK(o.result == journal::Result::Open);
    CHECK(o.r > 0 && o.r < 1);
    // no ATR / no direction: nothing to say
    CHECK(journal::evaluate(flat, t, +1, 100, 0, cfg).result == journal::Result::NoData);
}

TEST(journal_both_in_one_bar_is_the_stop) {
    journal::Config cfg;
    cfg.slAtr = 1, cfg.tpAtr = 1;
    mkt::Bars b = bars({100, 100});
    b[1].h = 103, b[1].l = 97;  // one wide bar through both levels (ATR 2: 98 / 102)
    CHECK(journal::evaluate(b, b[0].t, +1, 100, 2, cfg).result == journal::Result::Loss);
}

TEST(journal_stats_and_config) {
    journal::Stats s;
    journal::Outcome w, l, o;
    w.result = journal::Result::Win, w.r = 2;
    l.result = journal::Result::Loss, l.r = -1;
    o.result = journal::Result::Open;
    s.add(w), s.add(w), s.add(l), s.add(o);
    CHECK_EQ(s.total, 4);
    CHECK(fabs(s.winRate() - 200.0 / 3) < 1e-9);
    CHECK(fabs(s.avgR() - 1.0) < 1e-9);
    journal::Config c;
    c.slAtr = 0, c.tpAtr = 99, c.minConsensus = 7, c.checkMinutes = 1;
    c = journal::clampConfig(c);
    CHECK(c.slAtr == 0.3 && c.tpAtr == 20 && c.minConsensus == 2 && c.checkMinutes == 5);
}
