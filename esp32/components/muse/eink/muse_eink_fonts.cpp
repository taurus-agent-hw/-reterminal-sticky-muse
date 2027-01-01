/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * Licensed under the Apache License, Version 2.0
 */

#include <FtFont.h>
#include <FreeInkUIRasterFont.h>
#include <algorithm>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "muse_eink_priv.h"
#include "taurus/sticky_flash_assets.h"
#if CONFIG_MUSE_CJK_FONT
#include "lvgl_font/lvgl.h"
extern "C" const lv_font_t muse_font_cjk_16;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY && !CONFIG_MUSE_UI_FREEINK
#include "fonts/muse_font_cjk_hd_22.h"
#if CONFIG_MUSE_CJK_HD_16
#include "fonts/muse_font_cjk_hd_16.h"
#endif
#endif
#endif

#if !CONFIG_MUSE_EXTERNAL_STORAGE_ASSETS
extern const uint8_t montserrat_ttf_start[] asm("_binary_montserrat_ttf_start");
extern const uint8_t montserrat_ttf_end[] asm("_binary_montserrat_ttf_end");
extern const uint8_t symbols_ttf_start[] asm("_binary_symbols_ttf_start");
extern const uint8_t symbols_ttf_end[] asm("_binary_symbols_ttf_end");
extern const uint8_t unscii_ttf_start[] asm("_binary_unscii_ttf_start");
extern const uint8_t unscii_ttf_end[] asm("_binary_unscii_ttf_end");
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY && CONFIG_MUSE_CJK_FONT
extern const uint8_t sticky_cjk_otf_start[] asm("_binary_sticky_cjk_otf_start");
extern const uint8_t sticky_cjk_otf_end[] asm("_binary_sticky_cjk_otf_end");
#endif
#endif

namespace muse_eink {

using freeink::font::Arena;
using freeink::font::FontChain;
using freeink::font::FtFont;
using freeink::font::GlyphBitmap;
using freeink::font::RasterFont;
using freeink::font::TtfFont;

static const char *TAG = "muse_eink";

#define ARENA_BYTES (128 * 1024)
#define INK_THRESHOLD 64

class CachedFtFont final : public RasterFont {
 public:
    static constexpr int kGlyphSlots = 1024;
    static constexpr int kAdvSlots = 512;
    static constexpr size_t kMaxCachedGlyphBytes = 10240;
    static constexpr int kStreamPages = 8;
    static constexpr size_t kPageBytes = 4096;

    ~CachedFtFont() override { deinit(); }

    bool ready() const { return ready_; }

    void deinit()
    {
        Lock lk(*this);
        ft_.deinit();
        ready_ = false;
        if (fp_) {
            fclose(fp_);
            fp_ = nullptr;
        }
        file_size_ = 0;
        if (blk_buf_) {
            heap_caps_free(blk_buf_);
            blk_buf_ = nullptr;
        }
        for (int i = 0; i < kStreamPages; ++i) blk_tags_[i] = 0xFFFFFFFFu;
        if (slots_) {
            for (int i = 0; i < kGlyphSlots; ++i) {
                if (slots_[i].buf) heap_caps_free(slots_[i].buf);
            }
            heap_caps_free(slots_);
            slots_ = nullptr;
        }
        if (adv_slots_) {
            heap_caps_free(adv_slots_);
            adv_slots_ = nullptr;
        }
    }

    bool initMemory(const uint8_t *data, size_t len)
    {
        Lock lk(*this);
        deinit();
        if (!data || !len) return false;
        if (!allocCaches()) return false;
        if (!ft_.init(data, (uint32_t)len, 20, 400, false)) {
            deinit();
            return false;
        }
        FtFont::RenderOptions opt{};
        opt.hinting = FtFont::HintingMode::Default;
        ft_.setRenderOptions(opt);
        ft_.setGsubByteBudget(256u * 1024u);
        ft_.setGposByteBudget(256u * 1024u);
        ready_ = true;
        return true;
    }

    bool initStreamFile(const char *path)
    {
        Lock lk(*this);
        deinit();
        if (!path || !path[0]) return false;
        FILE *fp = fopen(path, "rb");
        if (!fp) return false;
        struct stat st{};
        if (fstat(fileno(fp), &st) != 0 || st.st_size <= 0) {
            fclose(fp);
            return false;
        }
        if (!allocCaches()) {
            fclose(fp);
            return false;
        }
        blk_buf_ = (uint8_t *)heap_caps_malloc(kStreamPages * kPageBytes, MALLOC_CAP_SPIRAM);
        if (!blk_buf_) blk_buf_ = (uint8_t *)malloc(kStreamPages * kPageBytes);
        if (!blk_buf_) {
            fclose(fp);
            deinit();
            return false;
        }
        for (int i = 0; i < kStreamPages; ++i) blk_tags_[i] = 0xFFFFFFFFu;
        fp_ = fp;
        file_size_ = (unsigned long)st.st_size;
        if (!ft_.initStream(&streamReadFn, this, file_size_, 20, 400, false)) {
            deinit();
            return false;
        }
        FtFont::RenderOptions opt{};
        opt.hinting = FtFont::HintingMode::Default;
        ft_.setRenderOptions(opt);
        ft_.setGsubByteBudget(256u * 1024u);
        ft_.setGposByteBudget(256u * 1024u);
        ready_ = true;
        return true;
    }

    bool hasGlyph(uint32_t cp) const override
    {
        Lock lk(*this);
        return ready_ && ft_.hasGlyph(cp);
    }

    int16_t lineHeight(uint16_t sizePx) override { return (int16_t)((sizePx * 122 + 50) / 100); }
    int16_t ascent(uint16_t sizePx) override { return (int16_t)((sizePx * 96 + 50) / 100); }

    int16_t advance(uint32_t cp, uint16_t sizePx, uint8_t styleFlags) override
    {
        Lock lk(*this);
        if (!ready_) return 0;
        if (slots_) {
            const uint32_t idx = glyphHash(cp, sizePx);
            const GlyphEntry &e = slots_[idx];
            if (e.valid && e.cp == cp && e.size == sizePx) return e.missing ? 0 : e.advance;
        }
        if (adv_slots_) {
            const uint32_t idx = advHash(cp, sizePx);
            AdvEntry &ae = adv_slots_[idx];
            if (ae.valid && ae.cp == cp && ae.size == sizePx) return ae.adv;
            const int16_t a = ft_.advance(cp, sizePx, styleFlags);
            ae = AdvEntry{cp, sizePx, a, true};
            return a;
        }
        return ft_.advance(cp, sizePx, styleFlags);
    }

    const GlyphBitmap *rasterize(uint32_t cp, uint16_t sizePx) override
    {
        Lock lk(*this);
        if (!ready_) return nullptr;
        if (slots_) {
            const uint32_t idx = glyphHash(cp, sizePx);
            GlyphEntry &e = slots_[idx];
            if (e.valid && e.cp == cp && e.size == sizePx) {
                if (e.missing) return nullptr;
                out_ = GlyphBitmap{e.buf, e.w, e.h, e.xoff, e.yoff, e.advance};
                return &out_;
            }
            const GlyphBitmap *g = ft_.rasterize(cp, sizePx);
            if (!g) {
                e.valid = true;
                e.missing = true;
                e.cp = cp;
                e.size = sizePx;
                e.advance = 0;
                return nullptr;
            }
            const size_t bytes = (size_t)g->width * (size_t)g->height;
            if (bytes <= kMaxCachedGlyphBytes) {
                if (bytes > 0 && bytes > e.cap) {
                    uint8_t *nb = (uint8_t *)heap_caps_realloc(e.buf, bytes, MALLOC_CAP_SPIRAM);
                    if (!nb) nb = (uint8_t *)realloc(e.buf, bytes);
                    if (nb) {
                        e.buf = nb;
                        e.cap = (uint16_t)bytes;
                    }
                }
                if (bytes == 0 || (g->pixels && e.buf && e.cap >= bytes)) {
                    if (bytes > 0) memcpy(e.buf, g->pixels, bytes);
                    e.cp = cp;
                    e.size = sizePx;
                    e.w = g->width;
                    e.h = g->height;
                    e.xoff = g->xoff;
                    e.yoff = g->yoff;
                    e.advance = g->advance;
                    e.valid = true;
                    e.missing = false;
                    out_ = GlyphBitmap{e.buf, e.w, e.h, e.xoff, e.yoff, e.advance};
                    return &out_;
                }
            }
            return g;
        }
        return ft_.rasterize(cp, sizePx);
    }

 private:
    struct GlyphEntry {
        uint32_t cp;
        uint16_t size;
        uint16_t w, h, cap;
        int16_t xoff, yoff, advance;
        bool valid;
        bool missing;
        uint8_t *buf;
    };
    struct AdvEntry {
        uint32_t cp;
        uint16_t size;
        int16_t adv;
        bool valid;
    };

    static uint32_t glyphHash(uint32_t cp, uint16_t sz) { return ((cp * 2654435761u) ^ (sz * 40503u)) & (kGlyphSlots - 1); }
    static uint32_t advHash(uint32_t cp, uint16_t sz) { return ((cp * 2246822519u) ^ (sz * 2654435761u)) & (kAdvSlots - 1); }

    bool allocCaches()
    {
        if (!slots_) {
            slots_ = (GlyphEntry *)heap_caps_calloc(kGlyphSlots, sizeof(GlyphEntry), MALLOC_CAP_SPIRAM);
            if (!slots_) slots_ = (GlyphEntry *)calloc(kGlyphSlots, sizeof(GlyphEntry));
        }
        if (!adv_slots_) {
            adv_slots_ = (AdvEntry *)heap_caps_calloc(kAdvSlots, sizeof(AdvEntry), MALLOC_CAP_SPIRAM);
            if (!adv_slots_) adv_slots_ = (AdvEntry *)calloc(kAdvSlots, sizeof(AdvEntry));
        }
        return slots_ != nullptr;
    }

    static unsigned long streamReadFn(void *ctx, unsigned long offset, unsigned char *buffer, unsigned long count)
    {
        auto *self = static_cast<CachedFtFont *>(ctx);
        if (!self || !self->fp_ || !self->blk_buf_ || !buffer) return 0;
        if (offset >= self->file_size_) return 0;
        if (count > self->file_size_ - offset) count = self->file_size_ - offset;
        unsigned long got = 0;
        while (got < count) {
            const uint32_t page = (uint32_t)(offset >> 12);
            const size_t in_pg = (size_t)(offset & (kPageBytes - 1));
            size_t take = kPageBytes - in_pg;
            if (take > (size_t)(count - got)) take = (size_t)(count - got);
            int hit = -1;
            for (int i = 0; i < kStreamPages; ++i) {
                if (self->blk_tags_[i] == page) { hit = i; break; }
            }
            if (hit < 0) {
                hit = self->blk_rr_ & (kStreamPages - 1);
                self->blk_rr_ = (uint8_t)(self->blk_rr_ + 1);
                uint8_t *pg_ptr = self->blk_buf_ + (size_t)hit * kPageBytes;
                if (fseek(self->fp_, (long)((unsigned long)page << 12), SEEK_SET) != 0) break;
                size_t rd = fread(pg_ptr, 1, kPageBytes, self->fp_);
                if (rd == 0) break;
                if (rd < kPageBytes) memset(pg_ptr + rd, 0, kPageBytes - rd);
                self->blk_tags_[hit] = page;
            }
            memcpy(buffer + got, self->blk_buf_ + (size_t)hit * kPageBytes + in_pg, take);
            got += (unsigned long)take;
            offset += (unsigned long)take;
        }
        return got;
    }

    FtFont ft_{};
    FILE *fp_ = nullptr;
    unsigned long file_size_ = 0;
    uint8_t *blk_buf_ = nullptr;
    uint32_t blk_tags_[kStreamPages] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                        0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    uint8_t blk_rr_ = 0;
    GlyphEntry *slots_ = nullptr;
    AdvEntry *adv_slots_ = nullptr;
    struct Lock {
        SemaphoreHandle_t h = nullptr;
        explicit Lock(const CachedFtFont &self)
        {
            if (!self.mtx_) {
                SemaphoreHandle_t created = xSemaphoreCreateRecursiveMutex();
                portENTER_CRITICAL(&self.mtx_mux_);
                if (!self.mtx_) {
                    self.mtx_ = created;
                    created = nullptr;
                }
                portEXIT_CRITICAL(&self.mtx_mux_);
                if (created) vSemaphoreDelete(created);
            }
            h = self.mtx_;
            if (h) xSemaphoreTakeRecursive(h, portMAX_DELAY);
        }
        ~Lock()
        {
            if (h) xSemaphoreGiveRecursive(h);
        }
    };

    mutable portMUX_TYPE mtx_mux_ = portMUX_INITIALIZER_UNLOCKED;
    mutable SemaphoreHandle_t mtx_ = nullptr;
    GlyphBitmap out_{};
    bool ready_ = false;
};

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

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY && !CONFIG_MUSE_UI_FREEINK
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
        out_ = GlyphBitmap{px_, d.box_w, d.box_h, d.ofs_x, (int16_t)(d.ofs_y + kCjkHd22BaselineAdjPx), (int16_t)d.adv_w};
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
#if CONFIG_MUSE_CJK_HD_16 && !CONFIG_MUSE_UI_FREEINK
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
        out_ = GlyphBitmap{px_, d.box_w, d.box_h, d.ofs_x, (int16_t)(d.ofs_y + kCjkHd16BaselineAdjPx), (int16_t)d.adv_w};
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
static CachedFtFont s_cjk_ft;
static Arena s_arenas[3];
static FontChain s_text, s_text_lg, s_mono;
static freeink::ui::RasterGlyphSource s_text_src(s_text, INK_THRESHOLD),
    s_text_lg_src(s_text_lg, INK_THRESHOLD), s_mono_src(s_mono, INK_THRESHOLD);

static uint8_t *s_ttf_psram[4] = {};
static void *s_arena_mem[3] = {};

static bool has_font_ext(const char *name)
{
    if (!name || !name[0] || name[0] == '.') return false;
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".otf") == 0 || strcasecmp(dot, ".ttf") == 0;
}

static bool is_ui_base_font(const char *name)
{
    return strcasecmp(name, "montserrat.ttf") == 0 ||
           strcasecmp(name, "symbols.ttf") == 0 ||
           strcasecmp(name, "unscii.ttf") == 0;
}

static bool try_load_ft_file(const char *path)
{
    struct stat st{};
    if (stat(path, &st) != 0 || st.st_size <= 1024) return false;
    if (st.st_size <= (off_t)(3072u * 1024u)) {
        uint8_t *buf = nullptr;
        size_t len = 0;
        if (sticky_flash_assets::loadFileToPsram(path, &buf, &len, 3072u * 1024u) && buf && len > 0) {
            if (s_cjk_ft.initMemory(buf, len)) {
                if (s_ttf_psram[3]) heap_caps_free(s_ttf_psram[3]);
                s_ttf_psram[3] = buf;
                ESP_LOGI(TAG, "Unified CJK+Latin FtFont loaded to PSRAM: %s (%u B)", path, (unsigned)len);
                return true;
            }
            heap_caps_free(buf);
        }
    }
    if (s_cjk_ft.initStreamFile(path)) {
        ESP_LOGI(TAG, "Unified CJK+Latin FtFont streaming: %s (%ld B)", path, (long)st.st_size);
        return true;
    }
    return false;
}

static bool try_scan_font_dir(const char *dir)
{
    struct stat dst{};
    if (stat(dir, &dst) != 0 || !S_ISDIR(dst.st_mode)) return false;
    static const char *const kPreferred[] = {
        "sticky_cjk.otf", "sticky_cjk.ttf", "NotoSansTC-Regular.otf",
        "NotoSansTC.ttf", "NotoSansCJKtc-Regular.otf", "NotoSansTC-VF.ttf"
    };
    char full[192];
    for (const char *nm : kPreferred) {
        snprintf(full, sizeof(full), "%s/%s", dir, nm);
        if (try_load_ft_file(full)) return true;
    }
    DIR *dp = opendir(dir);
    if (!dp) return false;
    struct dirent *ent;
    while ((ent = readdir(dp)) != nullptr) {
        if (has_font_ext(ent->d_name) && !is_ui_base_font(ent->d_name)) {
            snprintf(full, sizeof(full), "%s/%.120s", dir, ent->d_name);
            if (try_load_ft_file(full)) {
                closedir(dp);
                return true;
            }
        }
    }
    closedir(dp);
    return false;
}

static bool init_shared_cjk_ft(void)
{
    /* Shared font lookup: SD card (/sdcard/fonts or /.fonts for CrossPlay parity) -> /storage/fonts -> embedded XIP */
    if (try_scan_font_dir("/sdcard/fonts") ||
        try_scan_font_dir("/sdcard/.fonts") ||
        try_scan_font_dir("/sdcard/muse/fonts") ||
        try_scan_font_dir("/storage/fonts")) {
        return true;
    }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY && CONFIG_MUSE_CJK_FONT && !CONFIG_MUSE_EXTERNAL_STORAGE_ASSETS
    const size_t emb_len = static_cast<size_t>(sticky_cjk_otf_end - sticky_cjk_otf_start);
    if (emb_len > 0 && s_cjk_ft.initMemory(sticky_cjk_otf_start, emb_len)) {
        ESP_LOGI(TAG, "Unified CJK+Latin FtFont ready from XIP Flash (%u B)", (unsigned)emb_len);
        return true;
    }
#endif
    return false;
}

static void free_font_slot(int slot)
{
    if (s_ttf_psram[slot]) {
        heap_caps_free(s_ttf_psram[slot]);
        s_ttf_psram[slot] = nullptr;
    }
    if (slot < 3 && s_arena_mem[slot]) {
        heap_caps_free(s_arena_mem[slot]);
        s_arena_mem[slot] = nullptr;
    }
}

static bool load(TtfFont &font, Arena &arena, int slot, const uint8_t *start, const uint8_t *end, const char *name)
{
    if (!start || !end || end <= start) {
        ESP_LOGE(TAG, "font %s: empty or invalid range", name ? name : "?");
        return false;
    }
    if (!s_arena_mem[slot]) {
        s_arena_mem[slot] = heap_caps_malloc(ARENA_BYTES, MALLOC_CAP_SPIRAM);
        if (!s_arena_mem[slot]) {
            ESP_LOGE(TAG, "font %s: no memory", name);
            return false;
        }
    }
    arena.init(s_arena_mem[slot], ARENA_BYTES);
    font.setEmSizing(true);
    if (!font.init(start, (uint32_t)(end - start), arena)) {
        ESP_LOGE(TAG, "font %s: not a font", name);
        heap_caps_free(s_arena_mem[slot]);
        s_arena_mem[slot] = nullptr;
        return false;
    }
    return true;
}

static bool load_from_storage_or_embed(TtfFont &font, Arena &arena, int slot,
                                       const char *storage_path,
                                       const uint8_t *emb_start, const uint8_t *emb_end,
                                       const char *name)
{
    free_font_slot(slot);
    uint8_t *buf = nullptr;
    size_t len = 0;
    if (!sticky_flash_assets::loadFileToPsram(storage_path, &buf, &len, 1024u * 1024u)) {
        if (emb_start && emb_end && emb_end > emb_start) {
            const size_t emb_len = static_cast<size_t>(emb_end - emb_start);
            if (sticky_flash_assets::writeFileAtomic(storage_path, emb_start, emb_len)) {
                ESP_LOGI(TAG, "Mirrored %s (%u B) to %s", name, (unsigned)emb_len, storage_path);
            }
            if (sticky_flash_assets::loadFileToPsram(storage_path, &buf, &len, 1024u * 1024u)) {
                if (!load(font, arena, slot, buf, buf + len, name)) {
                    heap_caps_free(buf);
                    return false;
                }
                s_ttf_psram[slot] = buf;
                return true;
            }
            return load(font, arena, slot, emb_start, emb_end, name);
        }
        ESP_LOGE(TAG, "Missing external font %s", storage_path);
        return false;
    }
    if (!load(font, arena, slot, buf, buf + len, name)) {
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
    bool ok = load_from_storage_or_embed(s_montserrat, s_arenas[0], 0, "/storage/fonts/montserrat.ttf", m_s, m_e, "montserrat") &&
              load_from_storage_or_embed(s_symbols, s_arenas[1], 1, "/storage/fonts/symbols.ttf", s_s, s_e, "symbols") &&
              load_from_storage_or_embed(s_unscii, s_arenas[2], 2, "/storage/fonts/unscii.ttf", u_s, u_e, "unscii");
    if (!ok) {
        for (int i = 0; i < 4; ++i) free_font_slot(i);
        return false;
    }
    s_text = FontChain{};
    s_text_lg = FontChain{};
    s_mono = FontChain{};
#if CONFIG_MUSE_CJK_FONT
    const bool has_ft = init_shared_cjk_ft();
    if (has_ft) {
        /* Unified Chinese + English FreeType face first so scripts share stroke weight & baseline */
        s_text.add(&s_cjk_ft);
        s_text.add(&s_symbols);
        s_text.add(&s_montserrat);
        s_text_lg.add(&s_cjk_ft);
        s_text_lg.add(&s_symbols);
        s_text_lg.add(&s_montserrat);
        s_mono.add(&s_unscii);
        s_mono.add(&s_cjk_ft);
    } else {
        s_text.add(&s_montserrat);
        s_text.add(&s_symbols);
        s_text_lg.add(&s_montserrat);
        s_text_lg.add(&s_symbols);
        s_mono.add(&s_unscii);
#if CONFIG_MUSE_CJK_HD_16 && !CONFIG_MUSE_UI_FREEINK
        s_text.add(&s_cjk_hd_16);
#endif
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY && !CONFIG_MUSE_UI_FREEINK
        s_text_lg.add(&s_cjk_hd);
#endif
    }
    s_text.add(&s_cjk);
    s_text_lg.add(&s_cjk);
    s_mono.add(&s_cjk);
#else
    s_text.add(&s_montserrat);
    s_text.add(&s_symbols);
    s_text_lg.add(&s_montserrat);
    s_text_lg.add(&s_symbols);
    s_mono.add(&s_unscii);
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
        {FONT_M36, s_text_lg_src, s_text_lg, 36},
        {FONT_M84, s_text_src, s_text, 84},
    };
    for (const Slot &s : slots) {
        target.setFont(s.id, s.src, s.px, s.chain.lineHeight(s.px), s.chain.ascent(s.px));
    }
    return true;
}

bool font_has_glyph(uint32_t cp)
{
#if CONFIG_MUSE_CJK_FONT
    if (cp < 0x20u || cp == 0x7Fu) return false;
    if (cp == 0x25A1u || cp == 0x25AFu || cp == 0xFFFDu) return false;
    /* Probe the exact FONT_M20 RasterGlyphSource used by the IME candidate bar so
     * drawMissingGlyph() can never trigger for an accepted candidate. */
    freeink::ui::RuntimeGlyphSource::Glyph rg{};
    if (!s_text_lg_src.glyph(cp, 23, &rg)) return false;
    if (cp > 0x20u && (rg.width == 0 || rg.height == 0)) return false;
    return true;
#else
    (void)cp;
    return true;
#endif
}

static uint32_t next_utf8_cp(const char *&p)
{
    const unsigned char *s = reinterpret_cast<const unsigned char *>(p);
    if (!*s) return 0;
    uint32_t cp = '?';
    size_t step = 1;
    if (s[0] < 0x80u) {
        cp = s[0];
    } else if ((s[0] & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(s[0] & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
        step = 2;
    } else if ((s[0] & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(s[0] & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (uint32_t)(s[2] & 0x3Fu);
        step = 3;
    } else if ((s[0] & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u &&
               (s[3] & 0xC0u) == 0x80u) {
        cp = ((uint32_t)(s[0] & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) |
             ((uint32_t)(s[2] & 0x3Fu) << 6) | (uint32_t)(s[3] & 0x3Fu);
        step = 4;
    }
    p += step;
    return cp;
}

static int glyph_src_ref_px(uint32_t cp, uint16_t px)
{
    if (s_cjk_ft.hasGlyph(cp) || s_montserrat.hasGlyph(cp) || s_symbols.hasGlyph(cp)) return (int)px;
#if CONFIG_MUSE_CJK_FONT
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY && !CONFIG_MUSE_UI_FREEINK
    if (s_cjk_hd.hasGlyph(cp)) return 22;
#endif
    if (s_cjk.hasGlyph(cp)) return 16;
#endif
    return (int)px;
}

int text_width_sized(uint16_t px, const char *text)
{
    if (!text || !text[0] || px == 0) return 0;
    const char *p = text;
    int total = 0;
    while (*p && *p != '\n') {
        uint32_t cp = next_utf8_cp(p);
        int ref = glyph_src_ref_px(cp, px);
        uint16_t fetch_px = (ref == (int)px) ? px : 23;
        int16_t adv = s_text_lg_src.advance(cp, fetch_px);
        if (adv <= 0) adv = (int16_t)(ref / 2);
        total += (ref == (int)px) ? (int)adv : (((int)adv * (int)px + ref / 2) / ref);
    }
    return total;
}

void draw_text_sized(int x, int y, uint16_t px, const char *text, Color color)
{
    auto *t = target();
    if (!t || !text || !text[0] || px == 0) return;
    static constexpr uint8_t kBayer4[4][4] = {
        {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}
    };
    Paint ink = Paint::solid(color);
    const int base_y = y + s_text_lg.ascent(px);
    const char *p = text;
    int pen_x = x;
    while (*p && *p != '\n') {
        uint32_t cp = next_utf8_cp(p);
        int ref = glyph_src_ref_px(cp, px);
        uint16_t fetch_px = (ref == (int)px) ? px : 23;
        freeink::ui::RuntimeGlyphSource::Glyph rg{};
        if (!s_text_lg_src.glyph(cp, fetch_px, &rg)) {
            pen_x += (int)px / 2;
            continue;
        }
        int dw = (ref == (int)px) ? (int)rg.width : (((int)rg.width * (int)px + ref / 2) / ref);
        int dh = (ref == (int)px) ? (int)rg.height : (((int)rg.height * (int)px + ref / 2) / ref);
        int dx0 = pen_x + ((ref == (int)px) ? (int)rg.xoff : ((int)rg.xoff * (int)px / ref));
        int dy0 = base_y + ((ref == (int)px) ? (int)rg.yoff : ((int)rg.yoff * (int)px / ref));
        int dadv = (ref == (int)px) ? (int)rg.advance : (((int)rg.advance * (int)px + ref / 2) / ref);
        if (rg.coverage && dw > 0 && dh > 0 && rg.width > 0 && rg.height > 0) {
            for (int dy = 0; dy < dh; ++dy) {
                int sy = (ref == (int)px) ? dy : (dy * (int)rg.height) / dh;
                const uint8_t *row = rg.coverage + (size_t)sy * rg.width;
                const int py_scr = dy0 + dy;
                const uint8_t *brow = kBayer4[py_scr & 3];
                int run_start = -1;
                for (int dx = 0; dx < dw; ++dx) {
                    int sx = (ref == (int)px) ? dx : (dx * (int)rg.width) / dw;
                    const uint8_t a = row[sx];
                    const bool on = (a >= 240u) || (a > 0u && (uint8_t)(a >> 4) > brow[(dx0 + dx) & 3]);
                    if (on && run_start < 0) {
                        run_start = dx;
                    } else if (!on && run_start >= 0) {
                        t->fill(Rect{(int16_t)(dx0 + run_start), (int16_t)py_scr,
                                     (int16_t)(dx - run_start), 1}, ink);
                        run_start = -1;
                    }
                }
                if (run_start >= 0) {
                    t->fill(Rect{(int16_t)(dx0 + run_start), (int16_t)py_scr,
                                 (int16_t)(dw - run_start), 1}, ink);
                }
            }
        }
        pen_x += (dadv > 0) ? dadv : dw;
    }
}

int line_height_sized(uint16_t px)
{
    if (px == 0) return 0;
    return (int)s_text_lg.lineHeight(px);
}

void draw_text_centered_sized(int cx, int y, uint16_t px, const char *text, Color color)
{
    draw_text_sized(cx - text_width_sized(px, text) / 2, y, px, text, color);
}

void fit_utf8_sized(uint16_t px, const char *src, int max_w, char *dst, size_t cap)
{
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src || !src[0] || px == 0) return;
    size_t slen = strlen(src);
    if (text_width_sized(px, src) <= max_w && slen < cap) {
        memcpy(dst, src, slen + 1);
        return;
    }
    if (cap <= 4) {
        size_t dots = cap - 1;
        memset(dst, '.', dots);
        dst[dots] = '\0';
        return;
    }
    char probe[256];
    size_t max_prefix = sizeof(probe) - 5;
    if (cap - 4 < max_prefix) max_prefix = cap - 4;
    size_t len = (slen < max_prefix) ? slen : max_prefix;
    while (len > 0) {
        while (len > 0 && (((unsigned char)src[len] & 0xC0u) == 0x80u)) len--;
        if (len == 0) break;
        memcpy(probe, src, len);
        memcpy(probe + len, "...", 4);
        if (text_width_sized(px, probe) <= max_w) {
            memcpy(dst, probe, len + 4);
            return;
        }
        len--;
    }
    memcpy(dst, "...", 4);
}

static int wrap_sized_impl(int x, int y, int max_w, int line_h, int max_lines, uint16_t px,
                           const char *text, Color color, bool draw, int *out_lines)
{
    if (out_lines) *out_lines = 0;
    if (!text || !text[0] || px == 0 || max_w <= 0) return y;
    char line[256] = {};
    int cy = y;
    int lines = 0;
    const char *p = text;
    while (*p && lines < max_lines) {
        size_t cur_len = 0;
        line[0] = '\0';
        while (*p) {
            if (*p == '\n') { p++; break; }
            size_t cl = utf8_scalar_bytes(p);
            if (cl == 0 || cur_len + cl >= sizeof(line)) break;
            memcpy(line + cur_len, p, cl);
            line[cur_len + cl] = '\0';
            if (cur_len > 0 && text_width_sized(px, line) > max_w) {
                line[cur_len] = '\0';
                break;
            }
            cur_len += cl;
            p += cl;
        }
        if (draw) draw_text_sized(x, cy, px, line, color);
        cy += line_h;
        lines++;
    }
    if (out_lines) *out_lines = lines;
    return cy;
}

int count_wrapped_sized(int max_w, uint16_t px, const char *text)
{
    int lines = 0;
    wrap_sized_impl(0, 0, max_w, 0, 64, px, text, Color::Black, false, &lines);
    return lines;
}

int draw_wrapped_sized(int x, int y, int max_w, int line_h, int max_lines, uint16_t px,
                       const char *text, Color color)
{
    return wrap_sized_impl(x, y, max_w, line_h, max_lines, px, text, color, true, nullptr);
}

}  // namespace muse_eink
