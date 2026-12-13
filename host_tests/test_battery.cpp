/**
 * @file test_battery.cpp
 * @brief LiPo gauge: USB / battery detection and a steady percent (T170, src/util/BatteryGauge.h)
 */

#include "util/BatteryGauge.h"
#include "test_framework.h"

namespace {

struct Sim {
    batt::Gauge g;
    uint32_t t = 0;
    explicit Sim(float sag = 50) : g(sag) {}
    /** feed `secs` one-second readings of `mv` */
    void run(float mv, int secs, bool host = false, bool charger = false) {
        for (int i = 0; i < secs; i++) {
            t += 1000;
            g.update(mv, host, t, charger);
        }
    }
};

}  // namespace

TEST(battery_curve) {
    CHECK_EQ(batt::lipoPercent(4250), 100);
    CHECK_EQ(batt::lipoPercent(4200), 100);
    CHECK_EQ(batt::lipoPercent(4150), 95);
    CHECK_EQ(batt::lipoPercent(3700), 30);
    CHECK_EQ(batt::lipoPercent(3200), 0);
}

TEST(battery_no_battery_on_usb_shows_usb) {
    Sim s;
    s.run(4160, 600);  // the charger's float with nothing on it, ten minutes
    CHECK(!s.g.present());
    CHECK_EQ(s.g.display(0), -1);
    CHECK(s.g.display(1) >= 0);  // "always %" still shows a number
    CHECK_EQ(s.g.display(2), -1);
    Sim none;
    none.run(120, 10);  // nothing on the pin at all
    CHECK_EQ(none.g.display(1), -1);
}

TEST(battery_boot_on_battery) {
    Sim s;
    s.run(4050, 5);
    CHECK(s.g.source() == batt::Source::Battery);
    CHECK(s.g.present());
    CHECK(!s.g.charging());
    CHECK_EQ(s.g.display(0), 90);  // 4.05 V loaded + 50 mV sag
}

TEST(battery_plug_in_climbs_slowly) {
    Sim s;
    s.run(4050, 120);
    const int before = s.g.display(0);
    s.run(4200, 10);  // a wall charger: CV straight away
    CHECK(s.g.source() == batt::Source::External);
    CHECK(s.g.charging());
    CHECK(s.g.display(0) <= before + 1);  // the user's "90 -> 100 in a few seconds" must not happen
    s.run(4200, 5 * 60);
    CHECK(s.g.display(0) > before);
    CHECK(s.g.display(0) <= before + 6);
    s.run(4200, 20 * 60);
    CHECK_EQ(s.g.display(0), 100);
}

TEST(battery_unplug_falls_slowly) {
    Sim s;
    s.run(4200, 3);  // boot on a charger
    CHECK(s.g.source() == batt::Source::External);
    CHECK(!s.g.present());  // could still be "no battery"
    CHECK_EQ(s.g.display(0), -1);
    s.run(4200, 1200);
    s.run(4100, 15);  // unplugged: the loaded cell
    CHECK(s.g.source() == batt::Source::Battery);
    CHECK(s.g.present());
    CHECK(!s.g.charging());
    CHECK(s.g.display(0) >= 99);  // "100 -> 90 within a minute" must not happen
    s.run(4100, 45);
    CHECK(s.g.display(0) >= 98);
    s.run(4080, 30 * 60);  // half an hour on battery
    CHECK(s.g.display(0) >= 90);
    CHECK(s.g.display(0) <= 94);
    // speech dips: the voltage sags and recovers - the percent never climbs back, no false "USB"
    const int was = s.g.display(0);
    for (int i = 0; i < 10; i++) {
        s.run(3930, 12);
        s.run(4080, 20);
    }
    CHECK(s.g.source() == batt::Source::Battery);
    CHECK(s.g.display(0) <= was);
    CHECK(s.g.display(0) >= was - 2);
}

TEST(battery_pc_usb_decides_at_once) {
    Sim s;
    s.run(4200, 600, true);  // P4: on the PC with a full cell (looks like "no battery" by voltage)
    CHECK(s.g.external());
    CHECK_EQ(s.g.display(0), -1);
    s.run(4140, 2, false);  // cable out: the PC's frames stop
    CHECK(s.g.source() == batt::Source::Battery);
    CHECK(s.g.present());
    CHECK(s.g.display(0) >= 0);  // the P4's "still USB after unplugging" must not happen
    CHECK(!s.g.charging());
    s.run(4140, 60, false);
    s.run(4220, 3, true);  // back on the PC
    CHECK(s.g.charging());
}

TEST(battery_missed_steps_recover) {
    // a plug-in too small to see: a loaded cell cannot sit at the charge voltage
    Sim a;
    a.run(4150, 120);
    a.run(4195, 2);
    a.run(4200, 60);
    CHECK(a.g.source() == batt::Source::External);
    // an unplug too small to see: on "USB" but falling minute after minute
    Sim b;
    b.run(4120, 3);  // below the charger float at boot = battery
    CHECK(b.g.source() == batt::Source::Battery);
    Sim c;
    c.run(4165, 120);  // looks like USB at boot
    CHECK(c.g.source() == batt::Source::External);
    for (int m = 0; m < 12; m++) c.run(4140 - m * 8.0f, 60);
    CHECK(c.g.source() == batt::Source::Battery);
}

TEST(battery_low_falls_faster) {
    Sim s;
    s.run(3750, 120);  // ~40 % (3.70 V loaded + sag)
    const int start = s.g.display(0);
    s.run(3400, 5 * 60);  // the cell collapsing near empty
    CHECK(s.g.display(0) < start - 15);  // hurries instead of 1 % a minute
    s.run(3300, 10 * 60);
    CHECK(s.g.display(0) <= 5);
}

TEST(battery_full_when_flat_on_usb) {
    // the P4 reads its IP5306's 4.20 V end voltage as ~4.16 V: under the CV threshold, yet full
    Sim s(80);
    s.run(4060, 120);  // on battery
    const int before = s.g.display(0);
    s.run(4161, 3, true);  // plugged into the PC
    CHECK(s.g.charging());
    CHECK(!s.g.full());
    s.run(4161, 8 * 60, true);  // flat for minutes
    CHECK(s.g.full());
    CHECK_EQ(s.g.target(), 100);
    s.run(4161, 30 * 60, true);
    CHECK_EQ(s.g.display(0), 100);
    CHECK(before < 100);
    // still charging (CC): the voltage keeps climbing - not "full"
    Sim c(80);
    c.run(3900, 120);
    for (int m = 0; m < 10; m++) c.run(4000 + m * 6.0f, 60, true);
    CHECK(!c.g.full());
    CHECK(c.g.target() < 100);
}

TEST(battery_charger_pin_proves_cell_present) {
    // Waveshare 1.54: BAT_CHARGE_PIN LOW while charging near CV (> 4.02 V) proves a battery is fitted + charging
    Sim s;
    s.run(4180, 5, false, true);
    CHECK(s.g.external());
    CHECK(s.g.present());
    CHECK(s.g.charging());
    CHECK(s.g.display(0) >= 0);
}
