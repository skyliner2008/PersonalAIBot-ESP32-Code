/**
 * @file WaveOrb.h
 * @brief Sound-wave face for the Waveshare 1.54 (T230): a mic hub with a burst of light and two waves
 * @see wiki/27-Waveshare-S3-LCD-1.54.md
 *
 * Original drawing (no third-party animation code), one style only (the user's reference picture, 2026-11-21):
 *
 *   - a dark round hub in the middle with a glowing ring and a microphone (a tap on it turns the mic on / off;
 *     off = grey with a red slash)
 *   - a burst of short rays around the hub
 *   - flowing waves out to both edges: cyan on the left, magenta on the right
 *   - behind it all a dim nebula (teal clouds left, violet / magenta right) with twinkling stars
 *
 * The left side moves with the person (the mic while listening), the right side with the assistant (its voice while
 * it speaks): whoever talks, their side swells. Idle = a slow breath, thinking = a comet circling the hub, connecting
 * = turning dashes, asleep = dim, error = red. A tap ("kick") bounces it; the IMU's tilt shifts it a few pixels.
 */

#pragma once

#include <LovyanGFX.hpp>
#include <stdint.h>

class WaveOrb {
public:
    enum class Mode : uint8_t { Idle, Listening, Thinking, Speaking, Sleeping, Connecting, Error };
    static constexpr int kHubR = 34;  // the hub's radius (px, before the kick)

    void setMode(Mode m) { _mode = m; }
    /** 0..1 how loud each side is right now: the person (mic, left) and the assistant (its voice, right). */
    void setLevels(float user, float ai) {
        _targetUser = user < 0 ? 0 : (user > 1 ? 1 : user);
        _targetAi = ai < 0 ? 0 : (ai > 1 ? 1 : ai);
    }
    void setTilt(float x, float y) {
        _tiltX = x;
        _tiltY = y;
    }
    /** Where the hub sits, animated with a spring. */
    void setPlace(float cx, float cy) {
        _cx.target = cx;
        _cy.target = cy;
    }
    /** The hub's centre on screen now (for the tap test). */
    float hubX() const { return _cx.x + _tx; }
    float hubY() const { return _cy.x + _ty; }
    void kick(float strength = 1.0f) { _pop.v += 2.6f * strength; }
    /** The mic is off: the mic shows a red slash, everything goes grey and dim. */
    void setMuted(bool m) { _muted = m; }

    void update(uint32_t nowMs, float dt);
    void draw(LGFX_Sprite& c);

private:
    struct Spring {
        float x = 0, v = 0, target = 0;
        void step(float dt, float k, float d) {
            const float a = k * (target - x) - d * v;
            v += a * dt;
            x += v * dt;
        }
    };

    Mode _mode = Mode::Idle;
    float _targetUser = 0, _targetAi = 0, _user = 0, _ai = 0;  // the smoothed levels
    float _eL = 0, _eR = 0;                                    // each side's energy (level + the state's breath)
    // the motion's own clocks: slow while quiet, fast while a voice moves them (the user: calm waves at rest)
    float _phL = 0, _phR = 0, _phB = 0, _phP = 0;
    float _time = 0, _tiltX = 0, _tiltY = 0, _tx = 0, _ty = 0;
    Spring _cx{120, 0, 120}, _cy{120, 0, 120}, _pop;
    bool _placed = false;
    float _modeMix = 0;  // 0..1 toward the state's tint (thinking violet / error red)
    float _tint[3] = {0, 0, 0};
    float _dim = 1;
    bool _muted = false;
    float _muteMix = 0;  // 0..1 toward grey

    // the nebula behind everything (the user: "not plain black - a nebula"): made once, copied in every frame
    uint16_t* _bg = nullptr;  // 240x240, byte-swapped like the sprite's buffer, in PSRAM
    bool _bgFailed = false;
    void makeBackground(int W, int H);
    void drawBackground(LGFX_Sprite& c);

    /** The colour at u (0 = the left edge, cyan .. 1 = the right edge, magenta) at a brightness (>1 toward white). */
    uint16_t shade(float u, float bright) const;
    void drawWaves(LGFX_Sprite& c, float cx, float cy);
    void drawBurst(LGFX_Sprite& c, float cx, float cy, float hubR);
    void drawHub(LGFX_Sprite& c, float cx, float cy, float hubR);
    void drawOverlay(LGFX_Sprite& c, float cx, float cy, float hubR);
};
