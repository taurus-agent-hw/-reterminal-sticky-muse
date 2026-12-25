/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * Licensed under the Apache License, Version 2.0
 */

#include <FreeInkUIRasterFont.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "muse_eink_priv.h"
#include "taurus/sticky_flash_assets.h"
#if CONFIG_MUSE_CJK_FONT
#include "lvgl_font/lvgl.h"
extern "C" const lv_font_t muse_font_cjk_16;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
#include "fonts/muse_font_cjk_hd_22.h"
#endif
#if CONFIG_MUSE_CJK_HD_16
#include "fonts/muse_font_cjk_hd_16.h"
#endif
#endif

#if !CONFIG_MUSE_EXTERNAL_STORAGE_ASSETS
extern const uint8_t montserrat_ttf_start[] asm("_binary_montserrat_ttf_start");
extern const uint8_t montserrat_ttf_end[] asm("_binary_montserrat_ttf_end");
extern const uint8_t symbols_ttf_start[] asm("_binary_symbols_ttf_start");
extern const uint8_t symbols_ttf_end[] asm("_binary_symbols_ttf_end");
extern const uint8_t unscii_ttf_start[] asm("_binary_unscii_ttf_start");
extern const uint8_t unscii_ttf_end[] asm("_binary_unscii_ttf_end");
#endif

namespace muse_eink {

using freeink::font::Arena;
using freeink::font::FontChain;
using freeink::font::GlyphBitmap;
using freeink::font::RasterFont;
using freeink::font::TtfFont;

static const char *TAG = "muse_eink";

#define ARENA_BYTES (128 * 1024)
#define INK_THRESHOLD 64

#if CONFIG_MUSE_CJK_FONT
class CjkFont final : public RasterFont {
 public:
    bool hasGlyph(uint32_t cp) const override { return id(cp) != 0; }
    int16_t advance(uint32_t cp, uint16_t, uint8_t) override
    {
        int g = id(cp);
        return g ? (int16_t)((dsc()->glyph_dsc[g].adv_w + 8) / 16) : 0;
    }
    int16_t lineHeight(uint16_t) override { return (int16_t)muse_font_cjk_16.line_height; }
    int16_t ascent(uint16_t) override { return (int16_t)(muse_font_cjk_16.line_height - muse_font_cjk_16.base_line); }
    const GlyphBitmap *rasterize(uint32_t cp, uint16_t) override
    {
        int g = id(cp);
        if (!g) return nullptr;
        const lv_font_fmt_txt_glyph_dsc_t &d = dsc()->glyph_dsc[g];
        int n = d.box_w * d.box_h;
        if (n > (int)sizeof(px_)) return nullptr;
        const uint8_t *bits = dsc()->glyph_bitmap + d.bitmap_index;
        for (int i = 0; i < n; i++) px_[i] = (bits[i >> 3] >> (7 - (i & 7))) & 1 ? 255 : 0;
        out_ = GlyphBitmap{px_, d.box_w, d.box_h, d.ofs_x, (int16_t)-(d.ofs_y + d.box_h),
                           (int16_t)((d.adv_w + 8) / 16)};
        return &out_;
    }

 private:
    static const lv_font_fmt_txt_dsc_t *dsc() { return (const lv_font_fmt_txt_dsc_t *)muse_font_cjk_16.dsc; }
    static int id(uint32_t cp)
    {
        const lv_font_fmt_txt_dsc_t *d = dsc();
        int lo = 0, hi = (int)d->cmap_num - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            const lv_font_fmt_txt_cmap_t &c = d->cmaps[mid];
            if (cp < c.range_start) hi = mid - 1;
            else if (cp >= c.range_start + c.range_length) lo = mid + 1;
            else return c.glyph_id_start + (int)(cp - c.range_start);
        }
        return 0;
    }
    uint8_t px_[16 * 17];
    GlyphBitmap out_{};
};
static CjkFont s_cjk;

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
/* Primary 22px Noto Sans CJK TC font (3,550 common Traditional Chinese glyphs).
 * Used for FONT_M20 and FONT_M28 reading text; rare glyphs fall back to s_cjk (Unifont 16x16). */
class CjkHdFont final : public RasterFont {
 public:
    bool hasGlyph(uint32_t cp) const override { return find(cp) >= 0; }
    int16_t advance(uint32_t cp, uint16_t, uint8_t) override
    {
        int idx = find(cp);
        return idx >= 0 ? (int16_t)muse_font_cjk_hd_22_dsc[idx].adv_w : 0;
    }
    int16_t lineHeight(uint16_t) override { return (int16_t)muse_font_cjk_hd_22_line_height; }
    int16_t ascent(uint16_t) override { return (int16_t)muse_font_cjk_hd_22_ascent; }
    const GlyphBitmap *rasterize(uint32_t cp, uint16_t) override
    {
        int idx = find(cp);
        if (idx < 0) return nullptr;
        const muse_cjk_hd_glyph_t &d = muse_font_cjk_hd_22_dsc[idx];
        int n = (int)d.box_w * (int)d.box_h;
        if (n > (int)sizeof(px_)) return nullptr;
        const uint8_t *bits = muse_font_cjk_hd_22_bitmap + d.bitmap_index;
        for (int i = 0; i < n; i++) {
            px_[i] = (bits[i >> 3] >> (7 - (i & 7))) & 1 ? 255 : 0;
        }
        out_ = GlyphBitmap{px_, d.box_w, d.box_h, d.ofs_x, d.ofs_y, (int16_t)d.adv_w};
        return &out_;
    }

 private:
    static int find(uint32_t cp)
    {
        if (cp > 0xFFFFu) return -1;
        int lo = 0, hi = (int)muse_font_cjk_hd_22_count - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            uint16_t m = muse_font_cjk_hd_22_cps[mid];
            if (cp < m) hi = mid - 1;
            else if (cp > m) lo = mid + 1;
            else return mid;
        }
        return -1;
    }
    uint8_t px_[32 * 32];
    GlyphBitmap out_{};
};
static CjkHdFont s_cjk_hd;
#endif
#if CONFIG_MUSE_CJK_HD_16
class CjkHd16Font final : public RasterFont {
 public:
    bool hasGlyph(uint32_t cp) const override { return find(cp) >= 0; }
    int16_t advance(uint32_t cp, uint16_t, uint8_t) override
    {
        int idx = find(cp);
        return idx >= 0 ? (int16_t)muse_font_cjk_hd_16_dsc[idx].adv_w : 0;
    }
    int16_t lineHeight(uint16_t) override { return (int16_t)muse_font_cjk_hd_16_line_height; }
    int16_t ascent(uint16_t) override { return (int16_t)muse_font_cjk_hd_16_ascent; }
    const GlyphBitmap *rasterize(uint32_t cp, uint16_t) override
    {
        int idx = find(cp);
        if (idx < 0) return nullptr;
        const muse_cjk_hd_glyph_t &d = muse_font_cjk_hd_16_dsc[idx];
        int n = (int)d.box_w * (int)d.box_h;
        if (n > (int)sizeof(px_)) return nullptr;
        const uint8_t *bits = muse_font_cjk_hd_16_bitmap + d.bitmap_index;
        for (int i = 0; i < n; i++) {
            px_[i] = (bits[i >> 3] >> (7 - (i & 7))) & 1 ? 255 : 0;
        }
        out_ = GlyphBitmap{px_, d.box_w, d.box_h, d.ofs_x, d.ofs_y, (int16_t)d.adv_w};
        return &out_;
    }

 private:
    static int find(uint32_t cp)
    {
        if (cp > 0xFFFFu) return -1;
        int lo = 0, hi = (int)muse_font_cjk_hd_16_count - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            uint16_t m = muse_font_cjk_hd_16_cps[mid];
            if (cp < m) hi = mid - 1;
            else if (cp > m) lo = mid + 1;
            else return mid;
        }
        return -1;
    }
    uint8_t px_[24 * 24];
    GlyphBitmap out_{};
};
static CjkHd16Font s_cjk_hd_16;
#endif
#endif

static TtfFont s_montserrat, s_symbols, s_unscii;
static Arena s_arenas[3];
static FontChain s_text, s_text_lg, s_mono;
static freeink::ui::RasterGlyphSource s_text_src(s_text, INK_THRESHOLD),
    s_text_lg_src(s_text_lg, INK_THRESHOLD), s_mono_src(s_mono, INK_THRESHOLD);

static bool load(TtfFont &font, Arena &arena, const uint8_t *start, const uint8_t *end, const char *name)
{
    if (!start || !end || end <= start) {
        ESP_LOGE(TAG, "font %s: empty or invalid range", name ? name : "?");
        return false;
    }
    void *mem = heap_caps_malloc(ARENA_BYTES, MALLOC_CAP_SPIRAM);
    if (!mem) {
        ESP_LOGE(TAG, "font %s: no memory", name);
        return false;
    }
    arena.init(mem, ARENA_BYTES);
    font.setEmSizing(true);
    if (!font.init(start, (uint32_t)(end - start), arena)) {
        ESP_LOGE(TAG, "font %s: not a font", name);
        heap_caps_free(mem);
        return false;
    }
    return true;
}

static uint8_t *s_ttf_psram[3] = {};

static bool load_from_storage_or_embed(TtfFont &font, Arena &arena, int slot,
                                       const char *storage_path,
                                       const uint8_t *emb_start, const uint8_t *emb_end,
                                       const char *name)
{
    uint8_t *buf = nullptr;
    size_t len = 0;
    if (!sticky_flash_assets::loadFileToPsram(storage_path, &buf, &len, 1024u * 1024u)) {
        if (emb_start && emb_end && emb_end > emb_start) {
            const size_t emb_len = static_cast<size_t>(emb_end - emb_start);
            if (sticky_flash_assets::writeFileAtomic(storage_path, emb_start, emb_len)) {
                ESP_LOGI(TAG, "Mirrored %s (%u B) to %s", name, (unsigned)emb_len, storage_path);
            }
            if (sticky_flash_assets::loadFileToPsram(storage_path, &buf, &len, 1024u * 1024u)) {
                if (!load(font, arena, buf, buf + len, name)) {
                    heap_caps_free(buf);
                    return false;
                }
                s_ttf_psram[slot] = buf;
                return true;
            }
            return load(font, arena, emb_start, emb_end, name);
        }
        ESP_LOGE(TAG, "Missing external font %s", storage_path);
        return false;
    }
    if (!load(font, arena, buf, buf + len, name)) {
        heap_caps_free(buf);
        return false;
    }
    s_ttf_psram[slot] = buf;
    return true;
}

bool fonts_init(freeink::ui::DisplayTarget &target)
{
#if CONFIG_MUSE_EXTERNAL_STORAGE_ASSETS
    const uint8_t *m_s = nullptr, *m_e = nullptr;
    const uint8_t *s_s = nullptr, *s_e = nullptr;
    const uint8_t *u_s = nullptr, *u_e = nullptr;
#else
    const uint8_t *m_s = montserrat_ttf_start, *m_e = montserrat_ttf_end;
    const uint8_t *s_s = symbols_ttf_start, *s_e = symbols_ttf_end;
    const uint8_t *u_s = unscii_ttf_start, *u_e = unscii_ttf_end;
#endif
    bool ok = load_from_storage_or_embed(s_montserrat, s_arenas[0], 0, "/storage/fonts/montserrat.ttf", m_s, m_e, "montserrat") &
              load_from_storage_or_embed(s_symbols, s_arenas[1], 1, "/storage/fonts/symbols.ttf", s_s, s_e, "symbols") &
              load_from_storage_or_embed(s_unscii, s_arenas[2], 2, "/storage/fonts/unscii.ttf", u_s, u_e, "unscii");
    if (!ok) return false;
    s_text.add(&s_montserrat);
    s_text.add(&s_symbols);
    s_text_lg.add(&s_montserrat);
    s_text_lg.add(&s_symbols);
    s_mono.add(&s_unscii);
#if CONFIG_MUSE_CJK_FONT
#if CONFIG_MUSE_CJK_HD_16
    s_text.add(&s_cjk_hd_16);   /* Optional 16px Noto Sans CJK TC primary UI font */
#endif
    s_text.add(&s_cjk);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    s_text_lg.add(&s_cjk_hd);   /* 22px Noto Sans CJK TC primary reading font */
#endif
    s_text_lg.add(&s_cjk);      /* Automatic Unifont 16x16 fallback for rare CJK */
    s_mono.add(&s_cjk);
#endif

    struct Slot {
        FontId id;
        freeink::ui::RasterGlyphSource &src;
        FontChain &chain;
        uint16_t px;
    };
    const Slot slots[] = {
        {FONT_UNSCII8, s_mono_src, s_mono, 8},       {FONT_UNSCII16, s_mono_src, s_mono, 16},
        /* Render FONT_M14 at native 16 px so Unifont 16x16 CJK glyphs never crush to 14 px. */
        {FONT_M14, s_text_src, s_text, 16},          {FONT_M16, s_text_src, s_text, 16},
        {FONT_M20, s_text_lg_src, s_text_lg, 23},    {FONT_M28, s_text_lg_src, s_text_lg, 28},
        {FONT_M36, s_text_lg_src, s_text_lg, 36},    {FONT_M44, s_text_lg_src, s_text_lg, 44},
        {FONT_M84, s_text_src, s_text, 84},
    };
    for (const Slot &s : slots) {
        target.setFont(s.id, s.src, s.px, s.chain.lineHeight(s.px), s.chain.ascent(s.px));
    }
    return true;
}

}  // namespace muse_eink
