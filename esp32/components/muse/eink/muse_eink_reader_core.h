#pragma once
// Track A - Muse Sticky Native E-Book Reader Core (TB04)
// Standalone pure C++17 zero-heap header for on-device reading without rebooting to ota_1.
// Features:
//   - UTF-8 safe boundary navigation & CJK/ASCII display-column line wrapping
//   - Deterministic forward/backward pagination for bounded-window SD/Flash readers
//   - Portrait (480x800) & Landscape (800x480) layout metrics with >=56px touch zones
//   - NVS-friendly fixed-size bookmark/progress state (permille 0..1000)
//   - E-paper partial-refresh cadence controller (anti-ghosting GC16 interval)

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace muse_eink::reader {

enum class FontPreset : uint8_t {
    Small = 0,
    Medium = 1,
    Large = 2,
};

struct LayoutMetrics {
    int16_t screen_w;
    int16_t screen_h;
    int16_t pad_x;
    int16_t top_bar_h;
    int16_t bottom_bar_h;
    int16_t line_height_px;
    int16_t cols_per_line;   // Display columns (ASCII=1, CJK/wide=2)
    int16_t lines_per_page;
    int16_t touch_prev_w;    // Left zone width for Prev Page
    int16_t touch_menu_w;    // Center zone width for Menu/Bookmark
    int16_t touch_next_w;    // Right zone width for Next Page
};

inline constexpr LayoutMetrics compute_layout(bool landscape, FontPreset preset) {
    const int16_t w = landscape ? 800 : 480;
    const int16_t h = landscape ? 480 : 800;
    const int16_t pad_x = landscape ? 32 : 20;
    const int16_t top_bar_h = 44;
    const int16_t bottom_bar_h = 60; // >=56px touch bar height

    int16_t half_w_px = 10;
    int16_t line_h = 28;
    switch (preset) {
        case FontPreset::Small:
            half_w_px = 9;
            line_h = 26;
            break;
        case FontPreset::Medium:
            half_w_px = 11;
            line_h = 32;
            break;
        case FontPreset::Large:
            half_w_px = 14;
            line_h = 40;
            break;
    }

    const int16_t usable_w = static_cast<int16_t>(w - pad_x * 2);
    const int16_t usable_h = static_cast<int16_t>(h - top_bar_h - bottom_bar_h - 16);
    int16_t cols = static_cast<int16_t>(usable_w / half_w_px);
    if (cols < 12) cols = 12;
    int16_t lines = static_cast<int16_t>(usable_h / line_h);
    if (lines < 4) lines = 4;

    const int16_t prev_w = static_cast<int16_t>(w * 35 / 100);
    const int16_t menu_w = static_cast<int16_t>(w * 30 / 100);
    const int16_t next_w = static_cast<int16_t>(w - prev_w - menu_w);

    return LayoutMetrics{
        w, h, pad_x, top_bar_h, bottom_bar_h, line_h, cols, lines,
        prev_w, menu_w, next_w
    };
}

enum class TouchZone : uint8_t {
    None = 0,
    PrevPage = 1,
    Menu = 2,
    NextPage = 3,
};

inline constexpr TouchZone hit_test_nav(const LayoutMetrics &m, int16_t x, int16_t y) {
    if (x < 0 || x >= m.screen_w || y < 0 || y >= m.screen_h) return TouchZone::None;
    // Bottom bar is always explicit navigation.
    if (y >= m.screen_h - m.bottom_bar_h) {
        if (x < m.touch_prev_w) return TouchZone::PrevPage;
        if (x < m.touch_prev_w + m.touch_menu_w) return TouchZone::Menu;
        return TouchZone::NextPage;
    }
    // Reading body tap zones (left 30% prev, center 40% menu, right 30% next).
    if (y >= m.top_bar_h) {
        const int16_t left_edge = static_cast<int16_t>(m.screen_w * 30 / 100);
        const int16_t right_edge = static_cast<int16_t>(m.screen_w * 70 / 100);
        if (x < left_edge) return TouchZone::PrevPage;
        if (x >= right_edge) return TouchZone::NextPage;
        return TouchZone::Menu;
    }
    return TouchZone::None;
}

// --- UTF-8 safe decoding & display width ---

inline constexpr bool utf8_is_cont(uint8_t b) {
    return (b & 0xC0u) == 0x80u;
}

inline constexpr size_t utf8_char_len(uint8_t lead) {
    if (lead < 0x80u) return 1;
    if ((lead & 0xE0u) == 0xC0u) return 2;
    if ((lead & 0xF0u) == 0xE0u) return 3;
    if ((lead & 0xF8u) == 0xF0u) return 4;
    return 1; // Invalid lead byte: advance safely by 1 byte
}

inline size_t utf8_clamp_boundary(const char *buf, size_t len, size_t pos) {
    if (!buf || len == 0) return 0;
    if (pos >= len) return len;
    while (pos > 0 && utf8_is_cont(static_cast<uint8_t>(buf[pos]))) {
        --pos;
    }
    return pos;
}

inline uint32_t utf8_decode_one(const char *buf, size_t len, size_t pos, size_t *out_bytes) {
    if (!buf || pos >= len) {
        if (out_bytes) *out_bytes = 0;
        return 0;
    }
    const uint8_t b0 = static_cast<uint8_t>(buf[pos]);
    const size_t expected = utf8_char_len(b0);
    if (pos + expected > len) {
        if (out_bytes) *out_bytes = 1;
        return 0xFFFDu;
    }
    if (expected == 1) {
        if (out_bytes) *out_bytes = 1;
        return b0;
    }
    if (expected == 2 && b0 < 0xC2u) {
        if (out_bytes) *out_bytes = 1;
        return 0xFFFDu;
    }
    uint32_t cp = b0 & (expected == 2 ? 0x1Fu : (expected == 3 ? 0x0Fu : 0x07u));
    for (size_t i = 1; i < expected; ++i) {
        const uint8_t bi = static_cast<uint8_t>(buf[pos + i]);
        if (!utf8_is_cont(bi)) {
            if (out_bytes) *out_bytes = 1;
            return 0xFFFDu;
        }
        cp = (cp << 6) | (bi & 0x3Fu);
    }
    if ((expected == 3 && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))) ||
        (expected == 4 && (cp < 0x10000u || cp > 0x10FFFFu))) {
        if (out_bytes) *out_bytes = 1;
        return 0xFFFDu;
    }
    if (out_bytes) *out_bytes = expected;
    return cp;
}

inline constexpr uint8_t codepoint_display_cols(uint32_t cp) {
    if (cp < 0x80u) return 1;
    // Common CJK Unified Ideographs, punctuation, fullwidth forms, Kana, Hangul
    if ((cp >= 0x1100u && cp <= 0x115Fu) ||
        (cp >= 0x2E80u && cp <= 0xA4CFu) ||
        (cp >= 0xAC00u && cp <= 0xD7A3u) ||
        (cp >= 0xF900u && cp <= 0xFAFFu) ||
        (cp >= 0xFE10u && cp <= 0xFE6Fu) ||
        (cp >= 0xFF00u && cp <= 0xFF60u) ||
        (cp >= 0xFFE0u && cp <= 0xFFE6u) ||
        (cp >= 0x20000u && cp <= 0x2FFFDu)) {
        return 2;
    }
    return 1;
}

// --- Zero-heap page line slicer ---

struct LineSpan {
    size_t offset;
    size_t length; // Byte length excluding trailing CR/LF
};

struct PageLayout {
    size_t start_offset;
    size_t next_offset;
    size_t line_count;
};

inline PageLayout layout_page(const char *buf,
                              size_t buf_len,
                              size_t start_offset,
                              const LayoutMetrics &metrics,
                              LineSpan *out_lines,
                              size_t max_out_lines) {
    PageLayout result{0, 0, 0};
    if (!buf || buf_len == 0 || start_offset >= buf_len || metrics.lines_per_page <= 0) {
        result.start_offset = buf_len;
        result.next_offset = buf_len;
        return result;
    }

    size_t pos = utf8_clamp_boundary(buf, buf_len, start_offset);
    result.start_offset = pos;
    const size_t limit_lines = static_cast<size_t>(metrics.lines_per_page);
    const int16_t max_cols = metrics.cols_per_line > 0 ? metrics.cols_per_line : 12;

    size_t lines = 0;
    while (pos < buf_len && lines < limit_lines) {
        const size_t line_start = pos;
        int16_t cols = 0;
        size_t last_space_pos = 0;
        bool has_space = false;

        while (pos < buf_len) {
            const char c = buf[pos];
            if (c == '\r') {
                const size_t line_len = pos - line_start;
                if (out_lines && lines < max_out_lines) {
                    out_lines[lines] = LineSpan{line_start, line_len};
                }
                ++pos;
                if (pos < buf_len && buf[pos] == '\n') ++pos;
                goto line_done;
            }
            if (c == '\n') {
                const size_t line_len = pos - line_start;
                if (out_lines && lines < max_out_lines) {
                    out_lines[lines] = LineSpan{line_start, line_len};
                }
                ++pos;
                goto line_done;
            }

            size_t ch_bytes = 0;
            const uint32_t cp = utf8_decode_one(buf, buf_len, pos, &ch_bytes);
            if (ch_bytes == 0) break;
            const int16_t ch_cols = static_cast<int16_t>(codepoint_display_cols(cp));

            if (cols > 0 && cols + ch_cols > max_cols) {
                // Soft-wrap at last ASCII space if present and not overly short.
                size_t wrap_end = pos;
                size_t next_pos = pos;
                if (has_space && last_space_pos > line_start &&
                    (last_space_pos - line_start) >= (pos - line_start) / 2) {
                    wrap_end = last_space_pos;
                    next_pos = last_space_pos + 1;
                }
                if (out_lines && lines < max_out_lines) {
                    out_lines[lines] = LineSpan{line_start, wrap_end - line_start};
                }
                pos = next_pos;
                goto line_done;
            }

            if (cp == ' ') {
                last_space_pos = pos;
                has_space = true;
            }
            cols = static_cast<int16_t>(cols + ch_cols);
            pos += ch_bytes;
        }

        // Reached end of buffer mid-line
        if (out_lines && lines < max_out_lines) {
            out_lines[lines] = LineSpan{line_start, pos - line_start};
        }

    line_done:
        ++lines;
    }

    result.next_offset = pos;
    result.line_count = lines;
    return result;
}

// Compute the starting offset of the previous page using a bounded backward scan.
inline size_t find_prev_page_offset(const char *buf,
                                    size_t buf_len,
                                    size_t current_offset,
                                    const LayoutMetrics &metrics,
                                    size_t max_window_bytes = 4096) {
    if (!buf || buf_len == 0 || current_offset == 0) return 0;
    const size_t clamped_cur = utf8_clamp_boundary(buf, buf_len, current_offset);
    if (clamped_cur == 0) return 0;

    size_t win_start = (clamped_cur > max_window_bytes) ? (clamped_cur - max_window_bytes) : 0;
    if (win_start > 0) {
        win_start = utf8_clamp_boundary(buf, buf_len, win_start);
        // Align to a newline only within the first 25% of the lookback window
        // so a late newline near current_offset cannot collapse the previous page to a few bytes.
        const size_t snap_limit = win_start + (clamped_cur - win_start) / 4;
        for (size_t i = win_start; i < snap_limit; ++i) {
            if (buf[i] == '\n' && i + 1 < clamped_cur) {
                win_start = i + 1;
                break;
            }
        }
    }

    size_t best_start = win_start;
    size_t cursor = win_start;
    while (cursor < clamped_cur) {
        const PageLayout pl = layout_page(buf, buf_len, cursor, metrics, nullptr, 0);
        if (pl.next_offset <= cursor) break;
        if (pl.next_offset >= clamped_cur) {
            best_start = cursor;
            break;
        }
        best_start = cursor;
        cursor = pl.next_offset;
    }
    return best_start;
}

// --- Bookmark & progress (NVS-ready fixed-size POD) ---

struct ReaderBookmark {
    uint32_t book_hash;    // FNV-1a 32-bit hash of book filename/path
    uint32_t byte_offset;  // Current reading byte offset (UTF-8 boundary)
    uint8_t font_preset;   // FontPreset enum value
    uint8_t reserved[3];
};

inline uint32_t fnv1a_32(const char *str) {
    uint32_t h = 2166136261u;
    if (!str) return h;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(str); *p != '\0'; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

inline constexpr uint16_t progress_permille(size_t byte_offset, size_t total_bytes) {
    if (total_bytes == 0) return 0;
    if (byte_offset >= total_bytes) return 1000;
    return static_cast<uint16_t>((static_cast<uint64_t>(byte_offset) * 1000u) / total_bytes);
}

inline void sanitize_bookmark(ReaderBookmark &bm, size_t total_bytes) {
    if (bm.font_preset > static_cast<uint8_t>(FontPreset::Large)) {
        bm.font_preset = static_cast<uint8_t>(FontPreset::Medium);
    }
    if (bm.byte_offset > total_bytes) {
        bm.byte_offset = static_cast<uint32_t>(total_bytes);
    }
    bm.reserved[0] = bm.reserved[1] = bm.reserved[2] = 0;
}

// --- E-paper partial vs. full GC16 refresh cadence ---

struct RefreshPolicy {
    uint8_t partial_count = 0;
    uint8_t full_every = 8; // Full refresh every 8 page turns to clear ghosting

    bool on_page_turn() {
        const uint8_t interval = full_every > 0 ? full_every : 8;
        ++partial_count;
        if (partial_count >= interval) {
            partial_count = 0;
            return true; // Perform full GC16 refresh
        }
        return false; // Perform fast partial refresh
    }

    void reset_after_full() {
        partial_count = 0;
    }
};

} // namespace muse_eink::reader
