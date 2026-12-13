/**
 * @file KeyFacts.h
 * @brief T226: the numbers that matter in what the AI says ("+$154.30", "TP 58 ไม้", "29.8°C") - picked out of the
 *        spoken words for the floating fact box (ui/FactBox), so a figure missed by ear or in the subtitle stays on
 *        the screen a few seconds.
 *
 * Pure (no Arduino), shared by FaceScreen (S3 + P4) and host_tests. Works on the transcript (Thai + English, UTF-8):
 * a number in digits plus the word after it (the unit) and the words just before it (a sign: บวก / ลบ / กำไร / ขาดทุน,
 * a TP / SL). Numbers written in Thai words are not read. A bare number is kept only when it looks like a price
 * (a decimal point or thousands commas) or sits next to TP / SL / ราคา - not years, dates, timeframes (M15, H4, PM2.5).
 */
#pragma once

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

namespace keyfacts {

enum class Icon : uint8_t { Number, Money, Up, Down, Percent, Target, Stop, Temp, Clock, Count, Distance, Fuel, Rain };

struct Fact {
    Icon icon = Icon::Number;
    int8_t sign = 0;   // +1 a gain (green), -1 a loss (red), 0 neither
    std::string text;  // "+$154.30", "TP 58 ไม้", "29.8°C"
};

namespace detail {

inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool starts(const char* p, const char* w) { return strncmp(p, w, strlen(w)) == 0; }

/** Where `w` last starts inside s[from, to); -1 = not there. */
inline long lastIn(const char* s, size_t from, size_t to, const char* w) {
    const size_t n = strlen(w);
    if (to < from + n) return -1;
    for (size_t i = to - n + 1; i-- > from;) {
        if (memcmp(s + i, w, n) == 0) return (long)i;
    }
    return -1;
}

inline bool endsWithAt(const char* s, long at, const char* w) {
    const size_t n = strlen(w);
    return at >= (long)n && memcmp(s + at - n, w, n) == 0;
}

/** "1154" -> "1,154" (4 digits or more). */
inline std::string group(const std::string& ip) {
    if (ip.size() < 4) return ip;
    std::string o;
    for (size_t i = 0; i < ip.size(); i++) {
        if (i && (ip.size() - i) % 3 == 0) o += ',';
        o += ip[i];
    }
    return o;
}

enum class Unit : uint8_t { None, Usd, Baht, BahtLitre, Pct, R, Temp, Count, Km, Min, Hour, Litre, Mm, ThaiTime };

struct UnitWord {
    const char* w;
    Unit u;
};

/** The unit at p (spaces skipped by the caller); `len` gets its length. */
inline Unit unitAt(const char* p, size_t& len) {
    static const UnitWord kUnits[] = {
        {"ดอลลาร์", Unit::Usd}, {"ดอลล่าร์", Unit::Usd}, {"เหรียญ", Unit::Usd}, {"USD", Unit::Usd}, {"usd", Unit::Usd},
        {"บาทต่อลิตร", Unit::BahtLitre}, {"บาท/ลิตร", Unit::BahtLitre}, {"บาท", Unit::Baht},
        {"เปอร์เซ็นต์", Unit::Pct}, {"%", Unit::Pct}, {"อาร์", Unit::R},
        {"องศา", Unit::Temp}, {"°", Unit::Temp},
        {"ไม้", Unit::Count}, {"ครั้ง", Unit::Count},
        {"กิโลเมตร", Unit::Km}, {"กม", Unit::Km}, {"km", Unit::Km},
        {"นาที", Unit::Min}, {"ชั่วโมง", Unit::Hour}, {"ชม.", Unit::Hour},
        {"ลิตร", Unit::Litre}, {"มิลลิเมตร", Unit::Mm}, {"มม", Unit::Mm},
        {"น.", Unit::ThaiTime},
    };
    for (const UnitWord& k : kUnits) {
        if (starts(p, k.w)) {
            len = strlen(k.w);
            return k.u;
        }
    }
    if (p[0] == 'R' && !alpha(p[1])) {  // "15.47R"
        len = 1;
        return Unit::R;
    }
    len = 0;
    return Unit::None;
}

/** The sign the words in s[from, to) give the number after them: the nearest of บวก / กำไร (+), ลบ / ขาดทุน / เสีย (-). */
inline int8_t signWords(const char* s, size_t from, size_t to) {
    long best = -1;
    int8_t sign = 0;
    auto take = [&](const char* w, int8_t sg, const char* notAfter, const char* notAfter2) {
        const long at = lastIn(s, from, to, w);
        if (at < 0 || at <= best) return;
        if ((notAfter && endsWithAt(s, at, notAfter)) || (notAfter2 && endsWithAt(s, at, notAfter2))) return;  // ทำกำไร = TP
        best = at, sign = sg;
    };
    take("บวก", +1, nullptr, nullptr);
    take("กำไร", +1, "ทำ", nullptr);
    take("ลบ", -1, nullptr, nullptr);
    take("ขาดทุน", -1, "ตัด", "หยุด");  // ตัดขาดทุน / หยุดขาดทุน = SL
    take("เสีย", -1, nullptr, nullptr);
    take("ลดลง", -1, nullptr, nullptr);
    take("ปรับลง", -1, nullptr, nullptr);
    take("เพิ่มขึ้น", +1, nullptr, nullptr);
    take("ปรับขึ้น", +1, nullptr, nullptr);
    return sign;
}

/** +1 = a TP said just before (TP / เป้า / ทำกำไร), -1 = an SL (SL / ตัดขาดทุน / หยุดขาดทุน / จุดตัด), 0 neither. */
inline int8_t levelWords(const char* s, size_t from, size_t to) {
    long best = -1;
    int8_t lv = 0;
    for (const char* w : {"TP", "เป้า", "ทำกำไร"}) {
        const long at = lastIn(s, from, to, w);
        if (at > best) best = at, lv = +1;
    }
    for (const char* w : {"SL", "ตัดขาดทุน", "หยุดขาดทุน", "จุดตัด"}) {
        const long at = lastIn(s, from, to, w);
        if (at > best) best = at, lv = -1;
    }
    return lv;
}

}  // namespace detail

/** `rest` (to the end of the text) could still become a unit / multiplier when more words come ("ดอล" ...). */
inline bool mayGrow(const char* rest) {
    const size_t n = strlen(rest);
    if (n == 0) return true;
    for (const char* w : {"ดอลลาร์", "ดอลล่าร์", "เหรียญ", "USD", "บาทต่อลิตร", "บาท/ลิตร", "เปอร์เซ็นต์", "อาร์", "องศา", "ครั้ง",
                          "กิโลเมตร", "นาที", "ชั่วโมง", "ชม.", "ลิตร", "มิลลิเมตร", "ล้าน", "แสน", "หมื่น", "พัน", "น."}) {
        if (n < strlen(w) && strncmp(rest, w, n) == 0) return true;
    }
    return false;
}

/** Every fact in `s`, in the order said (each text once). `open`: more words may follow (the AI is still talking) -
 *  a number at the very end waits for its unit ("TP ไป 58" + "ไม้" a moment later = "TP 58 ไม้", not "TP 58"). */
inline std::vector<Fact> extract(const char* s, bool open = false) {
    using namespace detail;
    std::vector<Fact> out;
    if (!s) return out;
    const size_t len = strlen(s);
    size_t prevEnd = 0;  // the words before a number are looked at back to the number before it
    for (size_t i = 0; i < len;) {
        if (!digit(s[i])) {
            i++;
            continue;
        }
        if (i > 0 && (alpha(s[i - 1]) || s[i - 1] == '.' || s[i - 1] == ',' || s[i - 1] == '/' || s[i - 1] == ':')) {
            while (i < len && (digit(s[i]) || s[i] == '.' || s[i] == ',')) i++;  // M15, H4, PM2.5, 19/11
            prevEnd = i;
            continue;
        }
        // ---- the number
        size_t j = i;
        std::string ip, fp;
        bool commas = false;
        while (j < len) {
            if (digit(s[j])) {
                ip += s[j++];
            } else if (s[j] == ',' && j + 3 < len + 0 && digit(s[j + 1]) && digit(s[j + 2]) && digit(s[j + 3]) &&
                       (j + 4 >= len || !digit(s[j + 4]))) {
                commas = true;
                j++;
            } else {
                break;
            }
        }
        if (j < len && s[j] == '/') {  // a date (19/11, 19/11/2026)
            while (j < len && (digit(s[j]) || s[j] == '/')) j++;
            prevEnd = i = j;
            continue;
        }
        bool clock = false;
        if (j + 2 < len + 0 && s[j] == ':' && digit(s[j + 1]) && digit(s[j + 2]) && ip.size() <= 2) {  // 14:30
            fp.assign(s + j + 1, 2);
            j += 3;
            clock = true;
        } else if (j + 1 < len && s[j] == '.' && digit(s[j + 1])) {
            j++;
            while (j < len && digit(s[j])) fp += s[j++];
        }
        if (open && (j >= len || (j + 1 >= len && (s[j] == '.' || s[j] == ',' || s[j] == ':')))) break;  // "15." ...
        if (j < len && (alpha(s[j]) && s[j] != 'R')) {  // 15m, 4h, 2026a ...
            while (j < len && (alpha(s[j]) || digit(s[j]))) j++;
            prevEnd = i = j;
            continue;
        }
        // ---- what is in front: a currency sign, + / -
        size_t start = i;
        char cur = 0;
        if (start >= 1 && s[start - 1] == '$') cur = '$', start--;
        else if (start >= 3 && memcmp(s + start - 3, "฿", 3) == 0) cur = 'B', start -= 3;
        int8_t sign = 0;
        if (start >= 1 && s[start - 1] == '+') sign = +1;
        else if (start >= 1 && s[start - 1] == '-') sign = -1;
        else if (start >= 3 && memcmp(s + start - 3, "−", 3) == 0) sign = -1;
        const size_t from = std::max(prevEnd, start > 48 ? start - 48 : (size_t)0);
        if (!sign) sign = signWords(s, from, start);
        const int8_t level = levelWords(s, start > 30 ? std::max(prevEnd, start - 30) : prevEnd, start);
        // ---- what follows: a multiplier, a unit
        const char* p = s + j;
        while (*p == ' ') p++;
        std::string mult;
        for (int k = 0; k < 2; k++) {
            const char* m = nullptr;
            for (const char* w : {"ล้าน", "แสน", "หมื่น", "พัน"}) {
                if (starts(p, w)) m = w;
            }
            if (!m) break;
            mult += mult.empty() ? " " : "";
            mult += m;
            p += strlen(m);
            while (*p == ' ') p++;
        }
        if (open && mayGrow(p)) break;  // its unit has not been said yet
        size_t ulen = 0;
        Unit unit = unitAt(p, ulen);
        if (cur) {  // "$154" / "฿35" - a money word after it is eaten ("$154 ดอลลาร์"), anything else is not its unit
            const Unit sym = cur == '$' ? Unit::Usd : Unit::Baht;
            if (unit == Unit::BahtLitre && sym == Unit::Baht) {
            } else if (unit == Unit::Usd || unit == Unit::Baht) {
                unit = sym;
            } else {
                unit = sym, ulen = 0;
            }
        }
        const char* end = p + ulen;
        i = (size_t)(end - s) > j ? (size_t)(end - s) : j;
        prevEnd = i;

        std::string num = group(ip) + (fp.empty() ? "" : "." + fp);
        const bool zero = ip.find_first_not_of('0') == std::string::npos && fp.find_first_not_of('0') == std::string::npos;
        const char* sg = sign > 0 ? "+" : (sign < 0 ? "-" : "");
        Fact f;
        if (clock || (unit == Unit::ThaiTime && ip.size() <= 2 && fp.size() == 2)) {
            f.icon = Icon::Clock;
            f.text = ip + ":" + fp;
            if (f.text.size() == 4) f.text = "0" + f.text;
        } else {
            switch (unit) {
                case Unit::Usd:
                    f.icon = level > 0 ? Icon::Target : (level < 0 ? Icon::Stop : Icon::Money), f.sign = sign;
                    f.text = std::string(level > 0 ? "TP " : (level < 0 ? "SL " : "")) + sg + "$" + num + mult;
                    break;
                case Unit::Baht:
                    f.icon = Icon::Money, f.sign = sign;
                    f.text = std::string(sg) + "฿" + num + mult;
                    break;
                case Unit::BahtLitre:
                    f.icon = Icon::Fuel;
                    f.text = num + " บาท/ลิตร";
                    break;
                case Unit::Pct:
                    f.icon = Icon::Percent, f.sign = sign;
                    f.text = std::string(sg) + num + "%";
                    break;
                case Unit::R:
                    f.icon = sign > 0 ? Icon::Up : (sign < 0 ? Icon::Down : Icon::Number), f.sign = sign;
                    f.text = std::string(sg) + num + "R";
                    break;
                case Unit::Temp:
                    f.icon = Icon::Temp;
                    f.text = std::string(sign < 0 ? "-" : "") + num + "°C";
                    break;
                case Unit::Count:
                    if (zero) continue;
                    f.icon = level > 0 ? Icon::Target : (level < 0 ? Icon::Stop : Icon::Count);
                    f.text = std::string(level > 0 ? "TP " : (level < 0 ? "SL " : "")) + num + mult +
                             (starts(p, "ไม้") ? " ไม้" : " ครั้ง");
                    break;
                case Unit::Km: f.icon = Icon::Distance, f.text = num + " กม."; break;
                case Unit::Min: f.icon = Icon::Clock, f.text = num + " นาที"; break;
                case Unit::Hour: f.icon = Icon::Clock, f.text = num + " ชม."; break;
                case Unit::Litre: f.icon = Icon::Fuel, f.text = num + " ลิตร"; break;
                case Unit::Mm: f.icon = Icon::Rain, f.text = num + " มม."; break;
                default: {
                    // a bare number: a price (decimals / commas), or a level said with TP / SL / ราคา
                    const bool priceLike = !fp.empty() || commas || !mult.empty();
                    const bool named = level != 0 || (lastIn(s, from, start, "ราคา") >= 0 && ip.size() >= 2);
                    if (zero || !(priceLike || named) || (ip.size() == 4 && fp.empty() && !commas && !level &&
                                                          ip >= "1900" && ip <= "2100")) {  // a year
                        continue;
                    }
                    f.icon = level > 0 ? Icon::Target : (level < 0 ? Icon::Stop : Icon::Number);
                    f.text = std::string(level > 0 ? "TP " : (level < 0 ? "SL " : "")) + sg + num + mult;
                    f.sign = level ? 0 : sign;
                    break;
                }
            }
        }
        bool dup = false;
        for (const Fact& o : out) dup |= o.text == f.text;
        if (!dup) out.push_back(f);
    }
    return out;
}

}  // namespace keyfacts
