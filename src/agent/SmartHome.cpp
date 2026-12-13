/**
 * @file SmartHome.cpp
 * @brief T253: Smart Life / Tuya Wi-Fi devices through the Tuya Cloud OpenAPI - see SmartHome.h
 *
 * Calls (developer.tuya.com, "IoT Core"): GET /v1.0/token?grant_type=1 (simple mode, cached ~2 h) ·
 * the devices of the linked app account: GET /v1.0/iot-01/associated-users/devices?size=50, else
 * GET /v1.0/devices?page_no=1&page_size=50 · GET /v1.0/devices/{id}/status · POST /v1.0/devices/{id}/commands.
 * Every request is signed (util/TuyaSign.h) with headers client_id / sign / t / sign_method (+ access_token).
 * One TLS connection per tool call (HTTPClient reuse): the token + the command + the read-back.
 */

#include "SmartHome.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <sys/time.h>

#include <atomic>
#include <string>
#include <utility>
#include <vector>

#include "../app/SecretBox.h"
#include "../util/JsonAlloc.h"
#include "../util/TuyaSign.h"
#include "WebTools.h"
#if defined(BOARD_XMINI_C3)
#include "../ai/NetHold.h"  // T255: the Xmini-C3 copy (no PSRAM) - see run()
#endif

namespace smarthome {
namespace {

const char* kNs = "tuya";            // NVS: id (Access ID), rg (region), sec (the sealed Access Secret)
const char* kSealName = "tuya_sec";  // SecretBox's additional data: the blob opens only as this field

std::atomic<int8_t> sConfigured{-1};  // -1 = not read yet
std::atomic<uint32_t> sGen{1};        // bumped by setKeys / clearKeys: drops the token / list of the old keys
portMUX_TYPE sErrMux = portMUX_INITIALIZER_UNLOCKED;
char sLastErr[160] = "";

void setLastErr(const char* e) {
    portENTER_CRITICAL(&sErrMux);
    snprintf(sLastErr, sizeof(sLastErr), "%s", e ? e : "");
    portEXIT_CRITICAL(&sErrMux);
}

struct Keys {
    std::string id, secret, region, host;
};

bool loadKeys(Keys& k) {
    Preferences p;
    if (!p.begin(kNs, true)) return false;  // never set: the namespace does not exist
    k.id = p.getString("id", "").c_str();
    k.region = p.getString("rg", "us").c_str();
    uint8_t blob[160];
    const size_t n = p.getBytesLength("sec") <= sizeof(blob) ? p.getBytes("sec", blob, sizeof(blob)) : 0;
    p.end();
    if (k.id.empty() || !n || !secretbox::begin()) return false;
    char plain[96];
    const bool ok = secretbox::open(kSealName, blob, n, plain, sizeof(plain));
    if (ok) k.secret = plain;
    memset(plain, 0, sizeof(plain));
    const char* h = tuya::hostFor(k.region);
    k.host = h ? h : "openapi.tuyaus.com";
    return ok;
}

// T254: the keys in RAM. NVS is read only by begin() (setup) and the console: the S3's webTools task runs on a
// PSRAM stack, and a flash read there turns the cache off under its own stack -> abort ("assert failed:
// spi_flash_disable_interrupts_caches_and_other_cpu ... esp_task_stack_is_sane_cache_disabled").
StaticSemaphore_t sKeysMuBuf;
SemaphoreHandle_t sKeysMu = nullptr;  // FreeRTOS mutex made by begin() (std::mutex cost ~1.7 KB of image on the P4)
Keys sKeys;
bool sHaveKeys = false;

bool cachedKeys(Keys& k) {
    if (!sKeysMu) return false;  // before begin()
    xSemaphoreTake(sKeysMu, portMAX_DELAY);
    const bool have = sHaveKeys;
    if (have) k = sKeys;
    xSemaphoreGive(sKeysMu);
    return have;
}

void cacheKeys(const Keys* k) {  // nullptr = forget them
    if (!sKeysMu) sKeysMu = xSemaphoreCreateMutexStatic(&sKeysMuBuf);  // begin() (setup) comes first
    xSemaphoreTake(sKeysMu, portMAX_DELAY);
    sKeys.secret.assign(sKeys.secret.size(), '\0');
    sKeys = k ? *k : Keys();
    sHaveKeys = k != nullptr;
    xSemaphoreGive(sKeysMu);
}

// ---- the webTools task only from here ----

std::string sToken;
uint32_t sTokenUntil = 0, sTokenGen = 0;

struct Dev {
    String id, name, category;
    bool online = false;
    std::vector<std::pair<String, String>> state;  // code -> its value as JSON text
    // T270: IR hub <-> paired virtual remote linkage (GET /v2.0/infrareds/{hub}/remotes)
    String irHubId, irHubName, brand;
    int irCategoryId = 0;  // 5 = AC, 2 = TV, 8 = Fan, ...
    std::vector<String> irChildren;
    bool hasAcState = false;
    int acPower = -1, acMode = -1, acTemp = -1, acWind = -1;
};
std::vector<Dev> sDevs;
uint32_t sDevsAt = 0, sDevsGen = 0;

struct Session {
    WiFiClientSecure tls;
    HTTPClient http;
    Keys k;
    String why;  // what failed, for the model
    int apiCode = 0;
    Session() {
#if defined(BOARD_XMINI_C3)
        tls.useBuiltinCACertBundle();  // T255 C3: the IDF bundle, one root parsed on demand (not the 4-root PEM)
#else
        tls.setCACert(webtools::rootCa());  // DigiCert Global Root G2 (openapi.tuya*.com, checked 2026-11-29)
#endif
        tls.setHandshakeTimeout(12);
        http.setReuse(true);
        http.setTimeout(8000);
        http.setConnectTimeout(8000);
    }
    ~Session() {
        http.end();
        tls.stop();
    }
    bool fail(const char* w) {
        why = w;
        apiCode = 0;
        return false;
    }
};

bool nowMs(std::string& t) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    if (tv.tv_sec < 1700000000) return false;
    char b[24];
    snprintf(b, sizeof(b), "%lld", (long long)tv.tv_sec * 1000LL + tv.tv_usec / 1000);
    t = b;
    return true;
}

// one signed call: doc = the reply's JSON. false = s.why (+ s.apiCode for the cloud's own errors)
bool call(Session& s, const char* method, const std::string& url, const std::string& body, JsonDocument& doc,
          bool tokenCall = false) {
    std::string t;
    if (!nowMs(t)) return s.fail("the board's clock is not set yet (no NTP) - Tuya needs the time to sign");
    if (WiFi.status() != WL_CONNECTED) return s.fail("no Wi-Fi");
    const std::string sig = tuya::sign(s.k.id, s.k.secret, tokenCall ? std::string() : sToken, t, "",
                                       tuya::stringToSign(method, body, "", url));
    const String full = String("https://") + s.k.host.c_str() + url.c_str();
    if (!s.http.begin(s.tls, full)) return s.fail("bad URL");
    s.http.addHeader("client_id", s.k.id.c_str());
    s.http.addHeader("sign", sig.c_str());
    s.http.addHeader("t", t.c_str());
    s.http.addHeader("sign_method", "HMAC-SHA256");
    if (!tokenCall) s.http.addHeader("access_token", sToken.c_str());
    const uint32_t t0 = millis();
    int code;
    if (!strcmp(method, "POST")) {
        s.http.addHeader("Content-Type", "application/json");
        code = s.http.POST((uint8_t*)body.data(), body.size());
    } else {
        code = s.http.GET();
    }
    String resp;
    if (code > 0) resp = s.http.getString();
    s.http.end();  // keeps the connection (reuse) for the next call of this tool call
    const size_t q = url.find('?');
    Serial.printf("[Tuya] %s %s -> %d in %lu ms (%u B)\n", method, url.substr(0, q).c_str(), code,
                  (unsigned long)(millis() - t0), (unsigned)resp.length());
    if (code != 200) {
        char m[80];
        snprintf(m, sizeof(m), code < 0 ? "no connection to the Tuya cloud (%d)" : "the Tuya cloud answered HTTP %d", code);
        return s.fail(m);
    }
    doc.clear();
    if (deserializeJson(doc, resp)) return s.fail("bad answer from the Tuya cloud");
    if (doc["success"] | false) return true;
    s.apiCode = doc["code"] | 0;
    char m[200];
    const char* msg = doc["msg"] | "error";
    const char* hint = (s.apiCode == 2009 && strstr(msg, "client")) ? " (wrong Access ID: tuya set again)"
                       : s.apiCode == 1004 ? " (wrong Access Secret, or the board clock is off)"
                       : s.apiCode == 1106 ? " (no rights: add IoT Core in Service API, link the Smart Life account)"
                                           : "";
    snprintf(m, sizeof(m), "Tuya %d: %s%s", s.apiCode, msg, hint);
    s.why = m;
    return false;
}

bool ensureToken(Session& s) {
    if (!sToken.empty() && sTokenGen == sGen.load() && (int32_t)(sTokenUntil - millis()) > 0) return true;
    sToken.clear();
    JsonDocument d(JsonPsramAllocator::instance());
    if (!call(s, "GET", "/v1.0/token?grant_type=1", "", d, true)) return false;
    const char* tok = d["result"]["access_token"] | "";
    if (!*tok) return s.fail("the Tuya cloud gave no token");
    sToken = tok;
    const uint32_t exp = d["result"]["expire_time"] | 7200;
    sTokenUntil = millis() + (exp > 300 ? exp - 120 : exp) * 1000;
    sTokenGen = sGen.load();
    return true;
}

// a business call, once more with a new token if the cloud says the token is invalid / expired
bool api(Session& s, const char* method, const std::string& url, const std::string& body, JsonDocument& doc) {
    if (!ensureToken(s)) return false;
    if (call(s, method, url, body, doc)) return true;
    if (s.apiCode != 1010 && s.apiCode != 1011) return false;
    sToken.clear();
    return ensureToken(s) && call(s, method, url, body, doc);
}

void stateFrom(JsonArrayConst st, std::vector<std::pair<String, String>>& out) {
    out.clear();
    for (JsonObjectConst c : st) {
        const char* code = c["code"] | "";
        if (!*code) continue;
        String v;
        serializeJson(c["value"], v);
        out.emplace_back(code, v);
    }
}

void devFrom(JsonObjectConst j, Dev& d) {
    d.id = static_cast<const char*>(j["id"] | "");
    d.name = static_cast<const char*>(j["name"] | "");
    d.category = static_cast<const char*>(j["category"] | "");
    d.online = j["online"] | false;
    stateFrom(j["status"].as<JsonArrayConst>(), d.state);
}

void addDevices(JsonVariantConst list, std::vector<Dev>& out) {
    for (JsonObjectConst j : list.as<JsonArrayConst>()) {
        Dev d;
        devFrom(j, d);
        if (d.id.length()) out.push_back(d);
    }
}

bool readAcStatus(Session& s, Dev& d) {
    if (!d.irHubId.length()) return false;
    JsonDocument doc(JsonPsramAllocator::instance());
    const String savedWhy = s.why;
    const int savedCode = s.apiCode;
    bool got = false;
    if (api(s, "GET",
            std::string("/v2.0/infrareds/") + d.irHubId.c_str() + "/remotes/" + d.id.c_str() + "/ac/status", "",
            doc)) {
        JsonObjectConst res = doc["result"].as<JsonObjectConst>();
        if (!res.isNull()) {
            d.hasAcState = true;
            auto numOf = [&](const char* k) -> int {
                JsonVariantConst v = res[k];
                if (v.is<int>()) return v.as<int>();
                if (v.is<const char*>()) return atoi(v.as<const char*>());
                return -1;
            };
            d.acPower = numOf("power");
            d.acMode = numOf("mode");
            d.acTemp = numOf("temp");
            d.acWind = numOf("wind");
            got = true;
        }
    }
    s.why = savedWhy;
    s.apiCode = savedCode;
    return got;
}

void enrichIr(Session& s, std::vector<Dev>& list) {
    const String savedWhy = s.why;
    const int savedCode = s.apiCode;
    for (Dev& hub : list) {
        if (!tuya::isIrHubCat(hub.category.c_str())) continue;
        hub.irChildren.clear();
        JsonDocument rem(JsonPsramAllocator::instance());
        if (!api(s, "GET", std::string("/v2.0/infrareds/") + hub.id.c_str() + "/remotes", "", rem)) continue;
        for (JsonObjectConst o : rem["result"].as<JsonArrayConst>()) {
            const char* rid = o["remote_id"] | "";
            if (!*rid) continue;
            for (Dev& child : list) {
                if (child.id == rid) {
                    child.irHubId = hub.id;
                    child.irHubName = hub.name;
                    child.brand = static_cast<const char*>(o["brand_name"] | "");
                    child.irCategoryId = o["category_id"] | 0;
                    hub.irChildren.push_back(child.name);
                    if (tuya::isIrAcCat(child.category.c_str()) || child.irCategoryId == 5) readAcStatus(s, child);
                    break;
                }
            }
        }
    }
    s.why = savedWhy;
    s.apiCode = savedCode;
}

bool loadList(Session& s) {
    std::vector<Dev> list;
    JsonDocument d(JsonPsramAllocator::instance());
    const bool first = api(s, "GET", "/v1.0/iot-01/associated-users/devices?size=50", "", d);
    if (first) addDevices(d["result"]["devices"], list);
    if (!first && sToken.empty()) return false;  // no token (wrong keys): the other listing fails the same way
    if (!first || list.empty()) {  // the other listing of a project's devices
        const String why = s.why;
        JsonDocument d2(JsonPsramAllocator::instance());
        if (api(s, "GET", "/v1.0/devices?page_no=1&page_size=50", "", d2)) {
            const JsonVariantConst res = d2["result"];
            addDevices(res["devices"].is<JsonArrayConst>() ? res["devices"] : res, list);
        } else if (!first) {
            s.why = why + " / " + s.why;
            return false;
        }
    }
    enrichIr(s, list);
    sDevs.swap(list);
    sDevsAt = millis();
    sDevsGen = sGen.load();
    return true;
}

std::string key(const char* s) {  // names compared without spaces/hyphens/underscores, ASCII lower case
    std::string k;
    for (const char* p = s ? s : ""; *p; p++) {
        if (*p == ' ' || *p == '-' || *p == '_' || *p == '"' || *p == '\'') continue;
        k += (*p & 0x80) ? *p : (char)tolower((unsigned char)*p);
    }
    return k;
}

int findDev(const char* name, String& why) {
    const std::string k = key(name);
    if (k.empty()) {
        why = "name is required (the device's name in Smart Life, from action=list)";
        return -1;
    }
    for (size_t i = 0; i < sDevs.size(); i++) {
        if (key(sDevs[i].name.c_str()) == k || sDevs[i].id == name) return (int)i;
    }
    int hit = -1, hits = 0;
    for (size_t i = 0; i < sDevs.size(); i++) {
        const std::string n = key(sDevs[i].name.c_str());
        if ((k.size() >= 6 && n.find(k) != std::string::npos) || (n.size() >= 6 && k.find(n) != std::string::npos)) {
            hit = (int)i;
            hits++;
        }
    }
    if (hits == 1) return hit;
    String names;
    for (const Dev& d : sDevs) names += (names.length() ? ", " : "") + d.name;
    why = String(hits > 1 ? "several devices match \"" : "no Smart Life device named \"") + name + "\" - the devices: " +
          (names.length() ? names : String("(none in the linked account)"));
    return -1;
}

std::vector<std::string> codesOf(const Dev& d) {
    std::vector<std::string> c;
    for (const auto& s : d.state) c.push_back(s.first.c_str());
    return c;
}

bool noisy(const String& code) {  // timers, raw blobs and settings that only clutter the model's view
    return code.startsWith("countdown") || code == "cycle_time" || code == "random_time" ||
           code == "cycle_timing" || code == "random_timing" || code == "switch_inching" ||
           code == "relay_status" || code == "light_mode" || code == "switch_backlight" ||
           code == "music_data" || code == "control_data" || code == "rhythm_mode" || code == "sleep_mode" ||
           code == "wakeup_mode" || code == "power_memory" || code == "do_not_disturb" ||
           code.startsWith("scene_data") || code.startsWith("dreamlight") || code == "rtc_timer";
}

void putAcState(JsonObject st, const Dev& d) {
    if (!d.hasAcState) return;
    st["power"] = d.acPower == 1 ? "on" : d.acPower == 0 ? "off" : "unknown";
    if (const char* m = tuya::acModeName(d.acMode); *m) st["mode"] = m;
    if (d.acTemp > 0) st["temp"] = d.acTemp;
    if (const char* f = tuya::acFanName(d.acWind); *f) st["fan"] = f;
}

bool putState(JsonObject st, const Dev& d) {
    if (d.hasAcState) {
        putAcState(st, d);
        return false;
    }
    int shown = 0;
    bool meter = false;
    for (const auto& s : d.state) {
        if (noisy(s.first) || s.second.length() > 48 || shown >= 14) continue;
        st[s.first] = serialized(s.second);
        if (s.first == "bright_value_v2" || s.first == "bright_value") {
            st["brightness_pct"] = tuya::brightFromRaw(s.second.toInt(), s.first == "bright_value_v2");
        } else if (s.first == "temp_value_v2" || s.first == "temp_value") {
            st["color_temp_pct"] = tuya::tempFromRaw(s.second.toInt(), s.first == "temp_value_v2");
        }
        meter |= s.first == "cur_power" || s.first == "cur_voltage" || s.first == "cur_current";
        shown++;
    }
    return meter;
}

void putDev(JsonObject o, const Dev& d) {
    o["name"] = d.name;
    const char* th = tuya::categoryThai(d.category.c_str());
    o["type"] = *th ? th : d.category.c_str();
    if (d.brand.length()) o["brand"] = d.brand;
    if (d.irHubName.length()) o["via"] = d.irHubName;
    o["online"] = d.online;
    const std::vector<std::string> codes = codesOf(d);
    if (!d.irChildren.empty()) {
        JsonArray ch = o["controls"].to<JsonArray>();
        for (const String& n : d.irChildren) ch.add(n);
    }
    const int n = tuya::channelCount(codes);
    if (n > 1) o["channels"] = n;
    JsonArray can = o["can"].to<JsonArray>();
    for (const std::string& cap : tuya::capabilities(d.category.c_str(), codes)) can.add(cap.c_str());
    JsonObject st = o["state"].to<JsonObject>();
    if (putState(st, d)) o["units"] = "cur_power = 0.1 W, cur_voltage = 0.1 V, cur_current = mA (Tuya's usual scale)";
}

const char* valueWord(JsonVariantConst v, String& w) {  // on / off / toggle from bool or text
    if (v.is<bool>()) return v.as<bool>() ? "on" : "off";
    w = static_cast<const char*>(v | "");
    w.trim();
    w.toLowerCase();
    if (w == "true" || w == "1" || w == "เปิด") return "on";
    if (w == "false" || w == "0" || w == "ปิด") return "off";
    return w.c_str();
}

void putRaw(JsonObject cmd, JsonVariantConst v) {  // a value for a code: bool / number / JSON object as given
    if (!v.is<const char*>()) {
        cmd["value"] = v;
        return;
    }
    String s = v.as<const char*>();
    s.trim();
    if (s == "true" || s == "false") {
        cmd["value"] = s == "true";
        return;
    }
    if (s.length() >= 2 && s[0] == '{' && s[s.length() - 1] == '}') {
        JsonDocument parsed(JsonPsramAllocator::instance());
        if (!deserializeJson(parsed, s)) {
            cmd["value"] = parsed.as<JsonVariantConst>();
            return;
        }
    }
    char* end = nullptr;
    const double x = strtod(s.c_str(), &end);
    if (s.length() && end && !*end) {
        if (x == (double)(long)x) cmd["value"] = (long)x;
        else cmd["value"] = x;
        return;
    }
    cmd["value"] = s;
}

bool readState(Session& s, Dev& d) {
    JsonDocument doc(JsonPsramAllocator::instance());
    if (!api(s, "GET", std::string("/v1.0/devices/") + d.id.c_str() + "/status", "", doc)) return false;
    stateFrom(doc["result"].as<JsonArrayConst>(), d.state);
    return true;
}

const char* stateOf(const Dev& d, const std::string& code) {
    for (const auto& s : d.state) {
        if (s.first == code.c_str()) return s.second.c_str();
    }
    return "";
}

bool readIntArg(JsonVariantConst v, int& out) {
    if (v.isNull()) return false;
    if (v.is<int>()) {
        out = v.as<int>();
        return true;
    }
    if (v.is<double>()) {
        out = (int)lround(v.as<double>());
        return true;
    }
    if (v.is<const char*>()) {
        const char* p = v.as<const char*>();
        if (!p || !*p) return false;
        char* end = nullptr;
        const long x = strtol(p, &end, 10);
        if (end && end != p) {
            out = (int)x;
            return true;
        }
    }
    return false;
}

bool actRead(Session& s, Dev& d, JsonObject r) {
    if (tuya::isIrHubCat(d.category.c_str())) {
        enrichIr(s, sDevs);
        putDev(r, d);
        return true;
    }
    if (tuya::isIrAcCat(d.category.c_str()) || d.irCategoryId == 5) {
        if (d.irHubId.length()) readAcStatus(s, d);
        putDev(r, d);
        return true;
    }
    if (tuya::isIrRemoteCat(d.category.c_str()) && d.irHubId.length()) {
        JsonDocument ky(JsonPsramAllocator::instance());
        if (api(s, "GET",
                std::string("/v2.0/infrareds/") + d.irHubId.c_str() + "/remotes/" + d.id.c_str() + "/keys", "", ky)) {
            JsonArray ks = r["keys"].to<JsonArray>();
            int n = 0;
            for (JsonObjectConst k : ky["result"]["key_list"].as<JsonArrayConst>()) {
                const char* kn = k["key"] | "";
                if (*kn && n++ < 32) ks.add(kn);
            }
        }
        putDev(r, d);
        return true;
    }
    if (!readState(s, d)) return false;
    putDev(r, d);
    return true;
}

void actSetIrAc(Session& s, JsonObjectConst a, Dev& d, JsonObject r) {
    String w;
    const String word = a["value"].isNull() ? String() : String(valueWord(a["value"], w));
    if (word.length() && word != "on" && word != "off" && word != "toggle") {
        s.why = "value must be on, off or toggle";
        return;
    }
    int temp = 0;
    const bool hasTemp = readIntArg(a["temperature"], temp);
    if (hasTemp && (temp < 16 || temp > 30)) {
        s.why = "temperature must be 16-30 C";
        return;
    }
    const String modeStr = static_cast<const char*>(a["mode"] | "");
    const bool hasMode = modeStr.length() > 0;
    const int mode = hasMode ? tuya::acModeCode(modeStr.c_str()) : -1;
    if (hasMode && mode < 0) {
        s.why = "mode must be cool, heat, auto, fan or dry";
        return;
    }
    const String fanStr = static_cast<const char*>(a["fan"] | "");
    const bool hasFan = fanStr.length() > 0;
    const int fan = hasFan ? tuya::acFanCode(fanStr.c_str()) : -1;
    if (hasFan && fan < 0) {
        s.why = "fan must be auto, low, medium or high";
        return;
    }
    if (!word.length() && !hasTemp && !hasMode && !hasFan) {
        s.why = "give value (on/off), temperature (16-30), mode (cool/heat/auto/fan/dry) or fan (auto/low/medium/high)";
        return;
    }
    if (d.irHubId.length() && (!d.hasAcState || word == "toggle")) readAcStatus(s, d);
    const bool hasParams = hasTemp || hasMode || hasFan;
    int wantPower = 1;
    if (word == "off" && !hasParams) wantPower = 0;
    else if (word == "toggle" && !hasParams) wantPower = (d.acPower == 1) ? 0 : 1;

    int useMode = hasMode ? mode : (d.acMode >= 0 ? d.acMode : 0);
    if (hasTemp && !hasMode && useMode == 3) useMode = 0;  // fan mode has no temp -> cool
    const int useTemp = hasTemp ? temp : (d.acTemp >= 16 && d.acTemp <= 30 ? d.acTemp : 25);
    const int useWind = hasFan ? fan : (d.acWind >= 0 ? d.acWind : 0);

    bool sentV2 = false;
    JsonDocument sentSummary(JsonPsramAllocator::instance());
    if (d.irHubId.length()) {
        JsonDocument body(JsonPsramAllocator::instance());
        std::string url;
        if (!hasParams) {
            body["code"] = "power";
            body["value"] = wantPower;
            url = std::string("/v2.0/infrareds/") + d.irHubId.c_str() + "/air-conditioners/" + d.id.c_str() +
                  "/command";
        } else {
            body["power"] = 1;
            body["mode"] = useMode;
            if (useMode != 3) body["temp"] = useTemp;  // fan mode has no temperature
            if (useMode != 2 && useMode != 4) body["wind"] = useWind;  // auto/dry have no fan speed
            url = std::string("/v2.0/infrareds/") + d.irHubId.c_str() + "/air-conditioners/" + d.id.c_str() +
                  "/scenes/command";
        }
        String bs;
        serializeJson(body, bs);
        JsonDocument doc(JsonPsramAllocator::instance());
        if (api(s, "POST", url, std::string(bs.c_str(), bs.length()), doc)) {
            sentV2 = true;
            sentSummary.set(body);
        } else if (s.apiCode != 1106) {
            return;  // real API error (e.g. out-of-range temp for this remote): report directly
        }
    }
    if (!sentV2) {
        // Fallback via standard IoT Core /commands (PowerOn/PowerOff/M/T/F) when v2.0 IR API is unavailable
        JsonDocument body(JsonPsramAllocator::instance());
        JsonArray cmds = body["commands"].to<JsonArray>();
        if (wantPower == 0) {
            JsonObject c = cmds.add<JsonObject>();
            c["code"] = "PowerOff";
            c["value"] = "PowerOff";
        } else {
            JsonObject p = cmds.add<JsonObject>();
            p["code"] = "PowerOn";
            p["value"] = "PowerOn";
            if (hasMode) {
                JsonObject c = cmds.add<JsonObject>();
                c["code"] = "M";
                c["value"] = useMode;
            }
            if (hasTemp) {
                JsonObject c = cmds.add<JsonObject>();
                c["code"] = "T";
                c["value"] = useTemp;
            }
            if (hasFan) {
                JsonObject c = cmds.add<JsonObject>();
                c["code"] = "F";
                c["value"] = useWind;
            }
        }
        String bs;
        serializeJson(body, bs);
        JsonDocument doc(JsonPsramAllocator::instance());
        if (!api(s, "POST", std::string("/v1.0/devices/") + d.id.c_str() + "/commands",
                 std::string(bs.c_str(), bs.length()), doc))
            return;
        sentSummary.set(body["commands"]);
    }
    r["name"] = d.name;
    if (d.irHubName.length()) r["via"] = d.irHubName;
    r["sent"] = sentSummary;
    if (d.irHubId.length()) {
        vTaskDelay(pdMS_TO_TICKS(500));
        readAcStatus(s, d);
        putAcState(r["state"].to<JsonObject>(), d);
    }
    r["note"] = "IR signal sent (one-way: check physical AC)";
    s.why = "";
}

void actSet(Session& s, JsonObjectConst a, Dev& d, JsonObject r) {
    if (tuya::isIrHubCat(d.category.c_str())) {
        String kids;
        for (const String& n : d.irChildren) kids += (kids.length() ? ", " : "") + n;
        s.why = d.name + " is an IR hub, not an appliance - send commands to the paired IR device instead" +
                (kids.length() ? (String(": ") + kids) : String(""));
        return;
    }
    const String code = static_cast<const char*>(a["code"] | "");
    if (!code.length() && (tuya::isIrAcCat(d.category.c_str()) || d.irCategoryId == 5)) {
        actSetIrAc(s, a, d, r);
        return;
    }
    // Non-AC IR remote (TV, fan, STB ...) with key code via v2.0 IR API
    if (code.length() && tuya::isIrRemoteCat(d.category.c_str()) && d.irHubId.length() &&
        !tuya::isIrAcCat(d.category.c_str())) {
        JsonDocument body(JsonPsramAllocator::instance());
        body["key"] = code;
        String bs;
        serializeJson(body, bs);
        JsonDocument doc(JsonPsramAllocator::instance());
        if (!api(s, "POST",
                 std::string("/v2.0/infrareds/") + d.irHubId.c_str() + "/remotes/" + d.id.c_str() + "/command",
                 std::string(bs.c_str(), bs.length()), doc))
            return;
        r["name"] = d.name;
        if (d.irHubName.length()) r["via"] = d.irHubName;
        r["sent"] = body;
        s.why = "";
        return;
    }

    JsonDocument body(JsonPsramAllocator::instance());
    JsonArray cmds = body["commands"].to<JsonArray>();
    std::vector<std::pair<std::string, bool>> want;  // switches we expect to see after
    const std::vector<std::string> codes = codesOf(d);
    int bright = 0;
    const bool hasBright = readIntArg(a["brightness"], bright);
    const String colorStr = static_cast<const char*>(a["color"] | "");
    const bool hasColor = colorStr.length() > 0;
    int temp = 0;
    const bool hasTemp = readIntArg(a["temperature"], temp);
    const String modeStr = static_cast<const char*>(a["mode"] | "");
    const String fanStr = static_cast<const char*>(a["fan"] | "");
    const bool hasAcArgs = hasTemp || modeStr.length() > 0 || fanStr.length() > 0;

    if (code.length()) {  // any function of the device by its code (bright_value_v2, temp_value_v2, mode ...)
        if (a["value"].isNull()) return (void)(s.why = "set with code needs value");
        JsonObject c = cmds.add<JsonObject>();
        c["code"] = code;
        putRaw(c, a["value"]);
    } else if (hasBright || hasColor) {  // T270: friendly light control (LED-E27-wifi, strips, dimmers ...)
        const std::string sw = tuya::switchCode(codes, 1);
        const std::string bc = tuya::brightCode(codes);
        const std::string tc = tuya::tempCode(codes);
        const std::string cc = tuya::colourCode(codes);
        if (bc.empty() && tc.empty() && cc.empty()) {
            s.why = "this device does not support brightness or color (see its capabilities in action=list)";
            return;
        }
        String w;
        const String word = a["value"].isNull() ? String() : String(valueWord(a["value"], w));
        if (word == "off" || (hasBright && bright <= 0 && !hasColor && word != "on")) {
            if (sw.empty()) return (void)(s.why = "this device has no on/off switch");
            JsonObject c = cmds.add<JsonObject>();
            c["code"] = sw.c_str();
            c["value"] = false;
            want.emplace_back(sw, false);
        } else {
            if (hasBright) bright = constrain(bright, 1, 100);
            if (!sw.empty()) {
                JsonObject c = cmds.add<JsonObject>();
                c["code"] = sw.c_str();
                c["value"] = true;
                want.emplace_back(sw, true);
            }
            if (hasColor) {
                tuya::ColorSpec cs;
                if (!tuya::parseColor(colorStr.c_str(), cs)) {
                    s.why = "unknown color - use red/green/blue/yellow/orange/purple/pink/cyan/#RRGGBB or "
                            "warm/neutral/cool/2700K-6500K";
                    return;
                }
                if (cs.isWhite) {
                    if (tuya::hasCode(codes, "work_mode")) {
                        JsonObject m = cmds.add<JsonObject>();
                        m["code"] = "work_mode";
                        m["value"] = "white";
                    }
                    if (!tc.empty()) {
                        JsonObject t = cmds.add<JsonObject>();
                        t["code"] = tc.c_str();
                        t["value"] = tuya::tempToRaw(cs.tempPct, tc == "temp_value_v2");
                    }
                    if (hasBright && !bc.empty()) {
                        JsonObject b = cmds.add<JsonObject>();
                        b["code"] = bc.c_str();
                        b["value"] = tuya::brightToRaw(bright, bc == "bright_value_v2");
                    }
                } else {
                    if (cc.empty()) {
                        s.why = "this light supports white temperature only, not RGB color";
                        return;
                    }
                    if (tuya::hasCode(codes, "work_mode")) {
                        JsonObject m = cmds.add<JsonObject>();
                        m["code"] = "work_mode";
                        m["value"] = "colour";
                    }
                    const int v = hasBright ? tuya::brightToRaw(bright, true) : cs.v;
                    JsonObject col = cmds.add<JsonObject>();
                    col["code"] = cc.c_str();
                    if (cc == "colour_data_v2") {
                        JsonObject cv = col["value"].to<JsonObject>();
                        cv["h"] = cs.h;
                        cv["s"] = cs.s;
                        cv["v"] = v;
                    } else {
                        col["value"] = tuya::colourV1Hex(cs.h, cs.s, v).c_str();
                    }
                }
            } else if (hasBright) {
                // Brightness only: if currently in colour mode, scale HSV value so we keep the current RGB color
                const bool inColour = strcmp(stateOf(d, "work_mode"), "\"colour\"") == 0;
                bool keptColour = false;
                if (inColour && cc == "colour_data_v2") {
                    const char* rawCol = stateOf(d, "colour_data_v2");
                    JsonDocument outer(JsonPsramAllocator::instance());
                    JsonDocument inner(JsonPsramAllocator::instance());
                    if (*rawCol && !deserializeJson(outer, rawCol)) {
                        JsonObjectConst obj = outer.is<JsonObjectConst>() ? outer.as<JsonObjectConst>() : JsonObjectConst();
                        if (outer.is<const char*>() && !deserializeJson(inner, outer.as<const char*>()))
                            obj = inner.as<JsonObjectConst>();
                        if (!obj.isNull() && !obj["h"].isNull()) {
                            JsonObject col = cmds.add<JsonObject>();
                            col["code"] = "colour_data_v2";
                            JsonObject cv = col["value"].to<JsonObject>();
                            cv["h"] = obj["h"] | 0;
                            cv["s"] = obj["s"] | 1000;
                            cv["v"] = tuya::brightToRaw(bright, true);
                            keptColour = true;
                        }
                    }
                }
                if (!keptColour) {
                    if (bc.empty()) return (void)(s.why = "this device does not support brightness");
                    if (inColour && tuya::hasCode(codes, "work_mode")) {
                        JsonObject m = cmds.add<JsonObject>();
                        m["code"] = "work_mode";
                        m["value"] = "white";
                    }
                    JsonObject b = cmds.add<JsonObject>();
                    b["code"] = bc.c_str();
                    b["value"] = tuya::brightToRaw(bright, bc == "bright_value_v2");
                }
            }
        }
    } else if (hasAcArgs) {  // native Wi-Fi AC (kt / ktkzq) or fan
        const std::string sw = tuya::switchCode(codes, 1);
        const bool isAc = tuya::isWifiAcCat(d.category.c_str()) || tuya::hasCode(codes, "temp_set");
        const char* fanCode = tuya::hasCode(codes, "wind_speed")       ? "wind_speed"
                              : tuya::hasCode(codes, "fan_speed")      ? "fan_speed"
                              : tuya::hasCode(codes, "fan_speed_enum") ? "fan_speed_enum"
                                                                       : "";
        if (!isAc && !*fanCode) {
            s.why = "this device does not support temperature/mode/fan (see its capabilities in action=list)";
            return;
        }
        if (!sw.empty()) {
            JsonObject c = cmds.add<JsonObject>();
            c["code"] = sw.c_str();
            c["value"] = true;
            want.emplace_back(sw, true);
        }
        if (hasTemp) {
            if (!tuya::hasCode(codes, "temp_set")) return (void)(s.why = "this device has no temp_set function");
            JsonObject c = cmds.add<JsonObject>();
            c["code"] = "temp_set";
            c["value"] = constrain(temp, 16, 30);
        }
        if (modeStr.length()) {
            const int m = tuya::acModeCode(modeStr.c_str());
            if (m < 0) return (void)(s.why = "mode must be cool, heat, auto, fan or dry");
            JsonObject c = cmds.add<JsonObject>();
            c["code"] = "mode";
            c["value"] = tuya::acModeName(m);
        }
        if (fanStr.length()) {
            const int f = tuya::acFanCode(fanStr.c_str());
            if (f < 0) return (void)(s.why = "fan must be auto, low, medium or high");
            if (!*fanCode) return (void)(s.why = "this device has no fan speed function");
            JsonObject c = cmds.add<JsonObject>();
            c["code"] = fanCode;
            c["value"] = tuya::acFanName(f);
        }
    } else {
        String w;
        const String word = valueWord(a["value"], w);
        if (word != "on" && word != "off" && word != "toggle") {
            s.why = "value must be on, off or toggle (or give brightness/color/temperature/mode/fan or code + value)";
            return;
        }
        const int n = tuya::channelCount(codes);
        int ch = -1;  // not given
        JsonVariantConst cv = a["channel"];
        if (cv.is<int>()) ch = cv.as<int>();
        else if (cv.is<const char*>()) ch = !strcmp(cv.as<const char*>(), "all") ? 0 : atoi(cv.as<const char*>());
        std::vector<std::string> targets;
        if (ch == 0 && n > 1) {
            for (int i = 1; i <= n; i++) targets.push_back(tuya::switchCode(codes, i));
        } else if (ch < 0 && n > 1) {
            char m[120];
            snprintf(m, sizeof(m), "this switch has %d channels - give channel 1..%d (0 = all)", n, n);
            s.why = m;
            return;
        } else {
            targets.push_back(tuya::switchCode(codes, ch < 1 ? 1 : ch));
        }
        for (const std::string& t : targets) {
            if (t.empty()) {
                s.why = ch > n ? "no such channel on this device" : "this device has no on/off switch (see its state codes)";
                return;
            }
        }
        if (word == "toggle" && !readState(s, d)) return;
        for (const std::string& t : targets) {
            const bool on = word == "on" ? true : word == "off" ? false : strcmp(stateOf(d, t), "true") != 0;
            JsonObject c = cmds.add<JsonObject>();
            c["code"] = t.c_str();
            c["value"] = on;
            want.emplace_back(t, on);
        }
    }
    String bs;  // String: its JSON writer is in the image already (a std::string one is another copy)
    serializeJson(body, bs);
    const std::string b(bs.c_str(), bs.length());
    JsonDocument doc(JsonPsramAllocator::instance());
    if (!api(s, "POST", std::string("/v1.0/devices/") + d.id.c_str() + "/commands", b, doc)) return;
    r["name"] = d.name;
    r["sent"] = body["commands"];
    // read it back: the cloud said it passed the command on; the device's own status says it happened
    vTaskDelay(pdMS_TO_TICKS(900));
    if (readState(s, d)) {
        bool all = true;
        for (const auto& w : want) all &= strcmp(stateOf(d, w.first), w.second ? "true" : "false") == 0;
        if (!want.empty()) r["confirmed"] = all;
        putState(r["state"].to<JsonObject>(), d);
        if (!want.empty() && !all) r["note"] = "sent, but the state has not changed yet: offline or slow - read again";
    }
    s.why = "";
}

}  // namespace

void begin() {
    Keys k;
    const bool ok = loadKeys(k);
    cacheKeys(ok ? &k : nullptr);
    k.secret.assign(k.secret.size(), '\0');
    sConfigured = ok ? 1 : 0;
}

bool configured() { return sConfigured.load() == 1; }  // false until begin()

const char* setKeys(const char* id, const char* secret, const char* region) {
    const size_t il = id ? strlen(id) : 0, sl = secret ? strlen(secret) : 0;
    if (il < 10 || il > 64) return "the Access ID looks wrong (iot.tuya.com > Cloud > your project > Overview)";
    if (sl < 16 || sl > 80) return "the Access Secret looks wrong (the same page, Access Secret / Client Secret)";
    const char* rg = region && *region ? region : "sg";  // Thai accounts: Singapore since 2025-06 (was us)
    if (!tuya::hostFor(rg)) return "region must be sg (Thailand), us, us-e, eu, eu-w, in or cn";
    if (!secretbox::begin()) return "the secure store is not available";
    uint8_t blob[160];
    size_t n = 0;
    if (!secretbox::seal(kSealName, secret, blob, sizeof(blob), n)) return "could not seal the secret";
    Preferences p;
    if (!p.begin(kNs, false)) return "NVS is not available";
    p.putString("id", id);
    p.putString("rg", rg);
    p.putBytes("sec", blob, n);
    p.end();
    Keys k;
    k.id = id;
    k.secret = secret;
    k.region = rg;
    k.host = tuya::hostFor(rg);
    cacheKeys(&k);
    k.secret.assign(k.secret.size(), '\0');
    sConfigured = 1;
    sGen++;
    setLastErr("");
    return nullptr;
}

void clearKeys() {
    Preferences p;
    if (p.begin(kNs, false)) {
        p.clear();
        p.end();
    }
    cacheKeys(nullptr);
    sConfigured = 0;
    sGen++;
    setLastErr("");  // the error of the old keys
}

void describe(JsonObject out) {
    Keys k;
    const bool ok = loadKeys(k);
    out["configured"] = ok;
    if (!k.id.empty()) {
        out["access_id"] = (k.id.substr(0, 4) + "..." + k.id.substr(k.id.size() - 4)).c_str();
        out["region"] = k.region.c_str();
        out["host"] = k.host.c_str();
    }
    if (!k.id.empty() && !ok) out["error"] = "the secret does not open (set again: tuya set ...)";
    char e[sizeof(sLastErr)];
    portENTER_CRITICAL(&sErrMux);
    memcpy(e, sLastErr, sizeof(e));
    portEXIT_CRITICAL(&sErrMux);
    if (*e) out["last_error"] = (const char*)e;
    k.secret.assign(k.secret.size(), '\0');
}

void run(JsonObjectConst a, JsonDocument& out) {
#if defined(BOARD_XMINI_C3)
    // T255 C3 (no PSRAM): a TLS session next to the Live one failed at once (-1: 24 KB free, 13 KB largest) - the
    // Live link closes for the lookup like every web tool of this board (ai/NetHold.h); the Hold outlives `s`
    nethold::Hold hold;
    if (!nethold::Hold::ok()) {
        out["error"] = "no RAM for the Tuya cloud right now (the voice session is open) - try again";
        return;
    }
#endif
    Session s;
    if (!cachedKeys(s.k)) {  // never NVS here (the webTools task, see cacheKeys)
        out["error"] = "Smart Life is not set up on this board (console: tuya set <access_id> <access_secret> [region])";
        return;
    }
    String action = static_cast<const char*>(a["action"] | "list");
    action.toLowerCase();
    JsonObject r = out["result"].to<JsonObject>();
    bool ok = false;
    if (action == "status") {
        ok = ensureToken(s);
        if (ok) {
            r["cloud"] = "connected";
            r["region"] = s.k.region.c_str();
            if (sDevsGen == sGen.load()) r["devices_known"] = (int)sDevs.size();
        }
    } else if (action == "list") {
        ok = loadList(s);
        if (ok) {
            JsonArray list = r["devices"].to<JsonArray>();
            for (const Dev& d : sDevs) putDev(list.add<JsonObject>(), d);
            if (sDevs.empty()) {
                r["note"] = "no devices: link the Smart Life account in the project (Devices > Link App Account) "
                            "in the account's data center (Thailand = Singapore)";
            }
        }
    } else if (action == "set" || action == "read") {
        if (sDevsGen != sGen.load() || sDevs.empty() || millis() - sDevsAt > 10 * 60000) loadList(s);
        String why;
        int i = findDev(a["name"] | "", why);
        if (i < 0 && sDevsAt && millis() - sDevsAt > 5000 && loadList(s)) i = findDev(a["name"] | "", why);  // renamed?
        if (i < 0) {
            s.why = s.why.length() && sDevs.empty() ? s.why : why;
        } else if (action == "read") {
            ok = actRead(s, sDevs[i], r);
        } else {
            actSet(s, a, sDevs[i], r);
            ok = s.why.isEmpty();
        }
    } else {
        s.why = "action must be list, set, read or status";
    }
    if (!ok) {
        out.clear();
        out["error"] = s.why.length() ? s.why : String("failed");
        setLastErr(s.why.c_str());
    } else {
        setLastErr("");
    }
}

}  // namespace smarthome
