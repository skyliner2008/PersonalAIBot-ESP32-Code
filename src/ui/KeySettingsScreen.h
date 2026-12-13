/**
 * @file KeySettingsScreen.h
 * @brief T248: settings worked with ONE key (the Spotpear 1.54 without touch, wiki 29) - like the Xmini-C3's menus
 *
 * One item at a time, big: its name, its value, a dot per item. The board's BOOT key: one press = the next item,
 * two presses = the item's next value (applied and saved at once), held 1.5 s = out to the home face. The items
 * (what they show, what a change does) come from main.cpp; the assistant opens this screen ("เปิดหน้าต่างตั้งค่า",
 * tool `screen`) and changes any setting by voice too (tool `settings`) - the values shown follow at once.
 */

#pragma once

#include <Arduino.h>

#include <functional>
#include <vector>

#include "UiManager.h"

class KeySettingsScreen : public Screen {
public:
    struct Item {
        const char* label;                     // the setting's name (Thai)
        std::function<String()> value;         // what it is now
        std::function<void()> change;          // two presses: the next value; nullptr = shown only
        std::function<String()> note;          // a small line under the value (optional)
        // what two presses do right now, shown in the key line ("กด 2 = <it>"); nullptr text = nothing now
        // (e.g. while a firmware download runs). Optional: without it, two presses "เปลี่ยน" (change).
        std::function<const char*()> action;
    };

    void setItems(std::vector<Item> items) { _items = std::move(items); }
    /** One press: the next item (the last wraps to the first). */
    void next();
    /** Two presses: the item's next value. */
    void change();
    int index() const { return _index; }
    int count() const { return (int)_items.size(); }
    const char* label() const { return _items.empty() ? "" : _items[_index].label; }
    String value() const { return _items.empty() || !_items[_index].value ? String() : _items[_index].value(); }

    void onEnter() override;
    void onTouch(const TouchEvent& e) override;  // a unit with touch: tap = next, hold = change
    void tick(uint32_t now, float dt) override;
    void draw(LGFX_Sprite& c) override;

private:
    static const char* actionOf(const Item& it);  // what two presses do now (nullptr = nothing)

    std::vector<Item> _items;
    int _index = 0;
    uint32_t _flashAt = 0;   // a value just changed: shown highlighted for a moment
    uint32_t _movedAt = 0;   // the item just moved: its name slides in
    uint32_t _now = 0;
};

extern KeySettingsScreen gKeySettings;
