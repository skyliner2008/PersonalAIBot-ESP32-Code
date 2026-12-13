/**
 * @file test_tuya.cpp
 * @brief T253: Tuya Cloud request signing (firmware-p4/src/util/TuyaSign.h) - the worked examples of
 *        developer.tuya.com/en/docs/iot/new-singnature (token request + a business request)
 */

#include "util/TuyaSign.h"
#include "test_framework.h"

namespace {
const char* kClientId = "1KAD46OrT9HafiKdsXeg";
const char* kSecret = "4OHBOnWOqaEC1mWXOpVL3yV50s0qGSRC";
const char* kT = "1588925778000";
const char* kNonce = "5138cc3a9033d69856923fd07b491173";
// Signature-Headers: area_id:call_id
const char* kHeaders = "area_id:29a33e8796834b1efa6\ncall_id:8afdb70ab2ed11eb85290242ac130003\n";
}  // namespace

TEST(tuya_empty_body_hash) {
    CHECK(tuya::sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(tuya_sign_token_request) {
    const std::string url = tuya::sortedUrl("/v1.0/token", {{"grant_type", "1"}});
    CHECK(url == "/v1.0/token?grant_type=1");
    const std::string s = tuya::stringToSign("GET", "", kHeaders, url);
    CHECK(tuya::sign(kClientId, kSecret, "", kT, kNonce, s) ==
          "9E48A3E93B302EEECC803C7241985D0A34EB944F40FB573C7B5C2A82158AF13E");
}

TEST(tuya_sign_business_request) {
    // the query in another order: signed sorted by key
    const std::string url = tuya::sortedUrl("/v2.0/apps/schema/users", {{"page_size", "50"}, {"page_no", "1"}});
    CHECK(url == "/v2.0/apps/schema/users?page_no=1&page_size=50");
    const std::string s = tuya::stringToSign("GET", "", kHeaders, url);
    CHECK(tuya::sign(kClientId, kSecret, "3f4eda2bdec17232f67c0b188af3eec1", kT, kNonce, s) ==
          "AE4481C692AA80B25F3A7E12C3A5FD9BBF6251539DD78E565A1A72A508A88784");
}

TEST(tuya_no_query_no_signature_headers) {
    CHECK(tuya::sortedUrl("/v1.0/devices/abc/status", {}) == "/v1.0/devices/abc/status");
    // what the board signs: no nonce, no Signature-Headers -> an empty line before the URL
    const std::string s = tuya::stringToSign("POST", "{}", "", "/v1.0/devices/abc/commands");
    CHECK(s == "POST\n44136fa355b3678a1146ad16f7e8649e94fb4fc21fe77e8310c060f61caaff8a\n\n/v1.0/devices/abc/commands");
}

TEST(tuya_hosts_and_categories) {
    CHECK(std::string(tuya::hostFor("us")) == "openapi.tuyaus.com");  // Thailand
    CHECK(std::string(tuya::hostFor("sg")) == "openapi-sg.iotbing.com");
    CHECK(tuya::hostFor("mars") == nullptr);
    CHECK(std::string(tuya::categoryThai("kg")) == "สวิตช์");
    CHECK(std::string(tuya::categoryThai("wnykq")) == "ฮับรีโมต IR");
    CHECK(std::string(tuya::categoryThai("infrared_ac")) == "แอร์ (รีโมต IR)");
    CHECK(std::string(tuya::categoryThai("infrared_tv")) == "ทีวี (รีโมต IR)");
    CHECK(std::string(tuya::categoryThai("zzz")).empty());
}

TEST(tuya_switch_codes) {
    const std::vector<std::string> gang3 = {"switch_1", "switch_2", "switch_3", "countdown_1", "relay_status"};
    CHECK_EQ(tuya::channelCount(gang3), 3);
    CHECK(tuya::switchCode(gang3, 2) == "switch_2");
    CHECK(tuya::switchCode(gang3, 0) == "switch_1");
    CHECK(tuya::switchCode(gang3, 4).empty());
    const std::vector<std::string> plug = {"switch", "cur_power", "cur_voltage"};
    CHECK_EQ(tuya::channelCount(plug), 0);
    CHECK(tuya::switchCode(plug, 1) == "switch");
    const std::vector<std::string> bulb = {"switch_led", "bright_value_v2", "temp_value_v2", "colour_data_v2"};
    CHECK(tuya::switchCode(bulb, 0) == "switch_led");
    CHECK(tuya::switchCode(bulb, 2).empty());
    CHECK(tuya::brightCode(bulb) == "bright_value_v2");
    CHECK(tuya::tempCode(bulb) == "temp_value_v2");
    CHECK(tuya::colourCode(bulb) == "colour_data_v2");
}

TEST(tuya_light_scaling_and_colors) {
    CHECK_EQ(tuya::brightToRaw(1, true), 10);
    CHECK_EQ(tuya::brightToRaw(100, true), 1000);
    CHECK_EQ(tuya::brightFromRaw(1000, true), 100);
    CHECK_EQ(tuya::brightFromRaw(10, true), 1);
    CHECK_EQ(tuya::brightToRaw(100, false), 255);
    CHECK_EQ(tuya::tempToRaw(0, true), 0);
    CHECK_EQ(tuya::tempToRaw(100, true), 1000);
    CHECK_EQ(tuya::tempFromRaw(500, true), 50);

    tuya::ColorSpec cs;
    CHECK(tuya::parseColor("warm", cs) && cs.isWhite && cs.tempPct == 0);
    CHECK(tuya::parseColor("วอร์มไวท์", cs) && cs.isWhite && cs.tempPct == 0);
    CHECK(tuya::parseColor("neutral", cs) && cs.isWhite && cs.tempPct == 50);
    CHECK(tuya::parseColor("daylight", cs) && cs.isWhite && cs.tempPct == 100);
    CHECK(tuya::parseColor("2700K", cs) && cs.isWhite && cs.tempPct == 0);
    CHECK(tuya::parseColor("6500k", cs) && cs.isWhite && cs.tempPct == 100);
    CHECK(tuya::parseColor("red", cs) && !cs.isWhite && cs.h == 0 && cs.s == 1000);
    CHECK(tuya::parseColor("เขียว", cs) && !cs.isWhite && cs.h == 120);
    CHECK(tuya::parseColor("น้ำเงิน", cs) && !cs.isWhite && cs.h == 240);
    CHECK(tuya::parseColor("#00FF00", cs) && !cs.isWhite && cs.h == 120 && cs.s == 1000 && cs.v == 1000);
    CHECK(!tuya::parseColor("not_a_color", cs));
    CHECK(tuya::colourV1Hex(120, 1000, 1000) == "007800ff00ff");
}

TEST(tuya_ac_and_capabilities) {
    CHECK_EQ(tuya::acModeCode("cool"), 0);
    CHECK_EQ(tuya::acModeCode("เย็น"), 0);
    CHECK_EQ(tuya::acModeCode("heat"), 1);
    CHECK_EQ(tuya::acModeCode("auto"), 2);
    CHECK_EQ(tuya::acModeCode("fan"), 3);
    CHECK_EQ(tuya::acModeCode("ลดความชื้น"), 4);
    CHECK_EQ(tuya::acModeCode("turbo"), -1);
    CHECK(std::string(tuya::acModeName(0)) == "cool");
    CHECK(std::string(tuya::acModeName(4)) == "dry");

    CHECK_EQ(tuya::acFanCode("auto"), 0);
    CHECK_EQ(tuya::acFanCode("เบา"), 1);
    CHECK_EQ(tuya::acFanCode("กลาง"), 2);
    CHECK_EQ(tuya::acFanCode("แรง"), 3);
    CHECK_EQ(tuya::acFanCode("ultra"), -1);
    CHECK(std::string(tuya::acFanName(3)) == "high");

    auto cHub = tuya::capabilities("wnykq", {});
    CHECK_EQ(cHub.size(), (size_t)1);
    CHECK(cHub[0].find("ir_hub") != std::string::npos);

    auto cAc = tuya::capabilities("infrared_ac", {});
    CHECK_EQ(cAc.size(), (size_t)4);

    auto cBulb = tuya::capabilities("dj", {"switch_led", "work_mode", "bright_value_v2", "temp_value_v2", "colour_data_v2"});
    CHECK_EQ(cBulb.size(), (size_t)4);

    auto cSw = tuya::capabilities("kg", {"switch_1", "switch_2", "cur_power"});
    CHECK_EQ(cSw.size(), (size_t)2);
    CHECK(cSw[0].find("channel 1-2") != std::string::npos);
    CHECK(cSw[1] == "power_meter");
}

// T254: the S3's AgentTools.cpp (built here) declares smart_home only when Tuya keys are set - never on the host.
namespace smarthome {
bool configured() { return false; }
}  // namespace smarthome
