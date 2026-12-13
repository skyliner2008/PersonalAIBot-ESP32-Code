/**
 * @file test_sdboot.cpp
 * @brief T237: SD card file system from the MBR / boot sector (src/system/SdBoot.h)
 */

#include "system/SdBoot.h"
#include "test_framework.h"

#include <string.h>

namespace {

void put16(uint8_t* p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (v >> (8 * i)) & 0xFF; }
void sign(uint8_t* s) { s[510] = 0x55; s[511] = 0xAA; }

// an MBR with one partition of this type at lba
void mbr(uint8_t* s, uint8_t type, uint32_t lba, uint32_t sectors) {
    memset(s, 0, 512);
    uint8_t* e = s + 446;
    e[4] = type;
    put32(e + 8, lba);
    put32(e + 12, sectors);
    sign(s);
}

// a FAT32 boot sector as Windows / FatFs write it
void fat32(uint8_t* s, uint8_t spc, uint32_t totalSectors) {
    memset(s, 0, 512);
    s[0] = 0xEB; s[1] = 0x58; s[2] = 0x90;
    memcpy(s + 3, "MSDOS5.0", 8);
    put16(s + 11, 512);
    s[13] = spc;
    put16(s + 14, 32);   // reserved
    s[16] = 2;           // FATs
    put32(s + 32, totalSectors);
    put32(s + 36, totalSectors / spc * 4 / 512 + 1);  // sectors per FAT
    memcpy(s + 82, "FAT32   ", 8);
    sign(s);
}

void exfat(uint8_t* s, uint8_t bpsShift, uint8_t spcShift) {
    memset(s, 0, 512);
    s[0] = 0xEB; s[1] = 0x76; s[2] = 0x90;
    memcpy(s + 3, "EXFAT   ", 8);
    s[108] = bpsShift;
    s[109] = spcShift;
    sign(s);
}

struct Disk {
    uint32_t lba = 0;
    uint8_t vbr[512];
    int reads = 0;
};

bool readDisk(uint32_t lba, uint8_t* buf, void* ctx) {
    Disk* d = (Disk*)ctx;
    d->reads++;
    if (lba != d->lba) return false;
    memcpy(buf, d->vbr, 512);
    return true;
}

}  // namespace

TEST(sdboot_exfat_card_through_mbr) {
    // a new 128 GB SDXC card: MBR, one partition (type 0x07) at 32768, exFAT with 128 KB clusters
    uint8_t s0[512];
    mbr(s0, 0x07, 32768, 249737216);
    Disk d;
    d.lba = 32768;
    exfat(d.vbr, 9, 8);
    const sdboot::Info i = sdboot::identify(s0, readDisk, &d);
    CHECK(i.fs == sdboot::Fs::ExFat);
    CHECK_EQ(i.volumeLba, 32768u);
    CHECK_EQ(i.clusterBytes, 128u * 1024);
    CHECK(!strcmp(sdboot::name(i.fs), "exFAT"));
    CHECK_EQ(d.reads, 1);
}

TEST(sdboot_fat32_card_through_mbr) {
    uint8_t s0[512];
    mbr(s0, 0x0C, 8192, 249737216);
    Disk d;
    d.lba = 8192;
    fat32(d.vbr, 64, 249737216);  // 32 KB clusters
    const sdboot::Info i = sdboot::identify(s0, readDisk, &d);
    CHECK(i.fs == sdboot::Fs::Fat32);
    CHECK_EQ(i.clusterBytes, 32u * 1024);
    // the same with 512-byte clusters (what a format with allocation unit 0 gives): still FAT32, small clusters
    fat32(d.vbr, 1, 249737216);
    const sdboot::Info j = sdboot::identify(s0, readDisk, &d);
    CHECK(j.fs == sdboot::Fs::Fat32);
    CHECK_EQ(j.clusterBytes, 512u);
}

TEST(sdboot_superfloppy_and_blank) {
    // no partition table: sector 0 is the boot sector (a FAT boot sector has 0x55AA too - not an MBR)
    uint8_t s0[512];
    fat32(s0, 64, 60000000);
    uint32_t lba;
    uint8_t type;
    CHECK(!sdboot::mbrFirstPartition(s0, lba, type));
    sdboot::Info i = sdboot::identify(s0, readDisk, nullptr);
    CHECK(i.fs == sdboot::Fs::Fat32);
    CHECK_EQ(i.volumeLba, 0u);
    exfat(s0, 9, 6);
    i = sdboot::identify(s0, readDisk, nullptr);
    CHECK(i.fs == sdboot::Fs::ExFat);
    CHECK_EQ(i.clusterBytes, 32u * 1024);
    // an erased card: all zeros
    memset(s0, 0, 512);
    CHECK(sdboot::identify(s0, readDisk, nullptr).fs == sdboot::Fs::None);
    memset(s0, 0xFF, 512);
    CHECK(sdboot::identify(s0, readDisk, nullptr).fs == sdboot::Fs::None);
    // an MBR with no partition
    mbr(s0, 0, 0, 0);
    CHECK(sdboot::identify(s0, readDisk, nullptr).fs == sdboot::Fs::None);
    // something else (no signature, not blank)
    memset(s0, 0x37, 512);
    CHECK(sdboot::identify(s0, readDisk, nullptr).fs == sdboot::Fs::Other);
}

TEST(sdboot_ntfs_and_fat16) {
    uint8_t s0[512];
    mbr(s0, 0x07, 2048, 60000000);
    Disk d;
    d.lba = 2048;
    memset(d.vbr, 0, 512);
    d.vbr[0] = 0xEB; d.vbr[1] = 0x52; d.vbr[2] = 0x90;
    memcpy(d.vbr + 3, "NTFS    ", 8);
    put16(d.vbr + 11, 512);
    d.vbr[13] = 8;
    sign(d.vbr);
    sdboot::Info i = sdboot::identify(s0, readDisk, &d);
    CHECK(i.fs == sdboot::Fs::Ntfs);
    CHECK_EQ(i.clusterBytes, 4096u);
    // a 2 GB FAT16 card: 32 KB clusters, 16-bit FAT size
    memset(d.vbr, 0, 512);
    d.vbr[0] = 0xEB; d.vbr[1] = 0x3C; d.vbr[2] = 0x90;
    put16(d.vbr + 11, 512);
    d.vbr[13] = 64;
    put16(d.vbr + 14, 1);
    d.vbr[16] = 2;
    put16(d.vbr + 17, 512);   // root entries
    put32(d.vbr + 32, 3900000);
    put16(d.vbr + 22, 239);   // sectors per FAT
    sign(d.vbr);
    i = sdboot::identify(s0, readDisk, &d);
    CHECK(i.fs == sdboot::Fs::Fat16);
    CHECK_EQ(i.clusterBytes, 32u * 1024);
}

TEST(sdboot_partition_unreadable_uses_table_type) {
    uint8_t s0[512];
    mbr(s0, 0x0C, 8192, 1000000);
    Disk d;
    d.lba = 1;  // reads of 8192 fail
    sdboot::Info i = sdboot::identify(s0, readDisk, &d);
    CHECK(i.fs == sdboot::Fs::Fat32);
    CHECK_EQ(i.clusterBytes, 0u);
    mbr(s0, 0x07, 8192, 1000000);
    i = sdboot::identify(s0, readDisk, &d);
    CHECK(i.fs == sdboot::Fs::Unknown);  // 0x07 is exFAT or NTFS
}
