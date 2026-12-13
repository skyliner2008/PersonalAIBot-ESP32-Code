/**
 * @file Storage.cpp
 * @brief SD_MMC / LittleFS mounting for the long-term memory files
 */

#include "Storage.h"

#include <LittleFS.h>
#include <Preferences.h>
#include <SD_MMC.h>
#include <esp_vfs_fat.h>

#include "../app/AppConfig.h"
#include "SdProbe.h"
#include "pins_config.h"

namespace {

// SD_MMC keeps the card handle the IDF formatter needs to itself (protected)
struct SdCardAccess : fs::SDMMCFS {
    static sdmmc_card_t* of(fs::SDMMCFS& s) { return static_cast<SdCardAccess&>(s)._card; }
};

constexpr const char* kPrefs = "storage";
constexpr const char* kFormatKey = "sdfmt";

// what survives a format: the Wi-Fi password / API key (sealed to this board) and the remembered networks
const char* const kKeepFiles[] = {"secrets.json", "wifi_known.json"};

String readSmall(const char* path) {
    String s;
    FILE* f = fopen(path, "rb");
    if (!f) return s;
    char buf[256];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && s.length() < 16384) s.concat(buf, n);
    fclose(f);
    return s;
}

}  // namespace

void Storage::requestFormat() {
    Preferences p;
    if (p.begin(kPrefs, false)) {
        p.putBool(kFormatKey, true);
        p.end();
    }
}

bool Storage::takeFormatRequest() {
    Preferences p;
    if (!p.begin(kPrefs, false)) return false;
    const bool want = p.getBool(kFormatKey, false);
    if (want) p.remove(kFormatKey);  // once, whatever happens next
    p.end();
    return want;
}

// T237 (from the P4's T148): "sdformat confirm" sets the flag and restarts - a card that mounted is formatted here,
// before anything has a file open on it (one the board cannot read was formatted by the mount itself: SdProbe.cpp)
void Storage::formatMounted() {
    String kept[sizeof(kKeepFiles) / sizeof(kKeepFiles[0])];
    char path[96];
    for (size_t i = 0; i < sizeof(kKeepFiles) / sizeof(kKeepFiles[0]); i++) {
        snprintf(path, sizeof(path), "/sdcard/%s/%s", MEMORY_DIR_NAME, kKeepFiles[i]);
        kept[i] = readSmall(path);
    }
    Serial.println("[Storage] Formatting the SD card (sdformat) ...");
    const uint32_t t0 = millis();
    // SD_MMC mounts with allocation unit 0 = one sector: a 64 GB card would get 512-byte clusters (a ~500 MB FAT,
    // slow). 32 KB is what SDXC cards come with
    esp_vfs_fat_mount_config_t cfg = {};
    cfg.max_files = 5;
    cfg.allocation_unit_size = 32 * 1024;
    const esp_err_t err = esp_vfs_fat_sdcard_format_cfg("/sdcard", SdCardAccess::of(SD_MMC), &cfg);
    sdprobe::FormatResult& r = sdprobe::format();
    r.ms = millis() - t0;
    r.result = err == ESP_OK ? 1 : 0;
    snprintf(r.error, sizeof(r.error), "%s", err == ESP_OK ? "" : esp_err_to_name(err));
    if (err != ESP_OK) {
        Serial.printf("[Storage] SD format failed: %s - the card is left as it was\n", esp_err_to_name(err));
        return;
    }
    sdprobe::probeMounted(SdCardAccess::of(SD_MMC));
    Serial.printf("[Storage] SD card formatted in %lu ms: %llu MB free\n", (unsigned long)r.ms,
                  (SD_MMC.totalBytes() - SD_MMC.usedBytes()) / (1024 * 1024));
    if (!makeDirs(SD_MMC, "/sdcard")) return;
    for (size_t i = 0; i < sizeof(kKeepFiles) / sizeof(kKeepFiles[0]); i++) {
        if (!kept[i].length()) continue;
        snprintf(path, sizeof(path), "/sdcard/%s/%s", MEMORY_DIR_NAME, kKeepFiles[i]);
        FILE* f = fopen(path, "wb");
        const bool ok = f && fwrite(kept[i].c_str(), 1, kept[i].length(), f) == kept[i].length();
        if (f) fclose(f);
        Serial.printf("[Storage] kept %s%s\n", kKeepFiles[i], ok ? "" : " - FAILED");
    }
}

bool Storage::makeDirs(fs::FS& fs, const char* mount) {
    char rel[48];
    snprintf(rel, sizeof(rel), "/%s", MEMORY_DIR_NAME);
    if (!fs.exists(rel) && !fs.mkdir(rel)) return false;
    char ep[64];
    snprintf(ep, sizeof(ep), "/%s/episodes", MEMORY_DIR_NAME);
    if (!fs.exists(ep) && !fs.mkdir(ep)) return false;
    snprintf(_agentDir, sizeof(_agentDir), "%s/%s", mount, MEMORY_DIR_NAME);
    snprintf(_episodesDir, sizeof(_episodesDir), "%s/%s/episodes", mount, MEMORY_DIR_NAME);
    return true;
}

bool Storage::mountSd() {
#if defined(SD_NONE)
    return false;  // T259 / T260: no card slot on this board - the memory lives in the LittleFS partition
#elif defined(SD_1BIT_ONLY)
    // T221 (JC3248W535): the slot is wired for SPI - CS / MOSI / CLK / MISO are the SD bus's D3 / CMD / CLK / D0.
    // SDMMC 1-bit on those lines with D3 held high (the card starts in SD mode when D3 is high at CMD0): every other
    // user of SD_MMC (music, files, memory) stays as it is.
    pinMode(SD_D3_CS, OUTPUT);
    digitalWrite(SD_D3_CS, HIGH);
#if defined(HIMAX_CS)
    // T233 (SenseCAP Watcher): the Himax camera chip shares CLK / MOSI / MISO - its CS held high keeps it off the bus
    pinMode(HIMAX_CS, OUTPUT);
    digitalWrite(HIMAX_CS, HIGH);
#endif
    _sd4bit = false;
    if (!SD_MMC.setPins(SD_CLK, SD_CMD, SD_D0) || !SD_MMC.begin("/sdcard", true, false, SDMMC_FREQ_DEFAULT)) {
        SD_MMC.end();
        return false;
    }
    Serial.println("[Storage] SD card mounted (1-bit, SPI-wired slot)");
#else
    // ESP32-S3 routes SDMMC through the GPIO matrix: CLK 38, CMD 40, D0-D3 39/41/48/47
    if (SD_MMC.setPins(SD_CLK, SD_CMD, SD_D0, SD_D1, SD_D2, SD_D3) &&
        SD_MMC.begin("/sdcard", false, false, SDMMC_FREQ_DEFAULT)) {
        Serial.println("[Storage] SD card mounted (4-bit)");
        _sd4bit = true;
    } else {
        _sd4bit = false;
        SD_MMC.end();
        if (!SD_MMC.setPins(SD_CLK, SD_CMD, SD_D0) || !SD_MMC.begin("/sdcard", true, false, SDMMC_FREQ_DEFAULT)) {
            SD_MMC.end();
            return false;
        }
        Serial.println("[Storage] SD card mounted (1-bit fallback)");
    }
#endif
    if (SD_MMC.cardType() == CARD_NONE) {
        SD_MMC.end();
        return false;
    }
    Serial.printf("[Storage] SD size %llu MB, used %llu MB\n", SD_MMC.cardSize() / (1024 * 1024),
                  SD_MMC.usedBytes() / (1024 * 1024));
    if (_formatNow && sdprobe::format().result < 0) formatMounted();  // (not formatted by the mount already)
    return makeDirs(SD_MMC, "/sdcard");
}

bool Storage::mountFlash() {
    if (!LittleFS.begin(true, "/littlefs", 10, "spiffs")) return false;
    Serial.printf("[Storage] LittleFS mounted (%u KB total)\n", (unsigned)(LittleFS.totalBytes() / 1024));
    return makeDirs(LittleFS, "/littlefs");
}

bool Storage::begin() {
    _formatNow = takeFormatRequest();
    sdprobe::setFormatOnFail(_formatNow);
    const bool sd = mountSd();
    _formatNow = false;  // a remount later never formats
    sdprobe::setFormatOnFail(false);
    if (sd) {
        _kind = StorageKind::SdCard;
    } else if (mountFlash()) {
        Serial.println("[Storage] No SD card - using internal flash (smaller, 30-day episode log)");
        _kind = StorageKind::Flash;
    } else {
        Serial.println("[Storage] ERROR: no storage - memory will not persist");
        _kind = StorageKind::None;
        return false;
    }
    Serial.printf("[Storage] Agent data in %s\n", _agentDir);
    return true;
}

const char* Storage::sdState() const {
    if (_kind == StorageKind::SdCard) return "ok";
    const int err = sdprobe::lastMountError();
    if (err == ESP_OK) return "error";  // mounted, but the agent folder could not be made (write protected / broken)
    if (err == ESP_FAIL) return sdprobe::last().readOk ? "unreadable" : "error";
    return "none";
}

const char* Storage::kindName() const {
    switch (_kind) {
        case StorageKind::SdCard: return "sd_card";
        case StorageKind::Flash: return "internal_flash";
        default: return "none";
    }
}

uint64_t Storage::totalBytes() const {
    if (_kind == StorageKind::SdCard) return SD_MMC.totalBytes();
    if (_kind == StorageKind::Flash) return LittleFS.totalBytes();
    return 0;
}

uint64_t Storage::usedBytes() const {
    if (_kind == StorageKind::SdCard) return SD_MMC.usedBytes();
    if (_kind == StorageKind::Flash) return LittleFS.usedBytes();
    return 0;
}

// ============================================================
// T125: a card that stopped answering is mounted again
// ============================================================

volatile uint32_t Storage::s_errors = 0;
volatile bool Storage::s_forceRemount = false;

void Storage::reportError() { s_errors = s_errors + 1; }

void Storage::requestRemount() {
    s_forceRemount = true;
    reportError();
}

void Storage::poll(uint32_t now) {
    if (_kind != StorageKind::SdCard || s_errors == _seenErrors || (int32_t)(now - _nextCheck) < 0) return;
    _seenErrors = s_errors;
    // a file that is not there (or a full card) is not a dead card: ask the card itself
    static uint8_t* sector = (uint8_t*)heap_caps_malloc(512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!sector) return;
    const bool forced = s_forceRemount;
    s_forceRemount = false;
    if (!forced && SD_MMC.readRAW(sector, 0)) {
        _failedTries = 0;
        _nextCheck = now + 2000;
        return;
    }
    Serial.println(forced ? "[Storage] Mounting the SD card again (console)" : "[Storage] SD card stopped answering - mounting it again");
    SD_MMC.end();
    const bool ok = mountSd();  // same mount point and paths: open-per-write users carry on by themselves
    _remounts++;
    if (ok && SD_MMC.readRAW(sector, 0)) {
        Serial.printf("[Storage] SD card back (%s, remount %lu)\n", _sd4bit ? "4-bit" : "1-bit", (unsigned long)_remounts);
        _failedTries = 0;
        _nextCheck = now + 2000;
        _seenErrors = s_errors;  // errors from before the remount are answered
    } else {
        _failedTries++;
        Serial.printf("[Storage] SD card still not answering (try %u) - again in %u s\n", (unsigned)_failedTries,
                      _failedTries < 5 ? 5u : 60u);
        _nextCheck = now + (_failedTries < 5 ? 5000 : 60000);
        _seenErrors = s_errors - 1;  // keep checking without a new error
    }
}
