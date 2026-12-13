/**
 * @file test_patterns.cpp
 * @brief market_chart view "patterns" of the ESP32-P4 firmware (T160): swing points, harmonic XABCD (complete and
 *        forming), the Elliott wave count, the deep suite (firmware-p4/src/util/PatternMath.h)
 */

#include <math.h>

#include "util/PatternMath.h"
#include "test_framework.h"

namespace {

/** Bars walking in straight lines through the given points, `steps` bars per leg, a little range on each. */
mkt::Bars path(std::initializer_list<double> pts, int steps = 12, double vol = 1000) {
    mkt::Bars b;
    std::vector<double> p(pts);
    uint32_t t = 1790000000u;
    for (size_t k = 1; k < p.size(); k++) {
        for (int s = 0; s < steps; s++) {
            const double c = p[k - 1] + (p[k] - p[k - 1]) * (s + 1) / steps;
            const double o = p[k - 1] + (p[k] - p[k - 1]) * s / steps;
            mkt::Bar x;
            x.t = t += 3600;
            x.o = o, x.c = c;
            x.h = std::max(o, c) + 0.15, x.l = std::min(o, c) - 0.15, x.v = vol;
            b.push_back(x);
        }
    }
    return b;
}

}  // namespace

TEST(patterns_zigzag_alternates) {
    const mkt::Bars b = path({100, 120, 110, 130, 115, 140});
    std::vector<pat::Pivot> pv;
    pat::zigzag(b, 2.0, pv);
    CHECK(pv.size() >= 5);
    for (size_t i = 1; i < pv.size(); i++) CHECK(pv[i].high != pv[i - 1].high);  // high, low, high ...
    CHECK(!pv[0].high && fabs(pv[0].price - 100) < 1);
    CHECK(pv.back().high && fabs(pv.back().price - 140) < 1);  // the leg still running
}

TEST(patterns_harmonic_gartley_complete) {
    // X 100, A 200 (XA 100), B 138.2 (AB 0.618), C 176.4 (BC 0.618 AB), D 121.4 (AD 0.786 XA): a bullish Gartley
    const mkt::Bars b = path({120, 100, 200, 138.2, 176.4, 121.4}, 14);  // (from 120: X is a turn, a pivot)
    std::vector<pat::Pivot> pv;
    pat::zigzag(b, 2.0, pv);
    const pat::Harmonic h = pat::harmonic(b, pv);
    CHECK(h.found && h.complete);
    CHECK(std::string(h.name) == "Gartley");
    CHECK(h.bullish);
    CHECK(fabs(h.d - 121.4) < 1.5);
    CHECK(h.przLow <= 121.4 + 1.5 && h.przHigh >= 121.4 - 1.5);
}

TEST(patterns_harmonic_forming_gives_a_zone) {
    // X A B C of a Gartley, D not yet: the zone where it would complete sits near A - 0.786 XA = 121.4
    const mkt::Bars b = path({120, 100, 200, 138.2, 176.4}, 14);
    std::vector<pat::Pivot> pv;
    pat::zigzag(b, 2.0, pv);
    const pat::Harmonic h = pat::harmonic(b, pv);
    CHECK(h.found && !h.complete);
    CHECK(h.bullish);  // C is a high: D will be a low
    CHECK(h.przLow < 140 && h.przHigh > 100);
    const mkt::Bars none = path({100, 101, 100, 101});
    pat::zigzag(none, 2.0, pv);
    CHECK(!pat::harmonic(none, pv).found);
}

TEST(patterns_elliott_counts_the_waves) {
    // an up move from 100: 1 to 120, 2 to 110, 3 to 145, 4 to 132, 5 running to 160 (big legs: a trend, ADX high)
    const mkt::Bars b = path({130, 100, 120, 110, 145, 132, 160}, 14);
    std::vector<pat::Pivot> pv;
    pat::zigzag(b, 2.0, pv);
    const pat::Elliott e = pat::elliott(b, pv);
    CHECK(e.up);
    CHECK(e.stage == pat::Stage::Impulse);
    CHECK_EQ(e.wave, 5);
    // stopped in wave 4: a correction, with how much of wave 3 it gave back
    const mkt::Bars c = path({130, 100, 120, 110, 145, 132}, 14);
    pat::zigzag(c, 2.0, pv);
    const pat::Elliott e4 = pat::elliott(c, pv);
    CHECK(e4.stage == pat::Stage::Corrective);
    CHECK_EQ(e4.wave, 4);
    CHECK(e4.retrace > 0.2 && e4.retrace < 0.6);
}

TEST(patterns_deep_suite) {
    // a strong steady climb: trend up, buying flow (closes at the highs), a positive score
    mkt::Bars up;
    uint32_t t = 1790000000u;
    for (int i = 0; i < 260; i++) {
        mkt::Bar x;
        x.t = t += 3600;
        x.o = 100 + i * 0.5, x.c = x.o + 0.45, x.h = x.c + 0.02, x.l = x.o - 0.1, x.v = 1000;
        up.push_back(x);
    }
    std::vector<pat::Pivot> pv;
    pat::zigzag(up, 2.0, pv);
    const pat::Deep d = pat::deep(up, pv);
    CHECK(d.delta > 0.5);
    CHECK(d.trend >= 1);
    CHECK(d.score > 30);
    // a flat, tight market: the squeeze is on
    mkt::Bars flat;
    for (int i = 0; i < 260; i++) {
        mkt::Bar x;
        x.t = t += 3600;
        const double c = 100 + ((i % 2) ? 0.02 : -0.02);
        x.o = 100, x.c = c, x.h = 100.8, x.l = 99.2, x.v = 1000;
        flat.push_back(x);
    }
    pat::zigzag(flat, 2.0, pv);
    CHECK(pat::deep(flat, pv).squeezeOn);
}
