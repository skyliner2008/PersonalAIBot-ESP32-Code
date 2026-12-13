/**
 * @file TuyaSign.h
 * @brief T253: request signing of the Tuya Cloud OpenAPI (Smart Life devices) - header-only, host tested with the
 *        two worked examples of Tuya's "Sign Requests for Cloud Authorization" page
 * @see ../agent/SmartHome.h · developer.tuya.com/en/docs/iot/new-singnature
 *
 *   stringToSign = METHOD "\n" sha256hex(body) "\n" signatureHeaders "\n" url
 *       signatureHeaders = "key:value\n" for each header named in Signature-Headers ("" = none)
 *       url = path + "?" + query sorted by key (no "?" without a query)
 *   token request:  sign = HEX(HMAC-SHA256(secret, clientId + t + nonce + stringToSign))
 *   other requests: sign = HEX(HMAC-SHA256(secret, clientId + accessToken + t + nonce + stringToSign))
 *   (upper-case hex; t = the 13-digit millisecond time, also sent as the `t` header)
 */

#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "Sha256.h"

namespace tuya {

inline std::string hex(const uint8_t* p, size_t n, bool upper) {
    const char* d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

inline std::string sha256Hex(const std::string& body) {
    sha256::Hash h;
    h.update(body.data(), body.size());
    uint8_t out[32];
    h.finish(out);
    return hex(out, 32, false);
}

/** path + "?" + key=value pairs sorted by key (values as given: Tuya signs them un-encoded). */
inline std::string sortedUrl(const std::string& path, std::vector<std::pair<std::string, std::string>> query) {
    if (query.empty()) return path;
    std::sort(query.begin(), query.end());
    std::string u = path + "?";
    for (size_t i = 0; i < query.size(); i++) {
        if (i) u += '&';
        u += query[i].first + "=" + query[i].second;
    }
    return u;
}

inline std::string stringToSign(const std::string& method, const std::string& body, const std::string& signatureHeaders,
                                const std::string& url) {
    return method + "\n" + sha256Hex(body) + "\n" + signatureHeaders + "\n" + url;
}

/** accessToken "" = the token request itself. */
inline std::string sign(const std::string& clientId, const std::string& secret, const std::string& accessToken,
                        const std::string& t, const std::string& nonce, const std::string& toSign) {
    const std::string msg = clientId + accessToken + t + nonce + toSign;
    uint8_t mac[32];
    sha256::hmac(secret.data(), secret.size(), msg.data(), msg.size(), mac);
    return hex(mac, 32, true);
}

/** The API host of a data center: "sg" (Singapore - Thai Smart Life accounts since 2025-06), "us" (Western America),
 *  "us-e", "eu", "eu-w", "in", "cn"; nullptr = unknown. */
inline const char* hostFor(const std::string& region) {
    static const struct {
        const char* region;
        const char* host;
    } kHosts[] = {
        {"us", "openapi.tuyaus.com"},      {"us-e", "openapi-ueaz.tuyaus.com"}, {"eu", "openapi.tuyaeu.com"},
        {"eu-w", "openapi-weaz.tuyaeu.com"}, {"in", "openapi.tuyain.com"},      {"cn", "openapi.tuyacn.com"},
        {"sg", "openapi-sg.iotbing.com"},
    };
    for (const auto& h : kHosts) {
        if (region == h.region) return h.host;
    }
    return nullptr;
}

/** A Smart Life category code in Thai ("" = not one we name). */
inline const char* categoryThai(const std::string& c) {
    static const struct {
        const char* code;
        const char* thai;
    } kCats[] = {
        {"kg", "สวิตช์"},
        {"cz", "ปลั๊ก"},
        {"pc", "ปลั๊กพ่วง"},
        {"tdq", "เบรกเกอร์"},
        {"dj", "หลอดไฟ"},
        {"dd", "ไฟเส้น"},
        {"xdd", "ไฟเพดาน"},
        {"fwd", "ไฟบรรยากาศ"},
        {"dc", "ไฟเส้น"},
        {"tgkg", "สวิตช์หรี่ไฟ"},
        {"tgq", "ตัวหรี่ไฟ"},
        {"cl", "ม่าน"},
        {"clkg", "สวิตช์ม่าน"},
        {"fs", "พัดลม"},
        {"kt", "แอร์"},
        {"ktkzq", "ตัวควบคุมแอร์"},
        {"wk", "ตัวควบคุมอุณหภูมิ"},
        {"kj", "เครื่องฟอกอากาศ"},
        {"cs", "เครื่องลดความชื้น"},
        {"jsq", "เครื่องทำความชื้น"},
        {"qn", "ฮีตเตอร์"},
        {"rs", "เครื่องทำน้ำอุ่น"},
        {"sd", "หุ่นยนต์ดูดฝุ่น"},
        {"ckmkzq", "ประตูโรงรถ"},
        {"wsdcg", "เซนเซอร์อุณหภูมิ/ความชื้น"},
        {"mcs", "เซนเซอร์ประตู/หน้าต่าง"},
        {"pir", "เซนเซอร์ตรวจจับคน"},
        {"ywbj", "เครื่องตรวจควัน"},
        {"sj", "เซนเซอร์น้ำรั่ว"},
        {"rqbj", "เครื่องตรวจแก๊ส"},
        {"wnykq", "ฮับรีโมต IR"},
        {"infrared_ac", "แอร์ (รีโมต IR)"},
        {"infrared_tv", "ทีวี (รีโมต IR)"},
        {"infrared_fan", "พัดลม (รีโมต IR)"},
        {"infrared_stb", "กล่องรับสัญญาณ (รีโมต IR)"},
        {"infrared_box", "กล่องทีวี (รีโมต IR)"},
        {"infrared_air_purifier", "เครื่องฟอกอากาศ (รีโมต IR)"},
        {"infrared_projector", "โปรเจกเตอร์ (รีโมต IR)"},
        {"infrared_audio", "เครื่องเสียง (รีโมต IR)"},
        {"infrared_light", "ไฟ (รีโมต IR)"},
        {"infrared_water_heater", "เครื่องทำน้ำอุ่น (รีโมต IR)"},
        {"qt", "อุปกรณ์ IR"},
    };
    for (const auto& k : kCats) {
        if (c == k.code) return k.thai;
    }
    return "";
}

/** The on/off code of channel `n` (1..): "switch_<n>"; with no numbered ones, "switch" / "switch_led". */
inline std::string switchCode(const std::vector<std::string>& codes, int n) {
    const std::string numbered = "switch_" + std::to_string(n < 1 ? 1 : n);
    for (const std::string& c : codes) {
        if (c == numbered) return c;
    }
    if (n <= 1) {
        for (const char* plain : {"switch", "switch_led", "switch_1", "power"}) {
            for (const std::string& c : codes) {
                if (c == plain) return c;
            }
        }
    }
    return "";
}

/** How many numbered channels ("switch_1" .. "switch_8") a device has. */
inline int channelCount(const std::vector<std::string>& codes) {
    int n = 0;
    for (const std::string& c : codes) {
        if (c.size() > 7 && c.compare(0, 7, "switch_") == 0) {
            const std::string tail = c.substr(7);
            if (tail.size() == 1 && tail[0] >= '1' && tail[0] <= '8') n = std::max(n, tail[0] - '0');
        }
    }
    return n;
}

inline bool hasCode(const std::vector<std::string>& codes, const char* name) {
    for (const std::string& c : codes) {
        if (c == name) return true;
    }
    return false;
}

inline std::string brightCode(const std::vector<std::string>& codes) {
    if (hasCode(codes, "bright_value_v2")) return "bright_value_v2";
    if (hasCode(codes, "bright_value")) return "bright_value";
    return "";
}

inline std::string tempCode(const std::vector<std::string>& codes) {
    if (hasCode(codes, "temp_value_v2")) return "temp_value_v2";
    if (hasCode(codes, "temp_value")) return "temp_value";
    return "";
}

inline std::string colourCode(const std::vector<std::string>& codes) {
    if (hasCode(codes, "colour_data_v2")) return "colour_data_v2";
    if (hasCode(codes, "colour_data")) return "colour_data";
    return "";
}

inline bool isIrHubCat(const std::string& c) { return c == "wnykq"; }
inline bool isIrAcCat(const std::string& c) { return c == "infrared_ac"; }
inline bool isIrRemoteCat(const std::string& c) { return c.compare(0, 9, "infrared_") == 0 || c == "qt"; }
inline bool isWifiAcCat(const std::string& c) { return c == "kt" || c == "ktkzq"; }

/** Brightness 1..100 % <-> Tuya raw (v2: 10..1000, v1: 25..255). */
inline int brightToRaw(int pct, bool v2) {
    pct = std::max(1, std::min(100, pct));
    return v2 ? (10 + (pct - 1) * 990 / 99) : (25 + (pct - 1) * 230 / 99);
}
inline int brightFromRaw(int raw, bool v2) {
    const int lo = v2 ? 10 : 25, hi = v2 ? 1000 : 255;
    raw = std::max(lo, std::min(hi, raw));
    return 1 + (raw - lo) * 99 / (hi - lo);
}

/** Color temperature 0..100 % (0 = warm 2700K, 100 = cool 6500K) <-> Tuya raw (v2: 0..1000, v1: 0..255). */
inline int tempToRaw(int pct, bool v2) {
    pct = std::max(0, std::min(100, pct));
    return v2 ? (pct * 10) : (pct * 255 / 100);
}
inline int tempFromRaw(int raw, bool v2) {
    const int hi = v2 ? 1000 : 255;
    raw = std::max(0, std::min(hi, raw));
    return (raw * 100 + hi / 2) / hi;
}

inline std::string normWord(const std::string& in) {
    std::string s;
    for (unsigned char ch : in) {
        if (ch == ' ' || ch == '-' || ch == '_') continue;
        s += (ch & 0x80) ? (char)ch : (char)std::tolower(ch);
    }
    return s;
}

struct ColorSpec {
    bool isWhite = false;
    int tempPct = 50;  // 0 = warm (2700K), 100 = cool (6500K)
    int h = 0, s = 1000, v = 1000;
};

/** Parse color name (EN/TH), white temperature (warm/neutral/cool/2700K..6500K), or #RRGGBB hex. */
inline bool parseColor(const std::string& input, ColorSpec& out) {
    out = ColorSpec();
    const std::string w = normWord(input);
    if (w.empty()) return false;
    // Kelvin like "2700k", "4000k", "6500k"
    if (w.size() >= 4 && w.back() == 'k') {
        char* end = nullptr;
        const long k = std::strtol(w.c_str(), &end, 10);
        if (end && *end == 'k' && end[1] == '\0' && k >= 1500 && k <= 10000) {
            const long cl = std::max(2700L, std::min(6500L, k));
            out.isWhite = true;
            out.tempPct = (int)((cl - 2700) * 100 / (6500 - 2700));
            return true;
        }
    }
    // White / color temperature words
    static const struct {
        const char* name;
        int pct;
    } kWhites[] = {
        {"warm", 0},       {"warmwhite", 0},  {"วอร์ม", 0},      {"วอร์มไวท์", 0}, {"เหลืองนวล", 0},
        {"อบอุ่น", 0},     {"ส้มนวล", 0},     {"neutral", 50},   {"natural", 50},  {"soft", 50},
        {"softwhite", 50}, {"กลาง", 50},      {"ขาวนวล", 50},    {"ธรรมชาติ", 50}, {"cool", 100},
        {"coolwhite", 100}, {"daylight", 100}, {"white", 100},   {"ขาว", 100},     {"เดย์ไลท์", 100},
        {"คูลไวท์", 100},  {"ขาวเย็น", 100},  {"ขาวสว่าง", 100},
    };
    for (const auto& x : kWhites) {
        if (w == x.name) {
            out.isWhite = true;
            out.tempPct = x.pct;
            return true;
        }
    }
    // Named RGB colors (EN + TH)
    static const struct {
        const char* name;
        int h;
    } kHues[] = {
        {"red", 0},      {"แดง", 0},        {"orange", 30},    {"ส้ม", 30},       {"yellow", 55},
        {"เหลือง", 55},  {"green", 120},    {"เขียว", 120},    {"cyan", 180},     {"teal", 180},
        {"ฟ้าอ่อน", 180}, {"เขียวอมฟ้า", 180}, {"sky", 205},     {"lightblue", 205}, {"ฟ้า", 205},
        {"blue", 240},   {"น้ำเงิน", 240},  {"purple", 280},   {"violet", 280},   {"ม่วง", 280},
        {"pink", 320},   {"magenta", 320},  {"ชมพู", 320},
    };
    for (const auto& x : kHues) {
        if (w == x.name) {
            out.isWhite = false;
            out.h = x.h;
            out.s = 1000;
            out.v = 1000;
            return true;
        }
    }
    // #RRGGBB or RRGGBB hex
    std::string hx = (!w.empty() && w[0] == '#') ? w.substr(1) : w;
    if (hx.size() == 6) {
        for (char c : hx) {
            if (!std::isxdigit((unsigned char)c)) return false;
        }
        const unsigned long rgb = std::strtoul(hx.c_str(), nullptr, 16);
        const double r = ((rgb >> 16) & 255) / 255.0;
        const double g = ((rgb >> 8) & 255) / 255.0;
        const double b = (rgb & 255) / 255.0;
        const double mx = std::max(r, std::max(g, b));
        const double mn = std::min(r, std::min(g, b));
        const double d = mx - mn;
        double h = 0.0;
        if (d > 1e-6) {
            if (mx == r) h = 60.0 * std::fmod((g - b) / d + 6.0, 6.0);
            else if (mx == g) h = 60.0 * ((b - r) / d + 2.0);
            else h = 60.0 * ((r - g) / d + 4.0);
        }
        out.isWhite = false;
        out.h = std::max(0, std::min(360, (int)std::lround(h)));
        out.s = std::max(0, std::min(1000, (int)std::lround((mx > 1e-6 ? d / mx : 0.0) * 1000.0)));
        out.v = std::max(10, std::min(1000, (int)std::lround(mx * 1000.0)));
        return true;
    }
    return false;
}

/** Tuya v1 colour_data format: 12 lowercase hex chars hhhhssssvvvv (h 0..360, s/v 0..255). */
inline std::string colourV1Hex(int h, int s1000, int v1000) {
    char b[16];
    const int sv = std::max(0, std::min(255, s1000 * 255 / 1000));
    const int vv = std::max(10, std::min(255, v1000 * 255 / 1000));
    std::snprintf(b, sizeof(b), "%04x%04x%04x", std::max(0, std::min(360, h)), sv, vv);
    return b;
}

/** Tuya IR AC mode enum (0=cool, 1=heat, 2=auto, 3=fan, 4=dry), -1 if unknown. */
inline int acModeCode(const std::string& in) {
    const std::string w = normWord(in);
    if (w == "0" || w == "cool" || w == "cold" || w == "เย็น" || w == "ทำความเย็น") return 0;
    if (w == "1" || w == "heat" || w == "warm" || w == "ร้อน" || w == "อุ่น" || w == "ทำความร้อน") return 1;
    if (w == "2" || w == "auto" || w == "อัตโนมัติ" || w == "ออโต้") return 2;
    if (w == "3" || w == "fan" || w == "wind" || w == "พัดลม" || w == "ลม") return 3;
    if (w == "4" || w == "dry" || w == "dehumidify" || w == "แห้ง" || w == "ลดความชื้น") return 4;
    return -1;
}

inline const char* acModeName(int m) {
    static const char* const kNames[] = {"cool", "heat", "auto", "fan", "dry"};
    return (m >= 0 && m <= 4) ? kNames[m] : "";
}

/** Tuya IR AC fan enum (0=auto, 1=low, 2=medium, 3=high), -1 if unknown. */
inline int acFanCode(const std::string& in) {
    const std::string w = normWord(in);
    if (w == "0" || w == "auto" || w == "อัตโนมัติ" || w == "ออโต้") return 0;
    if (w == "1" || w == "low" || w == "quiet" || w == "slow" || w == "เบา" || w == "ต่ำ" || w == "ช้า") return 1;
    if (w == "2" || w == "medium" || w == "mid" || w == "middle" || w == "med" || w == "กลาง" || w == "ปานกลาง") return 2;
    if (w == "3" || w == "high" || w == "fast" || w == "turbo" || w == "max" || w == "แรง" || w == "สูง" || w == "เร็ว") return 3;
    return -1;
}

inline const char* acFanName(int f) {
    static const char* const kNames[] = {"auto", "low", "medium", "high"};
    return (f >= 0 && f <= 3) ? kNames[f] : "";
}

/** Human-readable capability list (`can`) so the AI knows what each device can be commanded to do. */
inline std::vector<std::string> capabilities(const std::string& cat, const std::vector<std::string>& codes) {
    std::vector<std::string> out;
    if (isIrHubCat(cat)) {
        out.push_back("ir_hub (controls paired IR devices; do not switch directly)");
        return out;
    }
    if (isIrAcCat(cat)) {
        out.push_back("on/off");
        out.push_back("temperature (17-30 C)");
        out.push_back("mode (cool/heat/auto/fan/dry)");
        out.push_back("fan (auto/low/medium/high)");
        return out;
    }
    if (isIrRemoteCat(cat)) {
        out.push_back("ir_remote (use action=read for keys, then set with code=<key>)");
        return out;
    }
    const int n = channelCount(codes);
    if (n > 1) {
        out.push_back("on/off/toggle (channel 1-" + std::to_string(n) + " or 0=all)");
    } else if (!switchCode(codes, 1).empty()) {
        out.push_back("on/off/toggle");
    }
    if (!brightCode(codes).empty()) out.push_back("brightness (1-100%)");
    if (!tempCode(codes).empty()) out.push_back("color_temp (warm/neutral/cool or 2700K-6500K)");
    if (!colourCode(codes).empty()) out.push_back("color (red/green/blue/yellow/orange/purple/pink/cyan or #RRGGBB)");
    if (isWifiAcCat(cat) || hasCode(codes, "temp_set")) {
        out.push_back("temperature (16-30 C)");
        if (hasCode(codes, "mode")) out.push_back("mode (cool/heat/auto/fan/dry)");
        if (hasCode(codes, "wind_speed") || hasCode(codes, "fan_speed") || hasCode(codes, "fan_speed_enum"))
            out.push_back("fan (auto/low/medium/high)");
    }
    if (hasCode(codes, "control") || hasCode(codes, "percent_control")) out.push_back("curtain (code=control/percent_control)");
    if (hasCode(codes, "cur_power") || hasCode(codes, "cur_voltage") || hasCode(codes, "cur_current"))
        out.push_back("power_meter");
    if (out.empty() && !codes.empty()) out.push_back("read_only_sensor");
    return out;
}

}  // namespace tuya
