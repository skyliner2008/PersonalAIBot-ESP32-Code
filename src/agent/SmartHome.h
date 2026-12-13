/**
 * @file SmartHome.h
 * @brief T253: Smart Life / Tuya Wi-Fi devices (switches, plugs, lights ...) through the Tuya Cloud OpenAPI -
 *        the user's own cloud project at iot.tuya.com with their Smart Life account linked to it
 * @see ../util/TuyaSign.h (signing) · ../../wiki/19-ESP32-P4-JC4880P443C.md (T253) · T254: the same file as
 *      firmware-p4/src/agent/SmartHome.h (keep the two copies the same)
 *
 * The devices are paired with the Smart Life app as usual (Wi-Fi password + the Tuya account); the board never
 * pairs them. Keys: console `tuya set <access_id> <access_secret> [region]` (default sg = Singapore, where Thai
 * accounts have been since 2025-06; older ones may still be us = Western America) -> NVS namespace "tuya", the
 * secret sealed with SecretBox, never printed.
 * The `smart_home` tool is declared only once keys are set; it runs in the webTools task (HTTPS, 1-3 s).
 */

#pragma once

#include <ArduinoJson.h>  // no Arduino.h: AgentTools.cpp includes this header in the host tests too

namespace smarthome {

/** setup(): reads the keys from NVS into RAM (T254: the webTools task must not read flash - see SmartHome.cpp). */
void begin();

/** Keys are set (any task; false until begin()). */
bool configured();

/** Console `tuya set`: nullptr = saved, else why not. The next session declares the tool. */
const char* setKeys(const char* accessId, const char* accessSecret, const char* region);
void clearKeys();
/** Console `tuya`: set or not, region / host, the Access ID shortened, the last error. No secret. */
void describe(JsonObject out);

/** The `smart_home` tool (webTools task): out = {"result":{...}} or {"error":"..."}. */
void run(JsonObjectConst args, JsonDocument& out);

}  // namespace smarthome
