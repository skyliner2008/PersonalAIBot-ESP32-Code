/**
 * @file GzipInflate.h
 * @brief Portable RFC 1952 gzip header parser + streaming miniz/tinfl step helper (T168)
 *
 * Extracted from GzipHttpStream so host_tests can verify truncated headers, mid-block network stalls, and the
 * ROM tinfl zero-padding trap without ESP32 Wi-Fi / TLS headers.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gzip {

// Must match ESP-ROM <miniz.h> (checked by static_assert in GzipHttpStream.h).
constexpr uint32_t kTinflFlagHasMoreInput = 2;
constexpr size_t kTinflLzDictSize = 32768;

/**
 * Skip an RFC 1952 gzip header (magic 1f 8b, deflate method 8, flags, 6 fixed bytes, optional FEXTRA / FNAME /
 * FCOMMENT / FHCRC). Any premature EOF (< 0 from `nextByte`) marks `truncated = true` and returns false.
 */
template <typename NextByte>
inline bool skipHeader(NextByte&& nextByte, bool& truncated) {
    auto b = [&]() -> int {
        const int c = nextByte();
        if (c < 0) truncated = true;
        return c;
    };
    if (b() != 0x1f || b() != 0x8b || b() != 8) return false;
    const int flags = b();
    if (flags < 0) return false;
    for (int i = 0; i < 6; i++) {
        if (b() < 0) return false;
    }
    if (flags & 4) {  // FEXTRA: 16-bit little-endian length
        const int lo = b();
        const int hi = b();
        if (lo < 0 || hi < 0) return false;
        const int xlen = lo + (hi << 8);
        for (int i = 0; i < xlen; i++) {
            if (b() < 0) return false;
        }
    }
    if (flags & 8) {  // FNAME: NUL-terminated
        for (;;) {
            const int c = b();
            if (c < 0) return false;
            if (c == 0) break;
        }
    }
    if (flags & 16) {  // FCOMMENT: NUL-terminated
        for (;;) {
            const int c = b();
            if (c < 0) return false;
            if (c == 0) break;
        }
    }
    if (flags & 2) {  // FHCRC: 2 bytes
        if (b() < 0 || b() < 0) return false;
    }
    return true;
}

/**
 * Produce the next chunk of decompressed bytes in `out` / `outLen` from the 32 KB `dict` ring buffer.
 *
 * CRITICAL (T168): Always pass `kTinflFlagHasMoreInput` (TINFL_FLAG_HAS_MORE_INPUT) to `decompress`, even after
 * `refill()` hits EOF / network stall (`more == false`). In ESP32 ROM miniz (v9.1.15), clearing
 * TINFL_FLAG_HAS_MORE_INPUT makes TINFL_GET_BYTE synthesize endless 0x00 bytes when input runs dry: if a download
 * stalls mid-Huffman block (where code 000... is a literal/match, never EOB 256), tinfl emits 32 KB of phantom
 * characters with TINFL_STATUS_HAS_MORE_OUTPUT (2) forever, locking webTools at priority 4 and starving UI/console.
 * Because every valid deflate stream ends with BFINAL=1 + EOB 256 (followed in gzip by an 8-byte CRC32/ISIZE
 * trailer), tinfl always reaches TINFL_STATUS_DONE (0) with TINFL_FLAG_HAS_MORE_INPUT set.
 */
template <typename RefillFn, typename DecompressFn>
inline bool inflateStep(uint8_t* in, size_t& inPos, size_t& inLen, uint8_t* dict, size_t& dictPos,
                        const uint8_t*& out, size_t& outLen, bool& infDone, bool& truncated,
                        RefillFn&& refill, DecompressFn&& decompress) {
    while (!infDone) {
        const bool more = (inPos < inLen) || refill();
        size_t inSize = inLen - inPos;
        size_t outSize = kTinflLzDictSize - dictPos;
        const int st = (int)decompress(in + inPos, &inSize, dict, dict + dictPos, &outSize, kTinflFlagHasMoreInput);
        inPos += inSize;
        if (st < 0) {  // TINFL_STATUS_FAILED / BAD_PARAM / ADLER32_MISMATCH
            truncated = true;
            infDone = true;
            return false;
        }
        if (st == 0) {  // TINFL_STATUS_DONE (8-byte gzip trailer is not needed)
            infDone = true;
        } else if ((st == 1 && !more) || (inSize == 0 && outSize == 0)) {
            // NEEDS_MORE_INPUT at EOF/stall, or zero forward progress -> stream truncated
            truncated = true;
            infDone = true;
        }
        if (outSize) {
            out = dict + dictPos;
            outLen = outSize;
            dictPos = (dictPos + outSize) & (kTinflLzDictSize - 1);
            return true;
        }
    }
    return false;
}

}  // namespace gzip
