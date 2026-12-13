/**
 * @file SdProbe.cpp
 * @brief T237: Arduino's SD mount wrapped - the card's state and format of an unreadable card (see SdProbe.h)
 */

#include "SdProbe.h"

#include <Arduino.h>
#include <driver/sdmmc_host.h>
#include <esp_heap_caps.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <string.h>

namespace sdprobe {

namespace {

Card s_card;
esp_err_t s_mountErr = ESP_ERR_NOT_FOUND;
bool s_formatOnFail = false;
FormatResult s_format;

bool readSector(uint32_t lba, uint8_t* buf, void* ctx) {
    static uint8_t* dma = (uint8_t*)heap_caps_malloc(512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!dma || sdmmc_read_sectors((sdmmc_card_t*)ctx, dma, lba, 1) != ESP_OK) return false;
    memcpy(buf, dma, 512);
    return true;
}

void probe(sdmmc_card_t* card) {
    s_card = Card();
    s_card.answered = true;
    s_card.cardMb = (uint32_t)((uint64_t)card->csd.capacity * card->csd.sector_size / (1024 * 1024));
    uint8_t s0[512];
    if (!readSector(0, s0, card)) return;
    s_card.readOk = true;
    s_card.info = sdboot::identify(s0, readSector, card);
}

// The mount failed after the card answered: bring the bus up again with the very same settings (pins, width, the
// P4's power channel, which Arduino still holds) and look at the first sectors
void probeUnmountable(const sdmmc_host_t* host, const void* slot) {
    s_card = Card();
    if (!host->init || host->init() != ESP_OK) return;
    sdmmc_card_t card;
    memset(&card, 0, sizeof(card));
    if (sdmmc_host_init_slot(host->slot, (const sdmmc_slot_config_t*)slot) == ESP_OK && sdmmc_card_init(host, &card) == ESP_OK) {
        probe(&card);
    }
    if (host->flags & SDMMC_HOST_FLAG_DEINIT_ARG) {
        if (host->deinit_p) host->deinit_p(host->slot);
    } else if (host->deinit) {
        host->deinit();
    }
}

}  // namespace

void setFormatOnFail(bool on) { s_formatOnFail = on; }
const Card& last() { return s_card; }
int lastMountError() { return (int)s_mountErr; }
void probeMounted(sdmmc_card_t* card) {
    if (card) probe(card);
}
FormatResult& format() { return s_format; }

}  // namespace sdprobe

using namespace sdprobe;

extern "C" esp_err_t __real_esp_vfs_fat_sdmmc_mount(const char* base_path, const sdmmc_host_t* host_config,
                                                    const void* slot_config, const esp_vfs_fat_mount_config_t* mount_config,
                                                    sdmmc_card_t** out_card);

extern "C" esp_err_t __wrap_esp_vfs_fat_sdmmc_mount(const char* base_path, const sdmmc_host_t* host_config,
                                                    const void* slot_config, const esp_vfs_fat_mount_config_t* mount_config,
                                                    sdmmc_card_t** out_card) {
    esp_vfs_fat_mount_config_t cfg = *mount_config;
    cfg.allocation_unit_size = 32 * 1024;  // what SDXC cards come with (only used by a format)
    cfg.format_if_mount_failed = false;    // never by itself: only after "sdformat confirm"
    esp_err_t err = __real_esp_vfs_fat_sdmmc_mount(base_path, host_config, slot_config, &cfg, out_card);
    if (err == ESP_OK) {
        if (out_card && *out_card) probe(*out_card);
    } else if (err == ESP_FAIL) {
        probeUnmountable(host_config, slot_config);
        Serial.printf("[Storage] SD card (%lu MB) did not mount: file system %s - the board reads FAT32 only\n",
                      (unsigned long)s_card.cardMb, s_card.readOk ? sdboot::name(s_card.info.fs) : "unreadable");
        if (s_formatOnFail && s_card.readOk) {
            const sdboot::Fs was = s_card.info.fs;
            Serial.printf("[Storage] Formatting the SD card (%s -> FAT32, 32 KB clusters) ...\n", sdboot::name(was));
            cfg.format_if_mount_failed = true;
            const uint32_t t0 = millis();
            err = __real_esp_vfs_fat_sdmmc_mount(base_path, host_config, slot_config, &cfg, out_card);
            s_format.ms = millis() - t0;
            s_format.result = err == ESP_OK ? 1 : 0;
            if (err == ESP_OK) {
                s_formatOnFail = false;
                s_format.error[0] = 0;
                if (out_card && *out_card) probe(*out_card);
                Serial.printf("[Storage] SD card formatted in %lu ms\n", (unsigned long)s_format.ms);
            } else {
                snprintf(s_format.error, sizeof(s_format.error), "%s", esp_err_to_name(err));
                Serial.printf("[Storage] SD format failed: %s\n", s_format.error);
            }
        }
    }
    s_mountErr = err;
    return err;
}
