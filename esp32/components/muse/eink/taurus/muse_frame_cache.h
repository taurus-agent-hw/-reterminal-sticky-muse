#pragma once
// Ported from Taurus Sticky v2.0 R179 (sticky_frame_cache.h) into native Muse Sticky.
// PackBits-compressed 48,000-byte 1-bit e-ink framebuffer codec + 64-slot ring header
// for wear-leveled deep-sleep old-plane caching (partial FAST_REFRESH after wakeup).

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace muse_frame_cache {

static constexpr uint32_t kMagic = 0x53544B46u;   // 'STKF'
static constexpr size_t kFrameBytes = 48000u;     // 800x480 1bpp
static constexpr size_t kBaseOffset = 0x20000u;   // Reserved past sleep-image area
static constexpr size_t kSlotSpan = 49152u;       // 12 * 4096 B
static constexpr size_t kRingSlots = 64u;
static constexpr uint16_t kFmtRaw = 0u;
static constexpr uint16_t kFmtPackBits = 1u;

struct __attribute__((packed)) SlotHeader {
    uint32_t magic;
    uint32_t seq;
    uint32_t rawCrc32;
    uint32_t payloadLen;
    uint16_t format;
    uint16_t reserved;
};
static_assert(sizeof(SlotHeader) == 20, "SlotHeader must be 20 bytes");

inline size_t packBitsEncode(const uint8_t* src, size_t len, uint8_t* dst, size_t maxDst) {
    if (!src || !dst) return 0u;
    size_t i = 0, o = 0;
    while (i < len) {
        size_t run = 1;
        while (i + run < len && run < 128 && src[i + run] == src[i]) ++run;
        if (run >= 3) {
            if (o + 2 > maxDst) return 0u;
            dst[o++] = static_cast<uint8_t>(257u - run);
            dst[o++] = src[i];
            i += run;
            continue;
        }
        const size_t litStart = i;
        size_t litLen = 0;
        while (i < len && litLen < 128) {
            size_t ahead = 1;
            while (i + ahead < len && ahead < 3 && src[i + ahead] == src[i]) ++ahead;
            if (ahead >= 3) break;
            ++i;
            ++litLen;
        }
        if (litLen == 0) continue;
        if (o + 1 + litLen > maxDst) return 0u;
        dst[o++] = static_cast<uint8_t>(litLen - 1u);
        memcpy(dst + o, src + litStart, litLen);
        o += litLen;
    }
    return o;
}

inline size_t packBitsDecode(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t maxDst) {
    if (!src || !dst) return 0u;
    size_t i = 0, o = 0;
    while (i < srcLen) {
        const uint8_t hdr = src[i++];
        if (hdr < 128u) {
            const size_t count = static_cast<size_t>(hdr) + 1u;
            if (i + count > srcLen || o + count > maxDst) return 0u;
            memcpy(dst + o, src + i, count);
            i += count;
            o += count;
        } else if (hdr > 128u) {
            const size_t count = 257u - static_cast<size_t>(hdr);
            if (i >= srcLen || o + count > maxDst) return 0u;
            memset(dst + o, src[i++], count);
            o += count;
        }
        // hdr == 128 is PackBits no-op
    }
    return o;
}

inline size_t slotOffset(uint32_t seq) {
    return kBaseOffset + static_cast<size_t>(seq % kRingSlots) * kSlotSpan;
}

}  // namespace muse_frame_cache
