/**
 * @file MultiFont.cpp
 * @brief Per-glyph font choice + a shared baseline for the fonts of every script (T213)
 */

#include "MultiFont.h"

#include "../util/ScriptFont.h"

#if UI_LANG_FONTS
#include "../display/fonts/CjkCn16.h"
#include "../display/fonts/CjkKr16.h"

namespace {
// Chinese / Korean: subsets of LovyanGFX's /efont/ fonts (tools/gen_lang_fonts.py). Japanese: the library's own.
const lgfx::U8g2font kCn(CjkCn16);
const lgfx::U8g2font kKr(CjkKr16);

const lgfx::IFont* cjkFont(scriptfont::Cjk c) {
    switch (c) {
        case scriptfont::Cn: return &kCn;
        case scriptfont::Kr: return &kKr;
        default: return &fonts::lgfxJapanGothic_16;
    }
}
}  // namespace
#endif

const lgfx::IFont* MultiFont::pick(uint16_t cp, lgfx::FontMetrics* m) const {
    const scriptfont::Script script = scriptfont::scriptOf(cp);
    if (script == scriptfont::Base || script == scriptfont::Ext) {
        if (_base->updateFontMetric(m, cp)) return _base;  // Ext: the degree and multiplication signs are here too
        if (script == scriptfont::Ext) return _ext && _ext->updateFontMetric(m, cp) ? _ext : nullptr;
        if (cp < 0x2000) return nullptr;
        // arrows, stars and other symbols the Thai font lacks: the CJK fonts have many of them (below)
    }
#if UI_LANG_FONTS
    if (script == scriptfont::Kana || script == scriptfont::Hangul) {
        const lgfx::IFont* f = cjkFont(script == scriptfont::Kana ? scriptfont::Ja : scriptfont::Kr);
        return f->updateFontMetric(m, cp) ? f : nullptr;
    }
    // A character none of the three has (Traditional-only, rare kanji) costs a search to the end of each font
    // - about 0.5 ms - and a caption is measured and drawn again every frame: remember the last misses.
    // (UI task only: the fonts are used where the screen is drawn.)
    static uint16_t missed[48];
    static uint8_t missedCount = 0, missedNext = 0;
    for (uint8_t i = 0; i < missedCount; i++) {
        if (missed[i] == cp) return nullptr;
    }
    scriptfont::Cjk order[3];
    scriptfont::hanOrder(scriptfont::preferred(), order);
    for (const scriptfont::Cjk c : order) {
        const lgfx::IFont* f = cjkFont(c);
        if (f->updateFontMetric(m, cp)) return f;
    }
    missed[missedNext] = cp;
    missedNext = (uint8_t)((missedNext + 1) % (sizeof(missed) / sizeof(missed[0])));
    if (missedCount < sizeof(missed) / sizeof(missed[0])) missedCount++;
#endif
    return nullptr;
}

bool MultiFont::updateFontMetric(lgfx::FontMetrics* metrics, uint16_t uniCode) const {
    if (pick(uniCode, metrics)) return true;
    _base->updateFontMetric(metrics, uniCode);  // the base font's width for a glyph nobody has
    return false;
}

size_t MultiFont::drawChar(lgfx::LGFXBase* gfx, int32_t x, int32_t y, uint16_t c, const lgfx::TextStyle* style,
                           lgfx::FontMetrics* metrics, int32_t& filled_x) const {
    lgfx::FontMetrics probe = *metrics;
    const lgfx::IFont* f = pick(c, &probe);
    if (!f || f == _base) return _base->drawChar(gfx, x, y, c, style, metrics, filled_x);
    // Every LovyanGFX font puts its baseline at y + y_offset + baseline of its own metrics: move y so the other
    // font's baseline lands on the base font's.
    lgfx::FontMetrics own = probe;
    f->getDefaultMetric(&own);
    const int32_t sy = (int32_t)(65536 * style->size_y);
    y += (((metrics->y_offset + metrics->baseline) - (own.y_offset + own.baseline)) * sy) >> 16;
    return f->drawChar(gfx, x, y, c, style, &own, filled_x);
}
