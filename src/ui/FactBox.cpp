/**
 * @file FactBox.cpp
 * @brief T226: the floating fact box (see FactBox.h)
 */

#include "FactBox.h"

#include <math.h>

namespace {

constexpr uint16_t kPanel = 0x0842;    // the see-through panel (dark blue-grey)
constexpr uint8_t kPanelAlpha = 222;   // of 255: the eyes / subtitle show faintly through it
constexpr uint16_t kBorder = 0x2945;
constexpr uint16_t kGold = 0xFEA0, kGoldDark = 0xB400, kWhite = 0xFFFF, kRed = 0xE8E4, kBlue = 0x3D7F;

/** a -> black by (1 - f): the fade (the panel goes see-through, its text and icons dim). */
uint16_t dim(uint16_t c, float f) {
    if (f >= 1) return c;
    if (f <= 0) return 0;
    const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return (uint16_t)(((int)(r * f) << 11) | ((int)(g * f) << 5) | (int)(b * f));
}

float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

uint16_t textColor(const keyfacts::Fact& x) { return x.sign > 0 ? ui::OK : (x.sign < 0 ? ui::ERR : ui::TEXT); }

}  // namespace

void FactBox::reset() {
    _seen.clear();
}

void FactBox::feed(const char* text, uint32_t now) {
    for (keyfacts::Fact& f : keyfacts::extract(text, true)) {  // more words may come: an unfinished number waits
        bool seen = false;
        for (const std::string& s : _seen) seen |= s == f.text;
        if (seen) continue;
        if (_seen.size() >= 48) _seen.erase(_seen.begin());
        _seen.push_back(f.text);
        if (_n == 0) _bornAt = now;
        if (_n == kMax) {  // the oldest goes
            for (int i = 1; i < kMax; i++) _shown[i - 1] = _shown[i], _addedAt[i - 1] = _addedAt[i];
            _n--;
        }
        _shown[_n] = f, _addedAt[_n] = now, _n++;
        _lastAdd = now;
    }
}

void FactBox::tick(uint32_t now) {
    if (_n && now - _lastAdd >= kHoldMs + kFadeMs) _n = 0;
}

void FactBox::draw(LGFX_Sprite& c, int cx, int top, const Style& st, uint32_t now) const {
    if (!_n) return;
    const uint32_t age = now - _lastAdd;
    const float fade = age <= kHoldMs ? 1.0f : clamp01(1.0f - (float)(age - kHoldMs) / kFadeMs);
    const float pop = clamp01((float)(now - _bornAt) / kPopMs);
    const float f = fade * (0.35f + 0.65f * pop);
    if (f <= 0.01f) return;

    // ---- lay the facts out in rows (2 at most: the oldest are left out when they do not fit)
    c.setFont(st.font);
    int w[kMax];
    for (int i = 0; i < _n; i++) w[i] = st.icon + st.gap / 2 + c.textWidth(_shown[i].text.c_str());
    const int inner = st.maxW - 2 * st.pad;
    int first = 0, rows = 0, rowOf[kMax] = {}, rowW[2] = {};
    for (;;) {
        rows = 1, rowW[0] = rowW[1] = 0;
        bool fits = true;
        for (int i = first; i < _n; i++) {
            const int add = (rowW[rows - 1] ? st.gap : 0) + std::min(w[i], inner);
            if (rowW[rows - 1] && rowW[rows - 1] + add > inner) {
                if (rows == 2) {
                    fits = false;
                    break;
                }
                rows++;
                rowW[rows - 1] = std::min(w[i], inner);
            } else {
                rowW[rows - 1] += add;
            }
            rowOf[i] = rows - 1;
        }
        if (fits || first >= _n - 1) break;
        first++;
    }
    const int panelW = std::max(rowW[0], rowW[1]) + 2 * st.pad;
    const int panelH = rows * st.rowH + st.pad;
    const int x0 = cx - panelW / 2;
    const int y0 = top + (int)lroundf((1.0f - pop) * st.rowH * 0.35f);  // rises into place as it pops up

    // ---- the panel: see-through, its corners cut (fillRectAlpha has no round corners)
    const uint8_t a = (uint8_t)(kPanelAlpha * f);
    const int k = 4;
    c.fillRectAlpha(x0 + k, y0, panelW - 2 * k, panelH, a, kPanel);
    c.fillRectAlpha(x0, y0 + k, k, panelH - 2 * k, a, kPanel);
    c.fillRectAlpha(x0 + panelW - k, y0 + k, k, panelH - 2 * k, a, kPanel);
    c.drawRoundRect(x0, y0, panelW, panelH, k + 2, dim(kBorder, f));

    // ---- the facts
    c.setTextDatum(textdatum_t::middle_left);
    int x[2] = {cx - rowW[0] / 2, cx - rowW[1] / 2};
    for (int i = first; i < _n; i++) {
        const int r = rowOf[i];
        const int cy = y0 + st.pad / 2 + r * st.rowH + st.rowH / 2;
        const float g = f * (0.3f + 0.7f * clamp01((float)(now - _addedAt[i]) / kPopMs));  // a new fact brightens in
        drawIcon(c, _shown[i].icon, x[r] + st.icon / 2, cy, st.icon, g, st.font);
        c.setFont(st.font);
        c.setTextDatum(textdatum_t::middle_left);
        c.setTextColor(dim(textColor(_shown[i]), g));
        const int tx = x[r] + st.icon + st.gap / 2;
        c.drawString(_shown[i].text.c_str(), tx, cy);
        x[r] += std::min(w[i], inner) + st.gap;
    }
}

void FactBox::drawIcon(LGFX_Sprite& c, keyfacts::Icon icon, int cx, int cy, int s, float f, const lgfx::IFont* font) {
    using keyfacts::Icon;
    const int r = s / 2;
    switch (icon) {
        case Icon::Money: {  // a gold coin with a $
            c.fillSmoothCircle(cx, cy, r, dim(kGold, f));
            c.drawCircle(cx, cy, r - 2, dim(kGoldDark, f));
            c.setFont(font);
            c.setTextDatum(textdatum_t::middle_center);
            c.setTextColor(dim(kGoldDark, f));
            c.drawString("$", cx, cy);
            break;
        }
        case Icon::Up:  // a green arrow up
            c.fillTriangle(cx, cy - r, cx - r, cy + 1, cx + r, cy + 1, dim(ui::OK, f));
            c.fillRect(cx - r / 3, cy, (r / 3) * 2 + 1, r, dim(ui::OK, f));
            break;
        case Icon::Down:  // a red arrow down
            c.fillTriangle(cx, cy + r, cx - r, cy - 1, cx + r, cy - 1, dim(ui::ERR, f));
            c.fillRect(cx - r / 3, cy - r, (r / 3) * 2 + 1, r, dim(ui::ERR, f));
            break;
        case Icon::Percent: {  // two dots and a slash on a blue disc
            c.fillSmoothCircle(cx, cy, r, dim(ui::ACCENT, f));
            const int d = std::max(1, r / 4);
            c.fillCircle(cx - r / 2 + 1, cy - r / 2 + 1, d, dim(kWhite, f));
            c.fillCircle(cx + r / 2 - 1, cy + r / 2 - 1, d, dim(kWhite, f));
            c.drawWideLine(cx + r / 2, cy - r / 2, cx - r / 2, cy + r / 2, std::max(1.0f, r / 6.0f), dim(kWhite, f));
            break;
        }
        case Icon::Target:  // red-white-red rings
            c.fillSmoothCircle(cx, cy, r, dim(kRed, f));
            c.fillSmoothCircle(cx, cy, r * 2 / 3, dim(kWhite, f));
            c.fillSmoothCircle(cx, cy, r / 3, dim(kRed, f));
            break;
        case Icon::Stop:  // a red disc with a white bar
            c.fillSmoothCircle(cx, cy, r, dim(kRed, f));
            c.fillRect(cx - r * 3 / 5, cy - std::max(1, r / 5), r * 6 / 5 + 1, std::max(2, r * 2 / 5), dim(kWhite, f));
            break;
        case Icon::Temp: {  // a thermometer
            const int tw = std::max(3, s / 4);
            c.fillSmoothRoundRect(cx - tw / 2, cy - r, tw, s - tw, tw / 2, dim(kWhite, f));
            c.fillSmoothCircle(cx, cy + r - tw / 2 - 1, tw - 1 + tw / 3, dim(kRed, f));
            c.fillRect(cx - tw / 4, cy - r / 4, std::max(1, tw / 2), r, dim(kRed, f));
            break;
        }
        case Icon::Clock:  // a clock face at ten past two
            c.fillSmoothCircle(cx, cy, r, dim(kWhite, f));
            c.drawCircle(cx, cy, r, dim(ui::ACCENT, f));
            c.drawWideLine(cx, cy, cx, cy - r * 2 / 3, std::max(0.8f, r / 8.0f), dim(0x2104, f));
            c.drawWideLine(cx, cy, cx + r / 2, cy + 1, std::max(0.8f, r / 8.0f), dim(0x2104, f));
            break;
        case Icon::Count: {  // three bars
            const int bw = std::max(2, s / 4), base = cy + r;
            c.fillRect(cx - r, base - r, bw, r, dim(ui::ACCENT, f));
            c.fillRect(cx - bw / 2, base - s * 3 / 4, bw, s * 3 / 4, dim(ui::OK, f));
            c.fillRect(cx + r - bw, base - s, bw, s, dim(ui::WARN, f));
            break;
        }
        case Icon::Distance:  // a map pin
            c.fillTriangle(cx - r * 3 / 4, cy - r / 4, cx + r * 3 / 4, cy - r / 4, cx, cy + r, dim(kRed, f));
            c.fillSmoothCircle(cx, cy - r / 3, r * 3 / 4, dim(kRed, f));
            c.fillSmoothCircle(cx, cy - r / 3, r / 3, dim(kWhite, f));
            break;
        case Icon::Fuel: {  // a fuel pump
            const int bw = s * 3 / 5;
            c.fillSmoothRoundRect(cx - r, cy - r, bw, s, 2, dim(ui::WARN, f));
            c.fillRect(cx - r + 2, cy - r + 2, bw - 4, s / 3, dim(kWhite, f));
            c.drawWideLine(cx - r + bw, cy - r / 2, cx + r - 1, cy, std::max(0.8f, s / 14.0f), dim(ui::WARN, f));
            c.drawWideLine(cx + r - 1, cy, cx + r - 1, cy + r / 2, std::max(0.8f, s / 14.0f), dim(ui::WARN, f));
            break;
        }
        case Icon::Rain:  // a drop
            c.fillTriangle(cx, cy - r, cx - r * 2 / 3, cy + r / 6, cx + r * 2 / 3, cy + r / 6, dim(kBlue, f));
            c.fillSmoothCircle(cx, cy + r / 4, r * 2 / 3, dim(kBlue, f));
            break;
        default:  // a small diamond
            c.fillTriangle(cx, cy - r * 2 / 3, cx - r * 2 / 3, cy, cx + r * 2 / 3, cy, dim(ui::ACCENT, f));
            c.fillTriangle(cx, cy + r * 2 / 3, cx - r * 2 / 3, cy, cx + r * 2 / 3, cy, dim(ui::ACCENT, f));
            break;
    }
}
