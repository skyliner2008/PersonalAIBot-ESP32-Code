/**
 * @file SdBoot.cpp
 * @brief T237: file system of an SD card from its MBR / boot sector
 */

#include "SdBoot.h"

#include <string.h>

namespace sdboot {

namespace {

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
bool signed55aa(const uint8_t* s) { return s[510] == 0x55 && s[511] == 0xAA; }
bool pow2(uint32_t v) { return v && !(v & (v - 1)); }

// a FAT boot sector: jump instruction + a sane BPB (what FatFs itself checks)
bool fatBpb(const uint8_t* s) {
    const uint16_t bps = le16(s + 11);
    return (s[0] == 0xEB || s[0] == 0xE9 || s[0] == 0xE8) && bps >= 512 && bps <= 4096 && pow2(bps) && pow2(s[13]) &&
           le16(s + 14) != 0 && s[16] != 0;
}

}  // namespace

bool mbrFirstPartition(const uint8_t* s, uint32_t& lba, uint8_t& type) {
    lba = 0;
    type = 0;
    if (!signed55aa(s)) return false;
    // a boot sector is no partition table, even with 0x55AA
    if (!memcmp(s + 3, "EXFAT   ", 8) || !memcmp(s + 3, "NTFS    ", 8) || fatBpb(s)) return false;
    bool table = true;
    for (int i = 0; i < 4; i++) {
        const uint8_t* e = s + 446 + 16 * i;
        if (e[0] != 0x00 && e[0] != 0x80) table = false;  // boot flag is 0 or 0x80 in a real table
    }
    if (!table) return false;
    for (int i = 0; i < 4; i++) {
        const uint8_t* e = s + 446 + 16 * i;
        const uint32_t start = le32(e + 8);
        if (e[4] && start && le32(e + 12)) {
            lba = start;
            type = e[4];
            return true;
        }
    }
    return true;  // an empty table
}

Info parseBootSector(const uint8_t* s) {
    Info r;
    if (!memcmp(s + 3, "EXFAT   ", 8)) {
        r.fs = Fs::ExFat;
        if (s[108] >= 9 && s[108] <= 12 && s[109] <= 25 - s[108]) r.clusterBytes = 1u << (s[108] + s[109]);
        return r;
    }
    if (!memcmp(s + 3, "NTFS    ", 8)) {
        r.fs = Fs::Ntfs;
        const uint16_t bps = le16(s + 11);
        const uint8_t spc = s[13];
        // above 0x80 the byte is negative: 2^-n sectors per cluster
        if (pow2(bps)) r.clusterBytes = spc <= 0x80 ? (uint32_t)bps * spc : (spc >= 0xF4 ? (uint32_t)bps << (256 - spc) : 0);
        return r;
    }
    if (!signed55aa(s)) {
        bool blank = true;
        for (int i = 0; i < 512 && blank; i++) blank = s[i] == 0x00 || s[i] == 0xFF;
        r.fs = blank ? Fs::None : Fs::Other;
        return r;
    }
    if (!fatBpb(s)) {
        r.fs = Fs::Other;
        return r;
    }
    const uint32_t bps = le16(s + 11), spc = s[13];
    r.clusterBytes = bps * spc;
    const uint32_t fatSz = le16(s + 22) ? le16(s + 22) : le32(s + 36);
    const uint32_t total = le16(s + 19) ? le16(s + 19) : le32(s + 32);
    const uint32_t rootSectors = (le16(s + 17) * 32u + bps - 1) / bps;
    const uint32_t meta = le16(s + 14) + s[16] * fatSz + rootSectors;
    if (!le16(s + 22) || total <= meta) {
        r.fs = le16(s + 22) ? Fs::Other : Fs::Fat32;  // FAT32: the 16-bit FAT size is 0
        return r;
    }
    const uint32_t clusters = (total - meta) / spc;  // the FAT type comes from the cluster count (Microsoft's rule)
    r.fs = clusters < 4085 ? Fs::Fat12 : (clusters < 65525 ? Fs::Fat16 : Fs::Fat32);
    return r;
}

Info identify(const uint8_t* s0, bool (*readSector)(uint32_t, uint8_t*, void*), void* ctx) {
    uint32_t lba = 0;
    uint8_t type = 0;
    if (!mbrFirstPartition(s0, lba, type)) return parseBootSector(s0);
    Info r;
    if (!lba) {  // an MBR with no partition
        r.fs = Fs::None;
        return r;
    }
    r.volumeLba = lba;
    uint8_t buf[512];
    if (!readSector || !readSector(lba, buf, ctx)) {
        // only the table's word: 0x07 exFAT / NTFS, 0x0B / 0x0C FAT32, 0x04 / 0x06 / 0x0E FAT16
        r.fs = type == 0x0B || type == 0x0C ? Fs::Fat32 : (type == 0x04 || type == 0x06 || type == 0x0E ? Fs::Fat16 : Fs::Unknown);
        return r;
    }
    const Info v = parseBootSector(buf);
    r.fs = v.fs;
    r.clusterBytes = v.clusterBytes;
    return r;
}

const char* name(Fs fs) {
    switch (fs) {
        case Fs::None: return "none";
        case Fs::Fat12: return "FAT12";
        case Fs::Fat16: return "FAT16";
        case Fs::Fat32: return "FAT32";
        case Fs::ExFat: return "exFAT";
        case Fs::Ntfs: return "NTFS";
        case Fs::Other: return "other";
        default: return "?";
    }
}

}  // namespace sdboot
