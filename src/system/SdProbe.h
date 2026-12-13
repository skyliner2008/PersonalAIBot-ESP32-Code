/**
 * @file SdProbe.h
 * @brief T237: what is in the SD slot, also when it does not mount, and formatting a card the board cannot read
 *
 * SD_MMC.begin() only says "false" - no card and an exFAT card look the same. The link flag
 * -Wl,--wrap=esp_vfs_fat_sdmmc_mount (platformio.ini) routes Arduino's mount through SdProbe.cpp, which
 *  - keeps the mount's result (ESP_FAIL = a card answered but its file system did not mount),
 *  - reads the card's boot sector with the same bus settings (exFAT / NTFS / blank, its size),
 *  - formats such a card when asked (sdformat confirm) with 32 KB clusters - Arduino passes allocation unit 0, which
 *    the IDF turns into one sector: a 128 GB card would get 512-byte clusters and a ~1 GB FAT.
 */

#pragma once

#include <sd_protocol_types.h>
#include <stdint.h>

#include "SdBoot.h"

namespace sdprobe {

struct Card {
    bool answered = false;  // a card replied on the bus
    bool readOk = false;    // its first sector could be read
    sdboot::Info info;
    uint32_t cardMb = 0;
};

/** The mounts after this may format a card whose file system they cannot read (boot of "sdformat confirm"). */
void setFormatOnFail(bool on);
/** What the last mount saw. */
const Card& last();
/** The last esp_vfs_fat_sdmmc_mount result: ESP_OK, ESP_FAIL (a card, no file system) or a bus error. */
int lastMountError();
/** Read a mounted card's boot sector again (after a format). */
void probeMounted(sdmmc_card_t* card);

struct FormatResult {
    int8_t result = -1;  // -1 none this boot, 0 failed, 1 done
    uint32_t ms = 0;
    char error[40] = "";
};
FormatResult& format();

}  // namespace sdprobe
