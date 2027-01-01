#pragma once
/* TCH7 Compact Variable-Length Flash Chat History Codec (Dual 64 KB Ping-Pong Slots).
 * Pure C++ header-only implementation for host ASan/UBSan testing and ESP32-S3 Flash storage.
 *
 * Partition layout (128 KB chat_hist = 0x20000):
 *   Slot A: offset 0x00000, size 65536 B
 *   Slot B: offset 0x10000, size 65536 B
 *
 * Slot binary format:
 *   [Tch7Header (32 B)]
 *   [Tch7Meta[count] (count * 36 B)]
 *   [Packed UTF-8 string pool (pool_bytes)]
 */
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace muse_tch7 {

static constexpr uint32_t kMagic = 0x54434837u; /* "TCH7" */
static constexpr uint16_t kVersion = 7u;
static constexpr size_t kSlotSize = 65536u;
static constexpr size_t kMaxTurns = 128u;

struct __attribute__((packed)) Tch7Header {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t generation;
    uint32_t next_seq;
    uint32_t pool_bytes;
    uint32_t crc32;
    uint32_t reserved0;
    uint32_t reserved1;
};
static_assert(sizeof(Tch7Header) == 32u, "Tch7Header must be 32 bytes");

struct __attribute__((packed)) Tch7Meta {
    uint32_t seq_id;
    int64_t ts;
    uint8_t source;
    uint8_t flags;
    uint8_t layout;
    uint8_t reserved;
    uint16_t push_id_off;
    uint16_t push_id_len;
    uint16_t title_off;
    uint16_t title_len;
    uint16_t img_off;
    uint16_t img_len;
    uint16_t user_off;
    uint16_t user_len;
    uint16_t reply_off;
    uint16_t reply_len;
};
static_assert(sizeof(Tch7Meta) == 36u, "Tch7Meta must be 36 bytes");

struct TurnView {
    uint8_t source = 0;
    uint8_t flags = 0;
    uint8_t layout = 0;
    uint32_t seq_id = 0;
    int64_t ts = 0;
    const char *push_id = "";
    const char *title = "";
    const char *image_path = "";
    const char *user_text = "";
    const char *reply_text = "";
};

inline uint32_t crc32_update(uint32_t crc, const void *data, size_t len) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

inline uint32_t compute_slot_crc32(const Tch7Header &hdr, const uint8_t *body, size_t body_len) {
    Tch7Header tmp = hdr;
    tmp.crc32 = 0u;
    uint32_t c = crc32_update(0u, &tmp, sizeof(tmp));
    if (body && body_len > 0u) {
        c = crc32_update(c, body, body_len);
    }
    return c;
}

/* Encodes oldest->newest TurnView array into slot_buf (cap == kSlotSize).
 * Automatically drops oldest turns if total packed size exceeds slot_cap.
 * Returns total encoded bytes (<= slot_cap), or 0 on error.
 */
inline size_t encode_slot(uint8_t *slot_buf, size_t slot_cap,
                          const TurnView *turns, size_t turn_count,
                          uint32_t generation, uint32_t next_seq,
                          size_t *out_kept = nullptr) {
    if (!slot_buf || slot_cap < sizeof(Tch7Header)) return 0u;
    if (!turns) turn_count = 0u;

    auto str_len_capped = [](const char *s, size_t max_l) -> uint16_t {
        if (!s) return 0u;
        size_t n = std::strlen(s);
        if (n > max_l) n = max_l;
        return static_cast<uint16_t>(n);
    };

    /* Pick the largest suffix [start_idx .. turn_count) that fits in slot_cap & kMaxTurns */
    size_t start_idx = (turn_count > kMaxTurns) ? (turn_count - kMaxTurns) : 0u;
    size_t pool_total = 0u;
    size_t kept = 0u;
    for (;;) {
        kept = turn_count - start_idx;
        pool_total = 0u;
        for (size_t i = start_idx; i < turn_count; ++i) {
            pool_total += str_len_capped(turns[i].push_id, 40u);
            pool_total += str_len_capped(turns[i].title, 96u);
            pool_total += str_len_capped(turns[i].image_path, 64u);
            pool_total += str_len_capped(turns[i].user_text, 192u);
            pool_total += str_len_capped(turns[i].reply_text, 6144u);
        }
        const size_t total_sz = sizeof(Tch7Header) + kept * sizeof(Tch7Meta) + pool_total;
        if (total_sz <= slot_cap && pool_total <= 65535u) break;
        if (start_idx >= turn_count) return 0u;
        ++start_idx;
    }

    const size_t meta_bytes = kept * sizeof(Tch7Meta);
    const size_t total_sz = sizeof(Tch7Header) + meta_bytes + pool_total;
    std::memset(slot_buf, 0, total_sz);

    uint8_t *meta_ptr = slot_buf + sizeof(Tch7Header);
    uint8_t *pool_ptr = meta_ptr + meta_bytes;
    uint32_t pool_off = 0u;

    struct Span { uint16_t off; uint16_t len; };
    auto append_str = [&](const char *s, size_t max_l) -> Span {
        const uint16_t len = str_len_capped(s, max_l);
        const uint16_t off = static_cast<uint16_t>(pool_off);
        if (len > 0u) {
            std::memcpy(pool_ptr + pool_off, s, len);
            pool_off += len;
        }
        return Span{off, len};
    };

    for (size_t k = 0; k < kept; ++k) {
        const TurnView &tv = turns[start_idx + k];
        Tch7Meta m{};
        m.seq_id = tv.seq_id;
        m.ts = tv.ts;
        m.source = tv.source;
        m.flags = tv.flags;
        m.layout = tv.layout;
        auto sp0 = append_str(tv.push_id, 40u);    m.push_id_off = sp0.off; m.push_id_len = sp0.len;
        auto sp1 = append_str(tv.title, 96u);      m.title_off   = sp1.off; m.title_len   = sp1.len;
        auto sp2 = append_str(tv.image_path, 64u); m.img_off     = sp2.off; m.img_len     = sp2.len;
        auto sp3 = append_str(tv.user_text, 192u); m.user_off    = sp3.off; m.user_len    = sp3.len;
        auto sp4 = append_str(tv.reply_text, 6144u); m.reply_off = sp4.off; m.reply_len   = sp4.len;
        std::memcpy(meta_ptr + k * sizeof(Tch7Meta), &m, sizeof(m));
    }

    Tch7Header hdr{};
    hdr.magic = kMagic;
    hdr.version = kVersion;
    hdr.count = static_cast<uint16_t>(kept);
    hdr.generation = generation;
    hdr.next_seq = next_seq;
    hdr.pool_bytes = pool_off;
    hdr.crc32 = compute_slot_crc32(hdr, meta_ptr, meta_bytes + pool_off);
    std::memcpy(slot_buf, &hdr, sizeof(hdr));
    if (out_kept) *out_kept = kept;
    return sizeof(Tch7Header) + meta_bytes + pool_off;
}

inline bool validate_slot(const uint8_t *slot_buf, size_t slot_cap, Tch7Header *out_hdr = nullptr) {
    if (!slot_buf || slot_cap < sizeof(Tch7Header)) return false;
    Tch7Header hdr{};
    std::memcpy(&hdr, slot_buf, sizeof(hdr));
    if (hdr.magic != kMagic || hdr.version != kVersion || hdr.count > kMaxTurns) return false;
    const size_t body_len = static_cast<size_t>(hdr.count) * sizeof(Tch7Meta) + static_cast<size_t>(hdr.pool_bytes);
    if (sizeof(Tch7Header) + body_len > slot_cap) return false;
    const uint32_t calc = compute_slot_crc32(hdr, slot_buf + sizeof(Tch7Header), body_len);
    if (calc != hdr.crc32) return false;

    const uint8_t *meta_ptr = slot_buf + sizeof(Tch7Header);
    for (uint16_t i = 0; i < hdr.count; ++i) {
        Tch7Meta m{};
        std::memcpy(&m, meta_ptr + i * sizeof(Tch7Meta), sizeof(m));
        auto check_rng = [&](uint16_t off, uint16_t len) -> bool {
            return (static_cast<uint32_t>(off) + static_cast<uint32_t>(len)) <= hdr.pool_bytes;
        };
        if (!check_rng(m.push_id_off, m.push_id_len) ||
            !check_rng(m.title_off, m.title_len) ||
            !check_rng(m.img_off, m.img_len) ||
            !check_rng(m.user_off, m.user_len) ||
            !check_rng(m.reply_off, m.reply_len)) {
            return false;
        }
    }
    if (out_hdr) *out_hdr = hdr;
    return true;
}

template <typename Callback>
inline bool decode_slot(const uint8_t *slot_buf, size_t slot_cap, Callback &&on_turn) {
    Tch7Header hdr{};
    if (!validate_slot(slot_buf, slot_cap, &hdr)) return false;
    const uint8_t *meta_ptr = slot_buf + sizeof(Tch7Header);
    const char *pool_ptr = reinterpret_cast<const char *>(meta_ptr + static_cast<size_t>(hdr.count) * sizeof(Tch7Meta));
    for (uint16_t i = 0; i < hdr.count; ++i) {
        Tch7Meta m{};
        std::memcpy(&m, meta_ptr + i * sizeof(Tch7Meta), sizeof(m));
        on_turn(m, pool_ptr);
    }
    return true;
}

}  // namespace muse_tch7
