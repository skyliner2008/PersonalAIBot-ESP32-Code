/**
 * @file BatteryGauge.h
 * @brief LiPo gauge from one ADC voltage (no fuel-gauge chip): USB / battery detection + a steady percentage (T170)
 *
 * The only thing the boards can measure is the battery terminal voltage, and that voltage lies twice:
 *  - on USB the charger holds the cell at its charge voltage (CV 4.20 V reads "100 %" within seconds of plugging in)
 *  - on battery the board's own current sags it below its resting voltage (a full cell reads ~90 % under load)
 * So the percentage is a slow estimate, not the raw curve: on USB it only climbs (≤ 1 % a minute), on battery it only
 * falls (≤ 1 % a minute, faster when near empty or far off), and the voltage step of a plug / unplug tells the two
 * apart (a board running with no battery cannot see an unplug: it switches off). `hostUsb` (the PC's USB frames on the
 * native USB port) settles it at once when the cable goes to a PC; a wall charger is found from the voltage step.
 *
 * Header-only and Arduino-free: host-tested (host_tests/test_battery.cpp). Copy: firmware-p4/src/util/BatteryGauge.h.
 */

#pragma once

#include <stdint.h>

namespace batt {

/** Resting LiPo voltage (mV) -> percent, piecewise linear. */
inline int lipoPercent(float mv) {
    static const uint16_t kCurve[][2] = {{4200, 100}, {4100, 90}, {4000, 80}, {3900, 65}, {3800, 50},
                                         {3700, 30},  {3600, 15}, {3500, 5},  {3300, 0}};
    if (mv >= kCurve[0][0]) return 100;
    for (unsigned i = 1; i < sizeof(kCurve) / sizeof(kCurve[0]); i++) {
        if (mv >= kCurve[i][0]) {
            const float v0 = kCurve[i][0], v1 = kCurve[i - 1][0];
            const float p0 = kCurve[i][1], p1 = kCurve[i - 1][1];
            return (int)(p0 + (mv - v0) * (p1 - p0) / (v1 - v0));
        }
    }
    return 0;
}

enum class Source : uint8_t { Unknown, External, Battery };

class Gauge {
public:
    static constexpr float kNoBatteryMv = 2500;  // below: nothing on the battery pin
    static constexpr float kFloatMv = 4160;      // at boot: at / above = a charger holds the pin (or no battery)
    static constexpr float kLoadedMv = 4020;     // sustained below while on USB = a real cell is charging (CC)
    static constexpr float kCvMv = 4170;         // on USB at / above = constant-voltage phase (nearly full)
    static constexpr float kStuckHighMv = 4190;  // "on battery" but this high for 30 s = a missed plug-in
    static constexpr float kUnplugMv = 40;       // drop below the slow level = unplugged
    static constexpr float kPlugMv = 60;         // rise above the slow level = plugged in
    static constexpr uint32_t kStepMs = 60000;   // the shown percent moves at most 1 % per minute ...
    static constexpr uint32_t kFastStepMs = 10000;  // ... or per 10 s when low (≤ 20 %) / far off

    /** @param sagMv typical voltage drop of this board's load on the cell (added back on battery) */
    explicit Gauge(float sagMv = 50) : _sagMv(sagMv) {}

    /** Feed once a second: `mv` = battery pin voltage (divider applied), `hostUsb` = a USB host is talking to us,
     *  `chargerActive` = hardware charger status pin says a cell is actively charging (implies USB + cell present). */
    void update(float mv, bool hostUsb, uint32_t nowMs, bool chargerActive = false) {
        if (chargerActive) {
            hostUsb = true;
            _present = true;  // active charging proves a cell is fitted, even near CV (> 4.02 V)
        }
        _hostUsb = hostUsb;
        if (mv < kNoBatteryMv) {
            const float sag = _sagMv;
            *this = Gauge(sag);
            _hostUsb = hostUsb;
            return;
        }
        _hist[_pos] = mv;
        _pos = (uint8_t)((_pos + 1) % kHist);
        if (_n < kHist) _n++;
        _fast = median();
        if (_slow < 0) {
            _slow = _avg = _env = _fast;
        } else {
            _slow += (_fast - _slow) / 20.0f;  // ~20 s
            _avg += (_fast - _avg) / 60.0f;    // ~1 min: the plug / unplug references
            // the resting level the percentage follows on battery: up within ~20 s, down over ~10 min - a speech or
            // Wi-Fi burst sags the cell for seconds, a real discharge takes hours
            // (faster below 3.7 V, where the curve is steep and an empty cell collapses within minutes)
            _env += (_fast - _env) / (_fast > _env ? 20.0f : (_env < 3700.0f ? 120.0f : 600.0f));
        }

        const bool hostLost = _hostWas && !hostUsb;
        _hostWas = hostUsb;
        if (_src == Source::Unknown) {
            if (_n < 3) return;
            _src = (hostUsb || _fast >= kFloatMv) ? Source::External : Source::Battery;
            if (_src == Source::Battery) _present = true;
        } else if (hostUsb) {
            if (_src != Source::External) toExternal();  // a PC talks to us: the cable is in
        } else if (hostLost && _src == Source::External) {
            toBattery();  // the PC's cable came out (a sleeping PC that still powers us: the stuck-high net)
        } else {
            detectSteps(nowMs);
        }
        sampleTrend(nowMs);
        if (_riseCountdown && --_riseCountdown == 0) {
            const float rise = _fast - _preAvg;  // charge voltage over the loaded cell, once it settled
            _riseMv = rise < 0 ? 0 : (rise > 250 ? 250 : rise);
        }
        if (_src == Source::External && _fast >= kNoBatteryMv && _fast < kLoadedMv) {
            if (_lowTicks < 10) _lowTicks++;
            if (_lowTicks >= 5) _present = true;  // a charger's float with no cell never sits this low
        } else {
            _lowTicks = 0;
        }
        stepPercent(nowMs);
    }

    /** What the status bar shows: percent, or -1 = "USB" (mode: 0 auto, 1 always %, 2 always USB). */
    int display(uint8_t mode) const {
        if (mode == 2 || _shown < 0) return -1;
        if (mode == 0 && !_present) return -1;  // USB with no battery: the charger's float is no percentage
        return _shown;
    }

    bool external() const { return _hostUsb || _src == Source::External; }
    /** On USB with a cell fitted (the status bar draws a bolt beside the percent). */
    bool charging() const { return _present && external(); }
    bool present() const { return _present; }
    Source source() const { return _src; }
    bool hostUsb() const { return _hostUsb; }
    float fastMv() const { return _fast; }
    float slowMv() const { return _slow; }
    float avgMv() const { return _avg; }
    float restMv() const { return _env; }
    float riseMv() const { return _riseMv; }
    bool full() const { return _full; }
    int shown() const { return _shown; }
    /** Where the percentage is heading right now. */
    int target() const {
        if (_fast < 0) return -1;
        if (external()) return (_fast >= kCvMv || _full) ? 100 : lipoPercent(_fast - _riseMv);
        return lipoPercent(_env + _sagMv);
    }

private:
    static constexpr uint8_t kHist = 5;
    static constexpr uint8_t kTrend = 6;          // minute samples of the falling-on-USB net
    static constexpr float kTrendDropMv = 20;
    static constexpr float kFullFlatMv = 4100;  // on USB, flat at / above this for the trend minutes = full
    static constexpr float kFlatMv = 6;

    float median() const {
        float v[kHist];
        for (uint8_t i = 0; i < _n; i++) v[i] = _hist[i];
        for (uint8_t i = 1; i < _n; i++) {  // insertion sort, at most 5
            const float x = v[i];
            int j = i - 1;
            while (j >= 0 && v[j] > x) {
                v[j + 1] = v[j];
                j--;
            }
            v[j + 1] = x;
        }
        return v[_n / 2];
    }

    void resetLevels() {
        _slow = _avg = _env = _fast;
        _upTicks = _downTicks = _highTicks = 0;
        _trendN = 0;
        _full = false;
    }

    void toExternal() {
        _preAvg = _avg;  // the loaded cell just before the charger lifted it
        _riseCountdown = 5;
        _src = Source::External;
        resetLevels();
    }

    void toBattery() {
        _src = Source::Battery;
        _present = true;  // a board with no cell switches off when the cable goes
        _riseCountdown = 0;
        resetLevels();
    }

    void detectSteps(uint32_t nowMs) {
        // plugged in: a rise over both slow levels (a speech dip recovering only gets back to them)
        float hiRef = _slow > _avg ? _slow : _avg;
        if (_env > hiRef) hiRef = _env;
        if (_src != Source::External && _fast >= hiRef + kPlugMv) {
            if (++_upTicks >= 3) {
                _present = true;  // a board with no cell would have been off before the plug
                toExternal();
                return;
            }
        } else {
            _upTicks = 0;
        }
        // unplugged: the charger's voltage falls away to the loaded cell
        const float loRef = _slow < _avg ? _slow : _avg;
        if (_src != Source::Battery && _fast <= loRef - kUnplugMv) {
            if (++_downTicks >= 3) {
                toBattery();
                return;
            }
        } else {
            _downTicks = 0;
        }
        // safety nets. A loaded cell cannot hold the charge voltage: a plug-in step was missed
        if (_src == Source::Battery && _fast >= kStuckHighMv) {
            if (++_highTicks >= 30) toExternal();
        } else {
            _highTicks = 0;
        }
        // a charger only holds or raises the voltage: falling steadily for minutes = an unplug step was missed
        if (_src == Source::External && _trendNew && _trendN == kTrend && _fast < kCvMv &&
            _trend[0] < _trend[kTrend - 1] - kTrendDropMv) {
            bool falling = true;
            for (uint8_t i = 0; i + 1 < kTrend; i++) falling = falling && _trend[i] < _trend[i + 1];
            if (falling) toBattery();
        }
    }

    /** On USB, once a minute: the last minutes of the slow level (full = flat near the top, falling = unplugged). */
    void sampleTrend(uint32_t nowMs) {
        _trendNew = false;
        if (_src != Source::External || (_trendN && nowMs - _trendAt < 60000)) return;
        _trendAt = nowMs;
        _trendNew = true;
        if (_trendN < kTrend) _trendN++;
        for (uint8_t i = kTrend - 1; i > 0; i--) _trend[i] = _trend[i - 1];
        _trend[0] = _avg;
        if (_trendN == kTrend && _fast >= kFullFlatMv) {
            float lo = _trend[0], hi = _trend[0];
            for (uint8_t i = 1; i < kTrend; i++) {
                if (_trend[i] < lo) lo = _trend[i];
                if (_trend[i] > hi) hi = _trend[i];
            }
            // charging (CC) keeps raising the voltage; flat for minutes near the top = the charger holds it at its
            // end voltage, however this board's ADC reads that (the P4 reads its IP5306's 4.20 V as ~4.16 V)
            if (hi - lo <= kFlatMv) _full = true;
        }
    }

    void stepPercent(uint32_t nowMs) {
        const int t = target();
        if (t < 0) return;
        if (_shown < 0) {
            _shown = t;
            _lastStep = nowMs;
            return;
        }
        const uint32_t since = nowMs - _lastStep;
        if (external()) {
            if (t > _shown && since >= kStepMs) {  // charging: climbs, never jumps
                _shown++;
                _lastStep = nowMs;
            } else if (t < _shown - 10 && since >= kStepMs) {  // a weak USB port losing to the load
                _shown--;
                _lastStep = nowMs;
            } else if (t <= _shown) {
                _lastStep = nowMs;  // the next step waits a full minute from when it is first due
            }
        } else {
            const bool hurry = t <= 20 || _shown - t > 15;
            if (t < _shown && since >= (hurry ? kFastStepMs : kStepMs)) {  // on battery: only falls
                _shown--;
                _lastStep = nowMs;
            } else if (t >= _shown) {
                _lastStep = nowMs;
            }
        }
    }

    float _sagMv;
    float _hist[kHist] = {};
    uint8_t _n = 0, _pos = 0;
    float _fast = -1, _slow = -1, _avg = -1, _env = -1;
    float _riseMv = 60;  // charge voltage over the cell's own (measured at each plug-in)
    Source _src = Source::Unknown;
    float _preAvg = 0;
    uint8_t _riseCountdown = 0;
    float _trend[kTrend] = {};
    uint8_t _trendN = 0;
    uint32_t _trendAt = 0;
    bool _trendNew = false, _full = false;
    uint8_t _upTicks = 0, _downTicks = 0, _lowTicks = 0, _highTicks = 0;
    bool _present = false, _hostUsb = false, _hostWas = false;
    int _shown = -1;
    uint32_t _lastStep = 0;
};

}  // namespace batt
