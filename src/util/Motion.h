/**
 * @file Motion.h
 * @brief IMU gestures for the Waveshare 1.54 (T230): which way is up (auto-rotate), a shake, a pick-up
 * @see wiki/27-Waveshare-S3-LCD-1.54.md
 *
 * Pure logic (host tests: host_tests/test_motion.cpp). Fed accelerometer samples in g (sensor axes) every ~20 ms.
 *
 *  - Up: gravity (a slow low-pass of the accelerometer) along the screen's plane picks one of four quarter turns.
 *    Lying flat (|z| > 0.75 g) or tilted between two edges keeps the turn it has; a new edge has to stay down for
 *    kTurnHoldMs. The sensor's axes -> the panel's edges come from Axes (measured on the board).
 *  - Shake: kShakePeaks swings of more than kShakeG away from gravity, alternating sides, within kShakeWindowMs.
 *  - Moved: any swing over kMoveG (a pick-up, a nudge) - at most once per kMoveGapMs.
 *  - Flick (T231): a gesture of swings over kFlickG that ends (kFlickQuietMs without one) without becoming a shake.
 *    Its first jolt (the biggest sample of the first swing) is reported in fx/fy/fz - also with a shake - so the
 *    caller can tell which way the board was pushed (the music player: left = previous, right = next).
 */

#pragma once

#include <math.h>
#include <stdint.h>

namespace motion {

/** Sensor axis -> panel: the turn (0-3) whose bottom edge each axis direction points at when gravity is along it. */
struct Axes {
    uint8_t turnXPos = 1, turnXNeg = 3, turnYPos = 0, turnYNeg = 2;
};

struct Event {
    bool turned = false;  // turn() changed
    bool shake = false;
    bool moved = false;
    bool flick = false;          // T231: a short jolt (not a shake)
    float fx = 0, fy = 0, fz = 0;  // with flick / shake: the gesture's first jolt (sample minus gravity, sensor axes)
};

class Tracker {
public:
    static constexpr float kFlatZ = 0.75f;      // |z| of gravity above this = lying flat: keep the turn
    static constexpr float kEdgeRatio = 1.6f;   // the down axis must beat the other one by this much
    static constexpr float kEdgeMin = 0.5f;     // ... and carry at least this much of 1 g
    static constexpr uint32_t kTurnHoldMs = 700;
    static constexpr float kShakeG = 0.9f;
    static constexpr int kShakePeaks = 4;
    static constexpr uint32_t kShakeWindowMs = 1200;
    static constexpr uint32_t kShakeGapMs = 1500;  // one shake event per this
    static constexpr float kMoveG = 0.18f;
    static constexpr uint32_t kMoveGapMs = 1000;
    static constexpr float kFlickG = 0.8f;
    static constexpr uint32_t kFlickQuietMs = 300;
    static constexpr uint32_t kFlickGapMs = 700;  // one flick per this

    explicit Tracker(Axes axes = Axes{}) : _axes(axes) {}
    void setAxes(const Axes& a) { _axes = a; }
    void setTurn(uint8_t t) { _turn = t & 3; }
    uint8_t turn() const { return _turn; }
    float gx() const { return _g[0]; }
    float gy() const { return _g[1]; }
    float gz() const { return _g[2]; }

    Event update(float ax, float ay, float az, uint32_t now) {
        Event ev;
        if (!_init) {
            _g[0] = ax, _g[1] = ay, _g[2] = az;
            _init = true;
            _last = now;
            return ev;
        }
        const float dt = (float)(now - _last) / 1000.0f;
        _last = now;
        const float k = dt <= 0 ? 0.1f : fminf(1.0f, dt / 0.35f);  // ~0.35 s time constant
        _g[0] += (ax - _g[0]) * k;
        _g[1] += (ay - _g[1]) * k;
        _g[2] += (az - _g[2]) * k;

        // the swing: the sample minus gravity, along the strongest axis of the swing
        const float dx = ax - _g[0], dy = ay - _g[1], dz = az - _g[2];
        const float swing = sqrtf(dx * dx + dy * dy + dz * dz);
        if (swing > kMoveG && now - _movedAt >= kMoveGapMs) {
            _movedAt = now;
            ev.moved = true;
        }
        if (swing > kShakeG) {
            // the side of the swing on its biggest axis: a shake alternates
            const float ad = fabsf(dx) >= fabsf(dy) ? (fabsf(dx) >= fabsf(dz) ? dx : dz) : (fabsf(dy) >= fabsf(dz) ? dy : dz);
            const int8_t side = ad >= 0 ? 1 : -1;
            if (now - _peakAt > kShakeWindowMs) _peaks = 0;
            if (side != _side || _peaks == 0) {
                _peaks++;
                _side = side;
                if (_peaks == 1) _peakAt = now;
            }
            if (_peaks >= kShakePeaks && now - _shakeAt >= kShakeGapMs) {
                _shakeAt = now;
                _peaks = 0;
                ev.shake = true;
            }
        }

        // T231: the gesture's first jolt (which way the board was pushed), and a flick when it ends without a shake
        if (swing > kFlickG) {
            if (!_gest) {
                _gest = true;
                _gestShook = false;
                _firstOpen = true;
                _first[0] = dx, _first[1] = dy, _first[2] = dz;
                _firstBig = swing;
            } else if (_firstOpen) {
                if (dx * _first[0] + dy * _first[1] + dz * _first[2] <= 0) _firstOpen = false;  // swung back
                else if (swing > _firstBig) _first[0] = dx, _first[1] = dy, _first[2] = dz, _firstBig = swing;
            }
            _gestAt = now;
        } else if (_gest) {
            _firstOpen = false;  // the first swing is over
        }
        if (ev.shake) _gestShook = true;
        if (_gest && !ev.shake && now - _gestAt > kFlickQuietMs) {
            _gest = false;
            if (!_gestShook && now - _flickAt >= kFlickGapMs) {
                _flickAt = now;
                ev.flick = true;
            }
        }
        if (ev.flick || ev.shake) ev.fx = _first[0], ev.fy = _first[1], ev.fz = _first[2];

        // which edge is down
        const float mag = sqrtf(_g[0] * _g[0] + _g[1] * _g[1] + _g[2] * _g[2]);
        if (mag > 0.5f && fabsf(_g[2]) / mag < kFlatZ) {
            const float x = _g[0] / mag, y = _g[1] / mag;
            int cand = -1;
            if (fabsf(x) > kEdgeMin && fabsf(x) > fabsf(y) * kEdgeRatio) cand = x > 0 ? _axes.turnXPos : _axes.turnXNeg;
            if (fabsf(y) > kEdgeMin && fabsf(y) > fabsf(x) * kEdgeRatio) cand = y > 0 ? _axes.turnYPos : _axes.turnYNeg;
            if (cand >= 0 && cand != _turn) {
                if (cand != _cand) {
                    _cand = cand;
                    _candAt = now;
                } else if (now - _candAt >= kTurnHoldMs) {
                    _turn = (uint8_t)cand;
                    _cand = -1;
                    ev.turned = true;
                }
            } else {
                _cand = -1;
            }
        } else {
            _cand = -1;
        }
        return ev;
    }

private:
    Axes _axes;
    bool _init = false;
    float _g[3] = {0, 0, 1};
    uint32_t _last = 0;
    uint8_t _turn = 0;
    int _cand = -1;
    uint32_t _candAt = 0;
    uint32_t _movedAt = 0, _shakeAt = 0, _peakAt = 0;
    int _peaks = 0;
    int8_t _side = 0;
    // T231: the current gesture (flick)
    bool _gest = false, _gestShook = false, _firstOpen = false;
    float _first[3] = {0, 0, 0}, _firstBig = 0;
    uint32_t _gestAt = 0, _flickAt = 0;
};

}  // namespace motion
