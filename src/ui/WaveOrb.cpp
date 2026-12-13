/**
 * @file WaveOrb.cpp
 * @brief The Waveshare 1.54's sound-wave face (T230) - see WaveOrb.h
 */

#include "WaveOrb.h"

#include <esp_heap_caps.h>
#include <math.h>
#include <string.h>

namespace {
constexpr float kPi = 3.14159265f;
constexpr float kTau = 6.2831853f;

inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

void unpack(uint16_t c, float& r, float& g, float& b) {
    r = ((c >> 11) & 31) / 31.0f;
    g = ((c >> 5) & 63) / 63.0f;
    b = (c & 31) / 31.0f;
}

uint16_t pack(float r, float g, float b) {
    return (uint16_t)(((int)(clamp01(r) * 31 + 0.5f) << 11) | ((int)(clamp01(g) * 63 + 0.5f) << 5) |
                      (int)(clamp01(b) * 31 + 0.5f));
}

// the gradient across the face: the person's cyan on the left, violet in the middle, the assistant's magenta right
struct Stop {
    float u, r, g, b;
};
// (the user, T230: "paler than the picture" - full saturation, no grey mixed in)
constexpr Stop kGrad[] = {{0.00f, 0.00f, 1.00f, 1.00f},
                          {0.30f, 0.00f, 0.72f, 1.00f},
                          {0.50f, 0.50f, 0.22f, 1.00f},
                          {0.70f, 1.00f, 0.08f, 0.90f},
                          {1.00f, 1.00f, 0.00f, 0.60f}};

void gradient(float u, float& r, float& g, float& b) {
    u = clamp01(u);
    int k = 0;
    while (k < (int)(sizeof(kGrad) / sizeof(kGrad[0])) - 2 && u > kGrad[k + 1].u) k++;
    const Stop &p = kGrad[k], &q = kGrad[k + 1];
    const float f = (u - p.u) / (q.u - p.u);
    r = p.r + (q.r - p.r) * f;
    g = p.g + (q.g - p.g) * f;
    b = p.b + (q.b - p.b) * f;
}
}  // namespace

// T230 profiling (console "uistat"): the waves, the burst + hub, the whole draw
uint32_t gOrbProfUs[3] = {0, 0, 0};

namespace {
/**
 * T230: an anti-aliased line of half-width r from (x0, y0) to (x1, y1), straight into the sprite's buffer. Walks the
 * line's long axis and covers the band across it with fractional coverage at both edges - only the pixels the line
 * touches (LovyanGFX's drawWideLine measures the distance of every pixel of the bounding box: 0.2 ms a segment).
 * Round-ish ends come from the neighbour segments of a polyline.
 */
void band(LGFX_Sprite& c, float x0, float y0, float x1, float y1, float r, uint16_t color) {
    uint16_t* buf = (uint16_t*)c.getBuffer();
    const int W = c.width(), H = c.height();
    // a line far off the canvas (or NaN) is skipped, not walked pixel by pixel (T230: a runaway spring once sent the
    // rays thousands of pixels out)
    constexpr float kLim = 2048.0f;
    if (!(fabsf(x0) < kLim && fabsf(y0) < kLim && fabsf(x1) < kLim && fabsf(y1) < kLim && r < 16.0f)) return;
    const int cr = color >> 11, cg = (color >> 5) & 63, cb = color & 31;
    const bool steep = fabsf(y1 - y0) > fabsf(x1 - x0);
    if (steep) {
        float t = x0; x0 = y0; y0 = t;
        t = x1; x1 = y1; y1 = t;
    }
    if (x0 > x1) {
        float t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
    }
    const float dx = x1 - x0, m = dx > 1e-3f ? (y1 - y0) / dx : 0.0f;
    const float half = r * sqrtf(1.0f + m * m);  // the band across the long axis, as wide as the line is thick
    auto plot = [&](int x, int y, float cov) {
        if (steep) { const int t = x; x = y; y = t; }
        if ((unsigned)x >= (unsigned)W || (unsigned)y >= (unsigned)H || cov <= 0.02f) return;
        uint16_t& px = buf[y * W + x];
        const uint16_t v = (uint16_t)((px >> 8) | (px << 8));
        const int a = (int)(cov * 256.0f);
        const int dr = v >> 11, dg = (v >> 5) & 63, db = v & 31;
        const uint16_t o = (uint16_t)(((dr + (((cr - dr) * a) >> 8)) << 11) | ((dg + (((cg - dg) * a) >> 8)) << 5) |
                                      (db + (((cb - db) * a) >> 8)));
        px = (uint16_t)((o >> 8) | (o << 8));
    };
    const int xs = (int)floorf(x0 + 0.5f), xe = (int)floorf(x1 + 0.5f);
    for (int x = xs; x <= xe; x++) {
        const float cy = y0 + m * ((float)x - x0);
        const float lo = cy - half, hi = cy + half;
        for (int y = (int)floorf(lo); y <= (int)floorf(hi); y++) {
            const float cov = fminf(hi, (float)y + 1.0f) - fmaxf(lo, (float)y);
            plot(x, y, cov > 1.0f ? 1.0f : cov);
        }
    }
}
}  // namespace

uint16_t WaveOrb::shade(float u, float bright) const {
    float c[3];
    gradient(u, c[0], c[1], c[2]);
    const float m = _modeMix * (_mode == Mode::Error ? 0.85f : 0.55f);
    for (int k = 0; k < 3; k++) c[k] = (c[k] + (_tint[k] - c[k]) * m) * _dim;
    if (_muteMix > 0.01f) {  // the mic off: grey, a little darker
        const float y = (0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]) * 0.75f;
        for (int k = 0; k < 3; k++) c[k] += (y - c[k]) * _muteMix * 0.9f;
    }
    // T230: this panel shows dark shades far brighter than they are: the dim part of the curve is pressed down
    if (bright < 1.0f) bright = bright > 0 ? powf(bright, 1.8f) : 0.0f;
    if (bright <= 1.0f) return pack(c[0] * bright, c[1] * bright, c[2] * bright);
    const float w = clamp01(bright - 1.0f);  // above 1: toward white
    return pack(c[0] + (1 - c[0]) * w, c[1] + (1 - c[1]) * w, c[2] + (1 - c[2]) * w);
}

void WaveOrb::update(uint32_t nowMs, float dt) {
    (void)nowMs;
    if (dt <= 0 || dt > 0.25f) dt = 0.033f;
    _time += dt;
    const float t = _time;
    if (!_placed) {
        _cx.x = _cx.target;
        _cy.x = _cy.target;
        _placed = true;
    }
    // T230: the springs in steps of at most 1/60 s - one step of a slow frame (0.15 s and more, while the AI spoke)
    // made the stiff "pop" spring (k 170) unstable: it swung wider each frame, the hub and the rays grew far off the
    // screen, the frame took longer (400 ms) and the next step swung wider still - the user saw the waves freeze
    _pop.target = 0;
    for (float left = dt; left > 1e-4f;) {
        const float h = fminf(left, 1.0f / 60.0f);
        _cx.step(h, 60, 13);
        _cy.step(h, 60, 13);
        _pop.step(h, 170, 11);
        left -= h;
    }
    if (_pop.x > 1.5f || _pop.x < -1.5f) {  // (a bounce is ~0.3 at most - never let it run away)
        _pop.x = _pop.x > 0 ? 1.5f : -1.5f;
        _pop.v = 0;
    }

    // the voices: fast attack, slower release
    const float ka = 1 - expf(-dt / 0.035f), kr = 1 - expf(-dt / 0.16f);
    _user += (_targetUser - _user) * (_targetUser > _user ? ka : kr);
    _ai += (_targetAi - _ai) * (_targetAi > _ai ? ka : kr);

    float base;
    switch (_mode) {
        case Mode::Listening:
        case Mode::Speaking: base = 0.09f; break;
        case Mode::Thinking: base = 0.08f + 0.03f * sinf(t * 3.0f); break;
        case Mode::Connecting: base = 0.05f; break;
        case Mode::Sleeping: base = 0.03f + 0.02f * sinf(t * 0.8f); break;
        case Mode::Error: base = 0.06f; break;
        default: base = 0.07f + 0.04f * sinf(t * 1.6f); break;
    }
    // the person's side (left) swells while they talk, the assistant's (right) while it speaks
    const float eL = base + (_mode == Mode::Listening ? _user * 0.95f : 0.0f);
    const float eR = base + (_mode == Mode::Speaking ? _ai * 1.0f : 0.0f);
    const float ke = 1 - expf(-dt / 0.06f);
    _eL += (eL - _eL) * ke;
    _eR += (eR - _eR) * ke;
    // how much a voice moves each side above the resting breath: 0 at rest -> slow drift, 1 -> fast
    const float aL = clamp01((_eL - 0.11f) * 3.0f), aR = clamp01((_eR - 0.11f) * 3.0f), aB = fmaxf(aL, aR);
    // (at most ~4.5 rad/s: the panel draws ~12 frames a second, a faster wave seems to run backwards - the user saw the
    // waves come back toward the middle)
    _phL += dt * (0.45f + 4.0f * aL);
    _phR += dt * (0.45f + 4.0f * aR);
    _phB += dt * (0.22f + 0.9f * aB);
    _phP += dt * (0.12f + 0.6f * aB);
    // wrap the clocks where every rate that uses them makes whole turns (keeps sinf precise, no jump):
    // waves 4 pi (the twist turns at half the rate), burst 5.1 / 2.7 / 1.3 x 20 pi, particles fmod 1
    constexpr float kWaveWrap = 4.0f * kPi, kBurstWrap = 20.0f * kPi;
    if (_phL > kWaveWrap) _phL -= kWaveWrap;
    if (_phR > kWaveWrap) _phR -= kWaveWrap;
    if (_phB > kBurstWrap) _phB -= kBurstWrap;
    if (_phP > 1.0f) _phP -= 1.0f;

    // the state's tint, the dimming, the grey of the mic off
    const bool tinted = _mode == Mode::Thinking || _mode == Mode::Error;
    _modeMix += ((tinted ? 1.0f : 0.0f) - _modeMix) * (1 - expf(-dt / 0.3f));
    unpack(_mode == Mode::Error ? 0xF904 : 0xA01F, _tint[0], _tint[1], _tint[2]);  // soft red / violet
    const float dim = _mode == Mode::Sleeping ? 0.38f : (_mode == Mode::Connecting ? 0.6f : 1.0f);
    _dim += (dim - _dim) * (1 - expf(-dt / 0.3f));
    _muteMix += ((_muted ? 1.0f : 0.0f) - _muteMix) * (1 - expf(-dt / 0.25f));

    const float kt = 1 - expf(-dt / 0.25f);
    _tx += (_tiltX * 7.0f - _tx) * kt;
    _ty += (_tiltY * 7.0f - _ty) * kt;
}

namespace {
// value noise for the nebula (made once at the first frame)
inline float hash01(int x, int y, uint32_t seed) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return (h & 0xFFFF) / 65535.0f;
}

float vnoise(float x, float y, uint32_t seed) {
    const int xi = (int)floorf(x), yi = (int)floorf(y);
    const float fx = x - xi, fy = y - yi;
    const float ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
    const float a = hash01(xi, yi, seed), b = hash01(xi + 1, yi, seed);
    const float c = hash01(xi, yi + 1, seed), d = hash01(xi + 1, yi + 1, seed);
    return a + (b - a) * ux + (c - a) * uy + (a - b - c + d) * ux * uy;
}

float fbm(float x, float y, uint32_t seed) {
    float s = 0, amp = 0.5f;
    for (int o = 0; o < 5; o++) {
        s += amp * vnoise(x, y, seed + o * 17);
        x = x * 2.03f + 7.1f;
        y = y * 2.03f + 3.7f;
        amp *= 0.5f;
    }
    return s / 0.96875f;
}

inline float smooth(float a, float b, float v) {
    const float t = clamp01((v - a) / (b - a));
    return t * t * (3 - 2 * t);
}

inline uint16_t swap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
}  // namespace

void WaveOrb::makeBackground(int W, int H) {
    _bg = (uint16_t*)heap_caps_malloc((size_t)W * H * 2, MALLOC_CAP_SPIRAM);
    if (!_bg) {
        _bgFailed = true;
        return;
    }
    // Evaluate the slow domain-warped nebula at half resolution (120x120) and bilinearly upscale to 240x240:
    // ~4x faster boot (~0.6 s vs 2.4 s) with identically smooth clouds; stars are plotted at full resolution below.
    const int gw = (W + 1) / 2, gh = (H + 1) / 2;
    uint8_t* grid = (uint8_t*)heap_caps_malloc((size_t)gw * gh * 3, MALLOC_CAP_SPIRAM);
    // three cloud colours across the face, like the waves: teal-blue left, deep violet middle, magenta right
    static const float kL[3] = {0.05f, 0.42f, 0.78f}, kM[3] = {0.34f, 0.10f, 0.62f}, kR[3] = {0.80f, 0.08f, 0.55f};
    auto evalPixel = [&](int x, int y, float& r, float& g, float& bl) {
        // domain-warped clouds: wisps instead of round blobs
        const float q = fbm(x / 90.0f + 3.1f, y / 90.0f, 2);
        const float d = fbm(x / 58.0f + 1.9f * q, y / 58.0f + 1.6f * q, 1);
        const float hn = fbm(x / 110.0f, y / 110.0f + 5.0f, 3);
        const float u = clamp01((float)x / (W - 1) + (hn - 0.5f) * 0.9f);
        float col[3];
        for (int k = 0; k < 3; k++)
            col[k] = u < 0.5f ? kL[k] + (kM[k] - kL[k]) * (u * 2) : kM[k] + (kR[k] - kM[k]) * (u * 2 - 1);
        // kept dim (this panel shows dark shades brighter than they are) - the waves stay in front
        const float dens = powf(smooth(0.36f, 0.88f, d), 1.5f);
        const float glow = 0.03f + 0.07f * hn;  // a faint haze everywhere: never flat black
        const float b = dens * 0.42f + glow;
        r = col[0] * b;
        g = col[1] * b;
        bl = col[2] * b;
        // a few bright knots inside the densest clouds
        const float knot = smooth(0.82f, 0.98f, d) * 0.25f;
        r += knot * 0.9f;
        g += knot * 0.7f;
        bl += knot;
    };
    if (grid) {
        for (int gy = 0; gy < gh; gy++) {
            const int sy = gy * 2;
            for (int gx = 0; gx < gw; gx++) {
                float r, g, bl;
                evalPixel(gx * 2, sy, r, g, bl);
                uint8_t* p = grid + (gy * gw + gx) * 3;
                p[0] = (uint8_t)(clamp01(r) * 255.0f + 0.5f);
                p[1] = (uint8_t)(clamp01(g) * 255.0f + 0.5f);
                p[2] = (uint8_t)(clamp01(bl) * 255.0f + 0.5f);
            }
        }
        for (int y = 0; y < H; y++) {
            const int gy0 = y >> 1, gy1 = gy0 + 1 < gh ? gy0 + 1 : gy0;
            const int wy = y & 1;
            for (int x = 0; x < W; x++) {
                const int gx0 = x >> 1, gx1 = gx0 + 1 < gw ? gx0 + 1 : gx0;
                const int wx = x & 1;
                const uint8_t* p00 = grid + (gy0 * gw + gx0) * 3;
                const uint8_t* p10 = grid + (gy0 * gw + gx1) * 3;
                const uint8_t* p01 = grid + (gy1 * gw + gx0) * 3;
                const uint8_t* p11 = grid + (gy1 * gw + gx1) * 3;
                int rgb[3];
                for (int k = 0; k < 3; k++) {
                    const int top = wx ? (p00[k] + p10[k]) : (p00[k] << 1);
                    const int bot = wx ? (p01[k] + p11[k]) : (p01[k] << 1);
                    rgb[k] = wy ? ((top + bot + 2) >> 2) : ((top + 1) >> 1);
                }
                const uint16_t c565 = (uint16_t)(((rgb[0] & 0xF8) << 8) | ((rgb[1] & 0xFC) << 3) | (rgb[2] >> 3));
                _bg[y * W + x] = swap16(c565);
            }
        }
        heap_caps_free(grid);
    } else {
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                float r, g, bl;
                evalPixel(x, y, r, g, bl);
                _bg[y * W + x] = swap16(pack(r, g, bl));
            }
        }
    }
    // the still stars: mostly faint single pixels, a few bright ones with a small cross
    for (int i = 0; i < 150; i++) {
        const int x = (int)(hash01(i, 11, 77) * W), y = (int)(hash01(i, 23, 77) * H);
        const float m = hash01(i, 37, 77);
        const float b = 0.25f + 0.75f * m * m;
        _bg[y * W + x] = swap16(pack(b, b, b * 1.05f));
        if (m > 0.9f) {
            const uint16_t g = swap16(pack(b * 0.45f, b * 0.45f, b * 0.5f));
            if (x > 0) _bg[y * W + x - 1] = g;
            if (x < W - 1) _bg[y * W + x + 1] = g;
            if (y > 0) _bg[(y - 1) * W + x] = g;
            if (y < H - 1) _bg[(y + 1) * W + x] = g;
        }
    }
}

void WaveOrb::drawBackground(LGFX_Sprite& c) {
    const int W = c.width(), H = c.height();
    if (!_bg && !_bgFailed) makeBackground(W, H);
    if (!_bg) {
        c.fillScreen(0x0000);
        return;
    }
    memcpy(c.getBuffer(), _bg, (size_t)W * H * 2);
    // twinkling stars: each slowly brightens and fades on its own rhythm
    for (int i = 0; i < 26; i++) {
        const int x = (int)(hash01(i, 5, 91) * W), y = (int)(hash01(i, 9, 91) * H);
        const float tw = 0.5f + 0.5f * sinf(_time * (0.6f + 1.4f * hash01(i, 13, 91)) + hash01(i, 17, 91) * kTau);
        const float b = tw * tw * (0.6f + 0.4f * hash01(i, 21, 91)) * _dim;
        if (b < 0.08f) continue;
        c.drawPixel(x, y, pack(b, b, b));
        if (b > 0.55f) {
            const uint16_t g = pack(b * 0.4f, b * 0.4f, b * 0.45f);
            c.drawPixel(x - 1, y, g);
            c.drawPixel(x + 1, y, g);
            c.drawPixel(x, y - 1, g);
            c.drawPixel(x, y + 1, g);
        }
    }
}

void WaveOrb::draw(LGFX_Sprite& c) {
    drawBackground(c);
    const uint32_t q0 = micros();
    const float cx = _cx.x + _tx, cy = _cy.x + _ty;
    const float hubR = kHubR * (1.0f + _pop.x * 0.08f);
    drawWaves(c, cx, cy);
    const uint32_t q1 = micros();
    drawBurst(c, cx, cy, hubR);
    drawHub(c, cx, cy, hubR);
    drawOverlay(c, cx, cy, hubR);
    const uint32_t q2 = micros();
    gOrbProfUs[0] = (gOrbProfUs[0] * 7 + (q1 - q0)) / 8;
    gOrbProfUs[1] = (gOrbProfUs[1] * 7 + (q2 - q1)) / 8;
    gOrbProfUs[2] = (gOrbProfUs[2] * 7 + (q2 - q0)) / 8;
}

// the waves: a ribbon of thin strands out to each edge, travelling outward, tallest next to the hub
void WaveOrb::drawWaves(LGFX_Sprite& c, float cx, float cy) {
    const float W = (float)c.width();
    constexpr int kStrands = 6;
    constexpr float kStep = 5.0f;
    const float k = kTau / 96.0f;  // one wave every 96 px
    for (int side = -1; side <= 1; side += 2) {
        const float e = side < 0 ? _eL : _eR;
        const float dMax = side < 0 ? cx : W - cx;
        if (dMax < 8) continue;
        const float A = 9.0f + 62.0f * e;
        const float t = side < 0 ? _phL : _phR;  // this side's clock: slow at rest
        for (int i = 0; i < kStrands; i++) {
            const float mid = 1.0f - fabsf(i - (kStrands - 1) * 0.5f) / ((kStrands - 1) * 0.5f);  // 1 in the middle
            float px = 0, py = 0;
            bool first = true;
            for (float d = kHubR * 0.7f; ; d += kStep) {
                const bool last = d >= dMax + 2;
                const float dd = last ? dMax + 2 : d;
                // tallest just outside the burst (~40 % of the way out), still moving a little at the edge
                const float uu = fminf(dd / dMax, 1.0f);
                const float env = 0.18f + 0.82f * sinf(kPi * uu * (1.6f - 0.6f * uu));  // (~u^0.8 without a powf)
                // every part is a function of (k d - t) only: the whole shape slides outward, nothing comes back in
                const float arg = k * dd - t;
                const float twist = 0.55f + 0.45f * cosf(0.5f * arg + i * 0.9f + side * 1.1f);  // the ribbon's twist
                const float y = cy + A * env *
                                         (sinf(arg + i * 0.32f) * twist + 0.22f * sinf(2.0f * arg + i * 1.3f));
                const float x = cx + side * dd;
                if (!first) {
                    const float u = (x + px) * 0.5f / W;
                    band(c, px, py, x, y, 0.6f + 0.3f * mid, shade(u, 0.82f + 0.2f * mid + 0.3f * e));
                }
                first = false;
                px = x;
                py = y;
                if (last) break;
            }
        }
    }
}

// the burst: short rays all around the hub, longer on the side that talks
void WaveOrb::drawBurst(LGFX_Sprite& c, float cx, float cy, float hubR) {
    const float t = _phB, W = (float)c.width();
    constexpr int kRays = 48;  // (72 long rays took ~27 ms a frame, 60 ~33 ms while the AI spoke)
    for (int i = 0; i < kRays; i++) {
        const float a = (float)i / kRays * kTau;
        const float ca = cosf(a), sa = sinf(a);
        const float wL = 0.5f - 0.5f * ca;  // 1 on the left (the person), 0 on the right (the assistant)
        // the talking side reaches furthest, the whole burst still spreads (the user: "burst out to ~80 % of the screen")
        const float e = 0.6f * (_eL * wL + _eR * (1 - wL)) + 0.4f * fmaxf(_eL, _eR);
        // uneven lengths that flicker (not a clock's even ticks): three sines at unrelated rates per ray
        const float n = clamp01(0.42f + 0.26f * sinf(i * 2.39f + t * 5.1f) + 0.2f * sinf(i * 1.13f - t * 2.7f) +
                                0.12f * sinf(i * 0.31f + t * 1.3f));
        // at rest 10-25 px; a loud voice ~60-80 px: the tips near 100 px from the middle (~80 % of the face)
        const float len = fminf(6.0f + (12.0f + 85.0f * e) * (0.25f + 0.75f * n) * ((i & 1) ? 0.8f : 1.0f), 82.0f);
        const float r0 = hubR + 5.0f, r1 = r0 + len, rm = r0 + len * 0.55f;
        const float b = 0.8f + 0.55f * n * clamp01(0.5f + e * 2.2f);  // (above 1: toward white)
        const float hw = (i & 1) ? 0.6f : 0.75f;
        // bright near the hub, fading toward the tip
        band(c, cx + ca * r0, cy + sa * r0, cx + ca * rm, cy + sa * rm, hw, shade((cx + ca * rm) / W, b));
        band(c, cx + ca * rm, cy + sa * rm, cx + ca * r1, cy + sa * r1, hw * 0.7f, shade((cx + ca * r1) / W, b * 0.7f));
        if (i % 2 == 0) {  // a particle drifting out along every other ray, fading as it goes
            const float k = fmodf(_phP + i * 0.618f, 1.0f);
            const float r2 = r0 + 8.0f + k * (30.0f + 90.0f * e);
            const float b2 = (1 - k) * (0.95f + 0.6f * e);
            if (b2 > 0.08f)
                band(c, cx + ca * r2, cy + sa * r2, cx + ca * (r2 + 1.6f), cy + sa * (r2 + 1.6f), 0.75f, shade((cx + ca * r2) / W, b2));
        }
    }
}

// the hub: a dark disc, a glowing gradient ring, the microphone (a red slash while it is off)
void WaveOrb::drawHub(LGFX_Sprite& c, float cx, float cy, float hubR) {
    const float W = (float)c.width();
    const int ix = (int)lroundf(cx), iy = (int)lroundf(cy);
    c.fillSmoothCircle(ix, iy, (int)(hubR + 2.0f), 0x0000);
    const float eMax = fmaxf(_eL, _eR);
    constexpr int kN = 48;
    for (int ring = 0; ring < 3; ring++) {
        static const float kR[3] = {3.5f, 0.0f, -5.0f};
        static const float kHalf[3] = {0.9f, 1.3f, 0.6f};
        const float bb = ring == 1 ? 1.1f + 0.4f * eMax : 0.32f;
        const float r = hubR + kR[ring];
        float px = cx + r, py = cy;
        for (int i = 1; i <= kN; i++) {
            const float a = (float)i / kN * kTau;
            const float x = cx + cosf(a) * r, y = cy + sinf(a) * r;
            band(c, px, py, x, y, kHalf[ring], shade((x + px) * 0.5f / W, bb));
            px = x;
            py = y;
        }
    }
    // the microphone (29 px tall): capsule, cradle, stem, base
    const uint16_t mc = _muted ? (uint16_t)0x8C71 : shade(0.3f, 1.15f + 0.6f * _user);
    c.fillSmoothRoundRect(ix - 6, iy - 15, 12, 20, 6, mc);
    c.fillArc(ix, iy - 4, 11, 9, 0, 180, mc);
    c.fillRect(ix - 1, iy + 7, 2, 5, mc);
    c.fillSmoothRoundRect(ix - 6, iy + 12, 12, 3, 1, mc);
    if (_muted) {
        band(c, cx - 15, cy - 15, cx + 15, cy + 15, 3.4f, 0x0000);
        band(c, cx - 14, cy - 14, cx + 14, cy + 14, 1.6f, 0xF8A2);
    }
}

// thinking: a comet circling the hub; connecting: turning dashes; asleep: "z"s
void WaveOrb::drawOverlay(LGFX_Sprite& c, float cx, float cy, float hubR) {
    const float t = _time, R = hubR + 9.0f, W = (float)c.width();
    if (_mode == Mode::Thinking) {
        for (int j = 0; j < 16; j++) {
            const float a = t * 4.2f - j * 0.09f;
            const float x = cx + cosf(a) * R, y = cy + sinf(a) * R;
            c.drawSpot((int)lroundf(x), (int)lroundf(y), 3.0f - j * 0.16f, shade(x / W, 1.4f - j * 0.08f));
        }
    } else if (_mode == Mode::Connecting) {
        for (int j = 0; j < 12; j++) {
            const float a = t * 1.6f + j * kTau / 12;
            const float r0 = R - 3, r1 = R + 4;
            band(c, cx + cosf(a) * r0, cy + sinf(a) * r0, cx + cosf(a) * r1, cy + sinf(a) * r1, 1.0f,
                 shade(0.5f + 0.5f * cosf(a), 0.5f + 0.5f * (j % 3 == 0)));
        }
    } else if (_mode == Mode::Sleeping) {
        for (int j = 0; j < 3; j++) {  // three small z's drifting up and fading
            const float k = fmodf(t * 0.35f + j / 3.0f, 1.0f);
            const float zx = cx + 30 + 12 * j, zy = cy - 36 - 44 * k, z = 4 + 2 * j;
            const uint16_t zc = shade(0.6f, 0.9f * (1 - k));
            band(c, zx - z, zy - z, zx + z, zy - z, 0.7f, zc);
            band(c, zx + z, zy - z, zx - z, zy + z, 0.7f, zc);
            band(c, zx - z, zy + z, zx + z, zy + z, 0.7f, zc);
        }
    }
}
