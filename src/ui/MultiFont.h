/**
 * @file MultiFont.h
 * @brief One font object for every script the screen can show (T213): each glyph comes from the font that has it
 * @see wiki/06-Avatar-and-Thai-UI.md
 *
 * The UI sets a font and draws strings (LovyanGFX drawString / textWidth); a MultiFont is that font. Per code
 * point it asks, in order: the Thai VLW font (ASCII, Thai, punctuation), the Latin extended / Cyrillic VLW font,
 * then the 16 px bitmap fonts for Japanese, Chinese and Korean - all on the Thai font's baseline.
 *
 * Build flag UI_LANG_FONTS=0 leaves the extra fonts out (about 530 KB of flash): the text then shows as before.
 */

#pragma once

#include <LovyanGFX.hpp>

#ifndef UI_LANG_FONTS
#define UI_LANG_FONTS 1
#endif

class MultiFont : public lgfx::IFont {
public:
    /** base: the Thai + ASCII font (also gives the line metrics); ext: Latin extended / Cyrillic at a matching size, or nullptr. */
    void begin(const lgfx::IFont* base, const lgfx::IFont* ext) {
        _base = base;
        _ext = ext;
    }

    void getDefaultMetric(lgfx::FontMetrics* metrics) const override { _base->getDefaultMetric(metrics); }
    bool updateFontMetric(lgfx::FontMetrics* metrics, uint16_t uniCode) const override;
    size_t drawChar(lgfx::LGFXBase* gfx, int32_t x, int32_t y, uint16_t c, const lgfx::TextStyle* style,
                    lgfx::FontMetrics* metrics, int32_t& filled_x) const override;

private:
    /** The font that has `cp` (its width / advance left in `m`); nullptr = none has it. */
    const lgfx::IFont* pick(uint16_t cp, lgfx::FontMetrics* m) const;

    const lgfx::IFont* _base = nullptr;
    const lgfx::IFont* _ext = nullptr;
};
