/**
 * @file test_motion.cpp
 * @brief T230: the Waveshare 1.54's IMU gestures (util/Motion.h) - auto-rotate, shake, pick-up
 */

#include <math.h>

#include "test_framework.h"
#include "util/Motion.h"

namespace {

/** Feed a steady gravity vector for `ms` (20 ms steps); returns the events seen. */
motion::Event hold(motion::Tracker& t, float x, float y, float z, uint32_t& now, uint32_t ms) {
    motion::Event all;
    for (uint32_t e = 0; e < ms; e += 20) {
        now += 20;
        const motion::Event ev = t.update(x, y, z, now);
        all.turned |= ev.turned;
        all.shake |= ev.shake;
        all.moved |= ev.moved;
    }
    return all;
}

}  // namespace

TEST(motion_turns_with_the_edge_down) {
    motion::Tracker t;
    uint32_t now = 1000;
    hold(t, 0, 1, 0, now, 2000);  // standing on edge +y: turn 0 already
    CHECK(t.turn() == 0);
    CHECK(hold(t, 1, 0, 0, now, 1500).turned);  // on +x
    CHECK(t.turn() == 1);
    hold(t, 0, -1, 0, now, 1500);
    CHECK(t.turn() == 2);
    hold(t, -1, 0, 0, now, 1500);
    CHECK(t.turn() == 3);
}

TEST(motion_flat_or_between_edges_keeps_the_turn) {
    motion::Tracker t;
    uint32_t now = 1000;
    hold(t, 1, 0, 0, now, 2000);
    CHECK(t.turn() == 1);
    CHECK(!hold(t, 0.05f, 0.1f, 0.99f, now, 3000).turned);  // laid flat on the desk
    CHECK(t.turn() == 1);
    CHECK(!hold(t, 0.62f, 0.62f, 0.2f, now, 3000).turned);  // a corner down: no edge wins
    CHECK(t.turn() == 1);
}

TEST(motion_a_quick_tip_does_not_turn) {
    motion::Tracker t;
    uint32_t now = 1000;
    hold(t, 0, 1, 0, now, 2000);
    CHECK(!hold(t, 1, 0, 0, now, 300).turned);  // tipped for 0.3 s, back again
    hold(t, 0, 1, 0, now, 1500);
    CHECK(t.turn() == 0);
}

TEST(motion_shake_and_pick_up) {
    motion::Tracker t;
    uint32_t now = 1000;
    hold(t, 0, 0, 1, now, 2000);
    // a pick-up: one swing of ~0.3 g
    motion::Event ev = t.update(0.3f, 0, 1.0f, now += 20);
    CHECK(ev.moved);
    CHECK(!ev.shake);
    hold(t, 0, 0, 1, now, 2000);
    // a shake: +-1.5 g along x, 8 swings in 0.32 s
    bool shake = false;
    for (int i = 0; i < 8; i++) shake |= t.update(i % 2 ? -1.5f : 1.5f, 0, 1.0f, now += 40).shake;
    CHECK(shake);
    // resting on the desk: nothing
    const motion::Event still = hold(t, 0.01f, -0.01f, 1.0f, now, 3000);
    CHECK(!still.moved && !still.shake && !still.turned && !still.flick);
}

namespace {
/** One flick along x (sign = the push), lying flat: the push, the stop, then still; returns the flick seen. */
motion::Event flickX(motion::Tracker& t, float sign, uint32_t& now) {
    motion::Event got;
    const float samples[] = {0.6f, 1.3f, 1.6f, 0.9f, -1.1f, -1.4f, -0.5f};  // push, then the hand stops it
    for (float s : samples) {
        const motion::Event ev = t.update(sign * s, 0, 1.0f, now += 20);
        if (ev.flick) got = ev;
    }
    for (int i = 0; i < 30; i++) {
        const motion::Event ev = t.update(0, 0, 1.0f, now += 20);
        if (ev.flick) got = ev;
    }
    return got;
}
}  // namespace

TEST(motion_flick_reports_the_first_push) {
    motion::Tracker t;
    uint32_t now = 1000;
    hold(t, 0, 0, 1, now, 2000);
    motion::Event ev = flickX(t, 1, now);
    CHECK(ev.flick);
    CHECK(!ev.shake);
    CHECK(ev.fx > 1.0f);  // the biggest sample of the first swing, not the stop
    CHECK(fabsf(ev.fy) < 0.2f);
    hold(t, 0, 0, 1, now, 1000);
    ev = flickX(t, -1, now);
    CHECK(ev.flick);
    CHECK(ev.fx < -1.0f);
}

TEST(motion_a_shake_is_not_a_flick) {
    motion::Tracker t;
    uint32_t now = 1000;
    hold(t, 0, 0, 1, now, 2000);
    bool shake = false, flick = false;
    float fx = 0;
    for (int i = 0; i < 8; i++) {
        const motion::Event ev = t.update(i % 2 ? 1.5f : -1.5f, 0, 1.0f, now += 40);  // starts to the -x side
        shake |= ev.shake;
        if (ev.shake) fx = ev.fx;
    }
    flick = hold(t, 0, 0, 1, now, 1000).flick;
    CHECK(shake);
    CHECK(!flick);
    CHECK(fx < 0);  // the shake's direction = its first swing
}

TEST(motion_gentle_moves_are_not_flicks) {
    motion::Tracker t;
    uint32_t now = 1000;
    hold(t, 0, 0, 1, now, 2000);
    bool flick = false;
    for (int i = 0; i < 10; i++) flick |= t.update(0.4f, 0, 1.0f, now += 20).flick;  // a slow 0.4 g push
    flick |= hold(t, 0, 0, 1, now, 1000).flick;
    CHECK(!flick);
}
