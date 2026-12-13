/**
 * @file FactBox.h
 * @brief T226: the floating fact box on the home screen - the numbers the AI is saying ("💰 +$154", "🎯 TP 58 ไม้"),
 *        picked out of its words by util/KeyFacts.h, pop up under the eyes on a see-through panel and fade away.
 *        The subtitle stays as it was; the box sits over it now and then.
 *
 * UI task only (FaceScreen::tick feeds it, FaceScreen::draw draws it). The same file on the S3 and the P4 - the size
 * comes from Style. The fonts have no emoji: the icons are drawn (coin, arrow, target, stop sign, thermometer ...).
 */
#pragma once

#include <string>
#include <vector>

#include "../util/KeyFacts.h"
#include "UiManager.h"

class FactBox {
public:
    struct Style {
        const lgfx::IFont* font;
        int rowH;   // a row of facts
        int icon;   // icon size (px)
        int pad;    // inside the panel
        int gap;    // between two facts on a row
        int maxW;   // the widest the panel gets
    };

    /** A new turn (the user spoke, a notice came): what was shown before may show again. */
    void reset();
    /** The assistant's words so far (the subtitle's text): facts not seen this turn pop in. */
    void feed(const char* text, uint32_t now);
    /** Hides the box once it has faded. */
    void tick(uint32_t now);
    bool visible() const { return _n > 0; }
    /** The panel's top edge at `top`, centred on `cx`. */
    void draw(LGFX_Sprite& c, int cx, int top, const Style& st, uint32_t now) const;

    static constexpr uint32_t kHoldMs = 9000;  // after the last new fact
    static constexpr uint32_t kFadeMs = 700;
    static constexpr uint32_t kPopMs = 220;

private:
    static constexpr int kMax = 4;
    keyfacts::Fact _shown[kMax];
    uint32_t _addedAt[kMax] = {};
    int _n = 0;
    std::vector<std::string> _seen;
    uint32_t _bornAt = 0, _lastAdd = 0;

    static void drawIcon(LGFX_Sprite& c, keyfacts::Icon icon, int cx, int cy, int s, float f, const lgfx::IFont* font);
};
