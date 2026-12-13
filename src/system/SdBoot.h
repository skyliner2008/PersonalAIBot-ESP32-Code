/**
 * @file SdBoot.h
 * @brief T237: what file system an SD card carries, read from its first sectors (MBR / boot sector)
 *
 * The board's FatFs reads FAT12 / 16 / 32 only (FF_FS_EXFAT 0 in the prebuilt framework): a 64-128 GB SDXC card comes
 * formatted exFAT and does not mount. This tells the user why ("exFAT - format it") instead of "no SD card".
 * Pure code (no Arduino): host_tests/test_sdboot.cpp.
 */

#pragma once

#include <stdint.h>

namespace sdboot {

enum class Fs : uint8_t { Unknown, None, Fat12, Fat16, Fat32, ExFat, Ntfs, Other };

struct Info {
    Fs fs = Fs::Unknown;
    uint32_t volumeLba = 0;     // where the boot sector is (0 = no partition table)
    uint32_t clusterBytes = 0;  // FAT / exFAT / NTFS cluster size (0 = unknown)
};

/** sector 0 an MBR -> the first used partition's start (true), else false (no table: sector 0 is the boot sector). */
bool mbrFirstPartition(const uint8_t* sector0, uint32_t& lba, uint8_t& type);

/** A volume boot sector -> file system + cluster size. */
Info parseBootSector(const uint8_t* sector);

/**
 * The whole check: sector 0, and through an MBR the partition's boot sector (read with readSector(lba, buf, ctx)
 * into a 512-byte buffer). An MBR without a partition is Fs::None.
 */
Info identify(const uint8_t* sector0, bool (*readSector)(uint32_t lba, uint8_t* buf, void* ctx), void* ctx);

/** "FAT32", "exFAT", "NTFS", "none", "?" ... */
const char* name(Fs fs);

}  // namespace sdboot
