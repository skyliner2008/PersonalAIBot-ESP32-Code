/**
 * @file KeySettingsScreen.cpp
 * @brief T248: the one-key settings screen (see the header)
 */

#include "KeySettingsScreen.h"

#include "pins_config.h"

KeySettingsScreen gKeySettings;

void KeySettingsScreen::next() {
    if (_items.empty()) return;
    _index = (_index + 1) % (int)_items.size();
    _movedAt = _now ? _now : 1;
}

const char* KeySettingsScreen::actionOf(const Item& it) {
    if (!it.change) return nullptr;
    return it.action ? it.action() : "เปลี่ยน";
}

void KeySettingsScreen::change() {
    if (_items.empty() || !actionOf(_items[_index])) return;
    _items[_index].change();
    _flashAt = _now ? _now : 1;
}

void KeySettingsScreen::onEnter() {
    _flashAt = 0;
    _movedAt = 0;
}

void KeySettingsScreen::onTouch(const TouchEvent& e) {
    if (e.type == TouchEvent::Tap) next();
    else if (e.type == TouchEvent::LongPress) change();
}

void KeySettingsScreen::tick(uint32_t now, float) { _now = now; }

void KeySettingsScreen::draw(LGFX_Sprite& c) {
    c.fillScreen(ui::BG);
    const int n = (int)_items.size();
    char title[48];
    snprintf(title, sizeof(title), "ตั้งค่า  %d/%d", n ? _index + 1 : 0, n);
    gUi.drawTitle(c, title, false);
    if (!n) return;
    const Item& it = _items[_index];
    const int cx = ui::W / 2;

    // the item: its name (slides up into place for a moment after a press)
    const uint32_t moved = _movedAt ? _now - _movedAt : 1000;
    const int lift = moved < 160 ? (int)(12 - moved * 12 / 160) : 0;
    gUi.drawFitted(c, it.label, cx, 72 + lift, ui::W - 24, gUi.thai26(), ui::DIM, textdatum_t::middle_center);

    // its value in a rounded box (lit for a moment after a change)
    const char* act = actionOf(it);
    const bool lit = _flashAt && _now - _flashAt < 600;
    const int bx = 14, by = 94, bw = ui::W - 28, bh = 56;
    c.fillSmoothRoundRect(bx, by, bw, bh, 14, lit ? ui::PANEL_HI : ui::PANEL);
    c.drawRoundRect(bx, by, bw, bh, 14, act ? (lit ? ui::OK : ui::ACCENT) : ui::LINE);
    const String v = it.value ? it.value() : String();
    gUi.drawFitted(c, v.c_str(), cx, by + bh / 2, bw - 20, gUi.thai26(), act ? ui::TEXT : ui::DIM,
                   textdatum_t::middle_center);
    if (it.note) {
        const String s = it.note();
        // T255: 4 px higher - at +16 its lower half touched the dots (y 176)
        if (s.length()) gUi.drawFitted(c, s.c_str(), cx, by + bh + 12, ui::W - 20, gUi.thai20(), ui::DIM,
                                       textdatum_t::middle_center);
    }

    // a dot per item, the current one long and lit
    const int dot = 6, gap = 5, curW = 16;
    const int total = (n - 1) * (dot + gap) + curW;
    int x = cx - total / 2;
    const int dy = 176;
    for (int i = 0; i < n; i++) {
        if (i == _index) {
            c.fillSmoothRoundRect(x, dy - dot / 2, curW, dot, dot / 2, ui::ACCENT);
            x += curW + gap;
        } else {
            c.fillSmoothCircle(x + dot / 2, dy, dot / 2, ui::LINE);
            x += dot + gap;
        }
    }

    // how the key works
    c.fillRect(0, 188, ui::W, ui::H - 188, ui::PANEL);
    char keys[96];
#if defined(BOARD_ZHENGCHEN)  // T259: three keys - VOL+ / VOL- move and change, BOOT leaves
    if (act) snprintf(keys, sizeof(keys), "VOL+ = ถัดไป  •  VOL- = %s", act);
    else snprintf(keys, sizeof(keys), "VOL+ = ถัดไป");
    const char* out = "BOOT = ออก  •  สั่งด้วยเสียงก็ได้";
#else
    if (act) snprintf(keys, sizeof(keys), "กด 1 = ถัดไป  •  กด 2 = %s", act);
    else snprintf(keys, sizeof(keys), "กด 1 = ถัดไป");
    const char* out = "กดค้าง = ออก  •  สั่งด้วยเสียงก็ได้";
#endif
    gUi.drawFitted(c, keys, cx, 203, ui::W - 12, gUi.thai20(), ui::TEXT, textdatum_t::middle_center);
    gUi.drawFitted(c, out, cx, 227, ui::W - 12, gUi.thai20(), ui::DIM, textdatum_t::middle_center);
}
