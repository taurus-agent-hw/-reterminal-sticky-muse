#pragma once
/*
 * Shared E-Ink Keyboard Modal & Vector Icon Kit for Muse Toolbox Apps (v2.9.34)
 * - Dynamically loads TaurusViterbiIme (McBopomofo) into PSRAM on open, frees on close.
 * - Integrates ContextLearner (NVS) across Notes, Stocks, Calendar, and Pomodoro.
 * - Provides crisp 2px vector icons (Back, Edit, Trash, Check, Plus) with zero tofu boxes.
 */

#include "../muse_eink_priv.h"
#include "../muse_sticky_push.h"
#include "sticky_bopomofo_glyphs.h"
#include "sticky_keyboard.h"
#include "sticky_perf_engine.h"
#include "sticky_ui_theme.h"
#include "taurus_phrase_dict.h"
#include "taurus_viterbi_ime.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include "nvs.h"

namespace muse_eink {
namespace toolbox_kbd {

/* ── Shared Crisp Vector Icons ──────────────────────────────────────────────── */

inline bool hit_header_back(int16_t x, int16_t y, int hdr_h = 66)
{
    return muse_eink::hit_header_back(x, y, hdr_h);
}

inline void draw_vec_back(freeink::ui::DisplayTarget *t, int x = 14, int cy = 33, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    t->line(freeink::ui::Point{(int16_t)(x + 12), (int16_t)(cy - 9)},
            freeink::ui::Point{(int16_t)x, (int16_t)cy}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)x, (int16_t)cy},
            freeink::ui::Point{(int16_t)(x + 12), (int16_t)(cy + 9)}, 2, ink);
    t->fill(Rect{(int16_t)(x + 2), (int16_t)(cy - 1), 18, 2}, ink);
}

inline void draw_vec_check(freeink::ui::DisplayTarget *t, int cx, int cy, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    t->line(freeink::ui::Point{(int16_t)(cx - 9), (int16_t)cy},
            freeink::ui::Point{(int16_t)(cx - 2), (int16_t)(cy + 7)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx - 2), (int16_t)(cy + 7)},
            freeink::ui::Point{(int16_t)(cx + 10), (int16_t)(cy - 7)}, 2, ink);
}

inline void draw_vec_edit(freeink::ui::DisplayTarget *t, int cx, int cy, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    /* Crisp symmetric angled pencil body + cap + tip */
    t->line(freeink::ui::Point{(int16_t)(cx - 8), (int16_t)(cy + 2)},
            freeink::ui::Point{(int16_t)(cx + 3), (int16_t)(cy - 9)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx - 3), (int16_t)(cy + 7)},
            freeink::ui::Point{(int16_t)(cx + 8), (int16_t)(cy - 4)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx + 3), (int16_t)(cy - 9)},
            freeink::ui::Point{(int16_t)(cx + 8), (int16_t)(cy - 4)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx - 8), (int16_t)(cy + 2)},
            freeink::ui::Point{(int16_t)(cx - 3), (int16_t)(cy + 7)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx - 10), (int16_t)(cy + 9)},
            freeink::ui::Point{(int16_t)(cx - 8), (int16_t)(cy + 2)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx - 10), (int16_t)(cy + 9)},
            freeink::ui::Point{(int16_t)(cx - 3), (int16_t)(cy + 7)}, 2, ink);
    t->fill(Rect{(int16_t)(cx - 10), (int16_t)(cy + 10), 20, 2}, ink);
}

inline void draw_vec_trash(freeink::ui::DisplayTarget *t, int cx, int cy, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    t->fill(Rect{(int16_t)(cx - 4), (int16_t)(cy - 10), 8, 2}, ink);
    t->fill(Rect{(int16_t)(cx - 9), (int16_t)(cy - 8), 18, 2}, ink);
    t->stroke(Rect{(int16_t)(cx - 7), (int16_t)(cy - 6), 14, 15}, ink, 2);
    t->fill(Rect{(int16_t)(cx - 3), (int16_t)(cy - 2), 2, 8}, ink);
    t->fill(Rect{(int16_t)(cx + 1), (int16_t)(cy - 2), 2, 8}, ink);
}

inline void draw_vec_plus(freeink::ui::DisplayTarget *t, int cx, int cy, int r = 7, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    t->fill(Rect{(int16_t)(cx - r), (int16_t)(cy - 1), (int16_t)(r * 2 + 1), 2}, ink);
    t->fill(Rect{(int16_t)(cx - 1), (int16_t)(cy - r), 2, (int16_t)(r * 2 + 1)}, ink);
}

/* ── UTF-8 / Bopomofo Helpers & FreeInk UI Adapter ──────────────────────────── */

inline size_t utf8_next(const char *s, uint32_t *cp)
{
    if (!s || !cp) return 0;
    const unsigned char c = (unsigned char)s[0];
    if (c == 0) { *cp = 0; return 0; }
    if (c < 0x80u) { *cp = c; return 1; }
    if ((c & 0xE0u) == 0xC0u && s[1] && (((unsigned char)s[1] & 0xC0u) == 0x80u)) {
        *cp = ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)((unsigned char)s[1] & 0x3Fu);
        return 2;
    }
    if ((c & 0xF0u) == 0xE0u && s[1] && s[2] &&
        (((unsigned char)s[1] & 0xC0u) == 0x80u) && (((unsigned char)s[2] & 0xC0u) == 0x80u)) {
        *cp = ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)((unsigned char)s[1] & 0x3Fu) << 6) |
              (uint32_t)((unsigned char)s[2] & 0x3Fu);
        return 3;
    }
    if ((c & 0xF8u) == 0xF0u && s[1] && s[2] && s[3] &&
        (((unsigned char)s[1] & 0xC0u) == 0x80u) && (((unsigned char)s[2] & 0xC0u) == 0x80u) &&
        (((unsigned char)s[3] & 0xC0u) == 0x80u)) {
        *cp = ((uint32_t)(c & 0x07u) << 18) | ((uint32_t)((unsigned char)s[1] & 0x3Fu) << 12) |
              ((uint32_t)((unsigned char)s[2] & 0x3Fu) << 6) | (uint32_t)((unsigned char)s[3] & 0x3Fu);
        return 4;
    }
    *cp = c;
    return 1;
}

inline size_t copy_utf8_safe_kbd(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return 0;
    if (!src) { dst[0] = '\0'; return 0; }
    const size_t max_b = cap - 1;
    size_t i = 0;
    while (i < max_b && src[i] != '\0') {
        const unsigned char c = (unsigned char)src[i];
        size_t clen = 1;
        if ((c & 0x80u) == 0x00u) clen = 1;
        else if ((c & 0xE0u) == 0xC0u) clen = 2;
        else if ((c & 0xF0u) == 0xE0u) clen = 3;
        else if ((c & 0xF8u) == 0xF0u) clen = 4;
        else break;  /* reject invalid leading/continuation byte */
        if (i + clen > max_b) break;
        bool valid_cont = true;
        for (size_t k = 1; k < clen; ++k) {
            if (((unsigned char)src[i + k] & 0xC0u) != 0x80u) {
                valid_cont = false;
                break;
            }
        }
        if (!valid_cont) break;
        for (size_t k = 0; k < clen; ++k) dst[i + k] = src[i + k];
        i += clen;
    }
    dst[i] = '\0';
    return i;
}

inline char bopomofo_cp_to_daqian(uint32_t cp)
{
    switch (cp) {
        case 0x3105: return '1'; case 0x3106: return 'q'; case 0x3107: return 'a'; case 0x3108: return 'z';
        case 0x3109: return '2'; case 0x310A: return 'w'; case 0x310B: return 's'; case 0x310C: return 'x';
        case 0x310D: return 'e'; case 0x310E: return 'd'; case 0x310F: return 'c';
        case 0x3110: return 'r'; case 0x3111: return 'f'; case 0x3112: return 'v';
        case 0x3113: return '5'; case 0x3114: return 't'; case 0x3115: return 'g'; case 0x3116: return 'b';
        case 0x3117: return 'y'; case 0x3118: return 'h'; case 0x3119: return 'n';
        case 0x311A: return '8'; case 0x311B: return 'i'; case 0x311C: return 'k'; case 0x311D: return ',';
        case 0x311E: return '9'; case 0x311F: return 'o'; case 0x3120: return 'l'; case 0x3121: return '.';
        case 0x3122: return '0'; case 0x3123: return 'p'; case 0x3124: return ';'; case 0x3125: return '/';
        case 0x3126: return '-'; case 0x3127: return 'u'; case 0x3128: return 'j'; case 0x3129: return 'm';
        case 0x02C7: return '3'; case 0x02CB: return '4'; case 0x02CA: return '6'; case 0x02D9: return '7';
        default: return 0;
    }
}

inline Color tone_to_color(uint8_t tone)
{
    return (tone <= sticky_ui_theme::G2) ? Color::Black : Color::White;
}

struct ModalUiAdapter {
    freeink::ui::DisplayTarget *t;

    void fillRect(int x, int y, int w, int h, uint8_t tone) const
    {
        if (!t || w <= 0 || h <= 0) return;
        const Color col = (tone >= sticky_ui_theme::G1) ? Color::White : Color::Black;
        t->fill(Rect{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h}, Paint::solid(col));
    }

    void drawRect(int x, int y, int w, int h, uint8_t tone) const
    {
        if (!t || w <= 0 || h <= 0) return;
        t->stroke(Rect{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h},
                  Paint::solid(tone_to_color(tone)), 1);
    }

    void drawLine(int x0, int y0, int x1, int y1, uint8_t tone) const
    {
        if (!t) return;
        t->line(freeink::ui::Point{(int16_t)x0, (int16_t)y0},
                freeink::ui::Point{(int16_t)x1, (int16_t)y1},
                2, Paint::solid(tone_to_color(tone)));
    }

    void drawBopomofoGlyph(int x, int y, char daqianKey, uint8_t tone) const
    {
        const auto *g = sticky_bopomofo::findByDaqianKey(daqianKey);
        if (!g || !t) return;
        const Paint p = Paint::solid(tone_to_color(tone));
        const int stride = (g->w + 7) / 8;
        const uint8_t *bmp = sticky_bopomofo::kBitmap + g->offset;
        for (int row = 0; row < g->h; ++row) {
            const uint8_t *rptr = bmp + row * stride;
            int col = 0;
            while (col < g->w) {
                if ((rptr[col >> 3] >> (7 - (col & 7))) & 1u) {
                    int start = col;
                    while (col < g->w && ((rptr[col >> 3] >> (7 - (col & 7))) & 1u)) ++col;
                    t->fill(Rect{(int16_t)(x + start), (int16_t)(y + row),
                                 (int16_t)(col - start), 1}, p);
                } else {
                    ++col;
                }
            }
        }
    }

    int measureMixedWidth(const char *s, bool large = false) const
    {
        if (!s || !*s) return 0;
        const FontId fid = large ? FONT_M20 : FONT_M16;
        int w = 0;
        const char *p = s;
        while (*p) {
            uint32_t cp = 0;
            size_t n = utf8_next(p, &cp);
            if (bopomofo_cp_to_daqian(cp) != 0) {
                w += 19;
            } else {
                char tmp[8] = {};
                memcpy(tmp, p, n);
                w += text_width(fid, tmp);
            }
            p += n;
        }
        return w;
    }

    void drawCenteredText(int cx, int y, bool large, uint8_t tone, const char *s) const
    {
        if (!s || !*s) return;
        const int w = measureMixedWidth(s, large);
        drawText(cx - w / 2, y, large, tone, s);
    }

    void drawText(int x, int y, bool large, uint8_t tone, const char *s) const
    {
        if (!s || !*s || !t) return;
        const FontId fid = large ? FONT_M20 : FONT_M16;
        const int slot_h = large ? 28 : 22;
        const int fh = line_height(fid);
        const int ty = y + (slot_h - fh) / 2;
        const int by = y + (slot_h - 18) / 2;
        const Color col = tone_to_color(tone);
        int cx = x;
        const char *p = s;
        while (*p) {
            uint32_t cp = 0;
            size_t n = utf8_next(p, &cp);
            char dk = bopomofo_cp_to_daqian(cp);
            if (dk != 0) {
                drawBopomofoGlyph(cx, by, dk, tone);
                cx += 19;
            } else {
                char tmp[8] = {};
                memcpy(tmp, p, n);
                draw_text(cx, ty, fid, tmp, col);
                cx += text_width(fid, tmp);
            }
            p += n;
        }
    }
};

/* ── Shared Toolbox Keyboard Modal Singleton ────────────────────────────────── */

class ToolboxKbdModal {
public:
    using ConfirmCb = void (*)(const char *text, void *user_ctx);

    void open(const char *title, const char *initial_text, size_t max_bytes,
              sticky_keyboard::Layer default_layer,
              const char *const *chips, int chip_count,
              ConfirmCb on_confirm, void *user_ctx)
    {
        copy_utf8_safe_kbd(title_, sizeof(title_), title ? title : "輸入文字");
        max_bytes_ = std::min<size_t>(max_bytes ? max_bytes : 128u, 511u);
        chip_count_ = (chips && chip_count > 0) ? (chip_count > 6 ? 6 : chip_count) : 0;
        for (int i = 0; i < chip_count_; ++i) {
            copy_utf8_safe_kbd(chips_[i], sizeof(chips_[i]), chips[i] ? chips[i] : "");
        }
        on_confirm_ = on_confirm;
        user_ctx_ = user_ctx;

        auto &shared_ime = taurus_viterbi::sharedIme();
        if (!shared_ime.isLoaded()) {
            shared_ime.loadFromSdOrStorage();
        }
        auto &shared_dict = sticky_keyboard::sharedZhuyinDict();
        if (!shared_dict.isLoadedFromBinary()) {
            shared_dict.loadFromL2Flash();
        }
        {
            bool got_mru = false;
            bool got_ctx = false;
            char *buf = static_cast<char *>(heap_caps_calloc(1, 2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!buf) buf = static_cast<char *>(calloc(1, 2048));
            if (buf) {
                nvs_handle_t nh = 0;
                if (nvs_open("taurus_ime", NVS_READONLY, &nh) == ESP_OK) {
                    size_t len = 2048;
                    if (nvs_get_str(nh, "mru_v2", buf, &len) == ESP_OK && buf[0]) {
                        kbd_.importMru(buf);
                        got_mru = true;
                    }
                    buf[0] = '\0';
                    len = 2048;
                    if (nvs_get_str(nh, "ctx_v1", buf, &len) == ESP_OK && buf[0]) {
                        learner_.importCsv(buf);
                        got_ctx = true;
                    }
                    nvs_close(nh);
                }
                if (!got_ctx && nvs_open("sticky_kbd", NVS_READONLY, &nh) == ESP_OK) {
                    size_t len = 2048;
                    if (nvs_get_str(nh, "ctx_v1", buf, &len) == ESP_OK && buf[0]) {
                        learner_.importCsv(buf);
                        got_ctx = true;
                    }
                    nvs_close(nh);
                }
                heap_caps_free(buf);
            }
            if (!got_mru) kbd_.importMru("");
            if (!got_ctx) learner_.importCsv("");
        }

        kbd_.setOrientation((int16_t)g_w, (int16_t)g_h);
        kbd_.setAllowHandwriting(false);
        kbd_.setGlyphFilter(font_has_glyph);
        kbd_.setFuzzyToneEnabled(sticky_settings_kb_fuzzy_tone());
        kbd_.setCandidateCount(sticky_settings_kb_cand_count());
        kbd_.setDict(shared_dict.isLoadedFromBinary() ? &shared_dict : nullptr);
        kbd_.setViterbiIme(shared_ime.isLoaded() ? &shared_ime : nullptr);
        kbd_.setPhraseStores(nullptr, &learner_);
        kbd_.setLayer(default_layer);
        kbd_.setText(initial_text ? initial_text : "");
        enforce_max_bytes();
        pressed_rect_ = {};
        touch_down_ = false;
        cand_swiping_ = false;
        open_ = true;
        navigation_changed();
        request_draw();
    }

    void close(bool release_ime = false)
    {
        open_ = false;
        pressed_rect_ = {};
        touch_down_ = false;
        cand_swiping_ = false;
        kbd_.setViterbiIme(nullptr);
        (void)release_ime; /* sharedIme() stays resident across Chat & Toolbox */
        navigation_changed();
        request_draw();
    }

    bool isOpen() const { return open_; }

    void draw(freeink::ui::DisplayTarget *t, int W, int H)
    {
        if (!open_ || !t) return;
        kbd_.setOrientation((int16_t)W, (int16_t)H);
        const auto &lm = kbd_.layout();
        const int kbd_top = lm.candidateBarRect.y;

        Paint ink = Paint::solid(Color::Black);
        Paint wht = Paint::solid(Color::White);
        t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, wht);

        const ModalLayout ml = computeModalLayout(kbd_top, chip_count_);

        /* 1. Header: Vector Back | Title | Vector Check */
        const FontId hdr_font = (ml.hdr_h < 60) ? FONT_M20 : FONT_M28;
        draw_vec_back(t, 16, ml.hdr_h / 2, Color::Black);
        draw_text_centered(W / 2, (ml.hdr_h - line_height(hdr_font)) / 2, hdr_font, title_);
        draw_vec_check(t, W - 32, ml.hdr_h / 2, Color::Black);
        t->fill(Rect{0, (int16_t)ml.hdr_h, (int16_t)W, 2}, ink);

        /* 2. Optional Quick Chips Row right above input bar */
        if (chip_count_ > 0 && ml.chip_h > 0) {
            const int cw = W / chip_count_;
            t->fill(Rect{0, (int16_t)ml.chip_y, (int16_t)W, 1}, ink);
            for (int i = 0; i < chip_count_; ++i) {
                const int cx0 = i * cw;
                if (i > 0) t->fill(Rect{(int16_t)cx0, (int16_t)ml.chip_y, 1, (int16_t)ml.chip_h}, ink);
                draw_text_centered(cx0 + cw / 2, ml.chip_y + (ml.chip_h - line_height(FONT_M16)) / 2,
                                   FONT_M16, chips_[i]);
            }
            t->fill(Rect{0, (int16_t)(ml.chip_y + ml.chip_h), (int16_t)W, 1}, ink);
        }

        /* 3. Input Box + Clear Icon */
        const int input_y = ml.input_y;
        const int input_h = ml.input_h;
        const int clr_x = W - 56;
        t->stroke(Rect{12, (int16_t)input_y, (int16_t)(W - 24), (int16_t)input_h}, ink, 2, 4);
        draw_vec_trash(t, clr_x + 18, input_y + input_h / 2, Color::Black);
        t->fill(Rect{(int16_t)(clr_x - 4), (int16_t)(input_y + 8), 1, (int16_t)(input_h - 16)}, ink);

        /* Render committed text + preedit + caret */
        char pre_zh[64] = {};
        size_t pre_pos = 0;
        if (kbd_.preedit()) {
            for (const char *q = kbd_.preedit(); *q && pre_pos + 5 < sizeof(pre_zh); ++q) {
                const char *zh = sticky_keyboard::daqianKeyToZhuyin(*q);
                if (zh && zh[0]) {
                    size_t zl = strlen(zh);
                    if (pre_pos + zl < sizeof(pre_zh) - 1) {
                        memcpy(pre_zh + pre_pos, zh, zl);
                        pre_pos += zl;
                    }
                }
            }
        }
        char composed[576] = {};
        snprintf(composed, sizeof(composed), "%s%s", kbd_.text() ? kbd_.text() : "", pre_zh);

        ModalUiAdapter ui{t};
        const int max_vis_w = clr_x - 32;
        const char *vis = composed;
        /* O(N) tail-fit: scan backwards from end over UTF-8 codepoints (unbounded length) */
        {
            const size_t total_len = strlen(composed);
            const char *cur = composed + total_len;
            int total_w = 0;
            while (cur > composed) {
                const char *prev = cur - 1;
                while (prev > composed && (static_cast<unsigned char>(*prev) & 0xC0u) == 0x80u) {
                    --prev;
                }
                uint32_t cp = 0;
                size_t cn = utf8_next(prev, &cp);
                if (prev + cn != cur) cn = static_cast<size_t>(cur - prev);
                int gw = 0;
                if (bopomofo_cp_to_daqian(cp) != 0) {
                    gw = 19;
                } else {
                    char tmp[8] = {};
                    size_t copy_n = (cn < sizeof(tmp) - 1) ? cn : (sizeof(tmp) - 1);
                    memcpy(tmp, prev, copy_n);
                    gw = text_width(FONT_M20, tmp);
                }
                if (total_w + gw > max_vis_w && cur < composed + total_len) break;
                total_w += gw;
                cur = prev;
                if (total_w >= max_vis_w) break;
            }
            vis = cur;
        }
        const int text_y = input_y + (input_h - 28) / 2;
        ui.drawText(22, text_y, true, sticky_ui_theme::G3, vis);
        const int caret_x = 22 + ui.measureMixedWidth(vis, true) + 2;
        if (caret_x < clr_x - 10) {
            t->fill(Rect{(int16_t)caret_x, (int16_t)(input_y + 13), 2, 28}, ink);
        }

        /* 4. Hint summary above input box (portrait / tall layouts only) */
        if (ml.body_bot - ml.body_top >= 40) {
            const char *cur_txt = kbd_.text() ? kbd_.text() : "";
            const char *preview_txt = composed[0] ? composed : cur_txt;
            const int step_h = std::max(24, line_height(FONT_M20) + 6);
            const int avail_h = (ml.body_bot - ml.body_top) - 22;
            const int max_lines = std::max(1, std::min(5, avail_h / step_h));
            if (preview_txt[0]) {
                draw_wrapped(20, ml.body_top, W - 40, FONT_M20, preview_txt, max_lines, 6, false, Color::Black);
            } else {
                draw_text_centered(W / 2, (ml.body_top + ml.body_bot) / 2 - 12, FONT_M16,
                                   "請輸入內容，候選列可左右滑動翻頁 · 按 ✓ 確認");
            }
            if (max_bytes_ > 0) {
                char cnt_buf[48] = {};
                const size_t cur_bytes = strlen(cur_txt);
                if (cur_bytes >= max_bytes_) {
                    snprintf(cnt_buf, sizeof(cnt_buf), "%u/%uB (已達上限)",
                             (unsigned)cur_bytes, (unsigned)max_bytes_);
                } else if (pre_pos > 0) {
                    snprintf(cnt_buf, sizeof(cnt_buf), "%u/%uB (組字中)",
                             (unsigned)cur_bytes, (unsigned)max_bytes_);
                } else {
                    snprintf(cnt_buf, sizeof(cnt_buf), "%u/%uB",
                             (unsigned)cur_bytes, (unsigned)max_bytes_);
                }
                const int cw = text_width(FONT_M16, cnt_buf);
                draw_text(W - 20 - cw, ml.body_bot - line_height(FONT_M16), FONT_M16, cnt_buf, Color::Black);
            }
        }

        /* 5. Shared Gboard Keyboard (confirmOnly = true, handwriting hidden) */
        sticky_keyboard::drawGboardKeyboard(ui, kbd_, false, nullptr, nullptr,
                                            false, true, &pressed_rect_);
    }

    bool touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
    {
        if (!open_) return false;
        const int W = g_w, H = g_h;
        kbd_.setOrientation((int16_t)W, (int16_t)H);
        const auto &lm = kbd_.layout();
        const int kbd_top = lm.candidateBarRect.y;

        if (!down) {
            if (cand_swiping_) {
                cand_swiping_ = false;
                int dx = (int)x - cand_down_x_;
                if (dx <= -40) {
                    kbd_.nextCandidatePage();
                    request_draw();
                } else if (dx >= 40) {
                    kbd_.prevCandidatePage();
                    request_draw();
                } else {
                    int8_t grp = 0;
                    int res = sticky_keyboard::handleUnifiedTouch(
                        kbd_, grp, (int16_t)cand_down_x_, (int16_t)cand_down_y_, W, H, nullptr, true);
                    if (res == 1) { commit_and_close(); return true; }
                    if (res == -1) { close(false); return true; }
                    enforce_max_bytes();
                    request_draw();
                }
            }
            if (pressed_rect_.valid) {
                pressed_rect_ = {};
                request_draw();
            }
            touch_down_ = false;
            return true;
        }

        if (!is_move) {
            touch_down_ = true;
            touch_down_us_ = now_us;
            const bool in_cand_bar = (y >= lm.candidateBarRect.y &&
                                      y < lm.candidateBarRect.y + lm.candidateBarRect.h &&
                                      kbd_.candidateCount() > 0u);
            if (in_cand_bar) {
                cand_swiping_ = true;
                cand_down_x_ = x;
                cand_down_y_ = y;
                return true;
            }
            int rx = 0, ry = 0, rw = 0, rh = 0;
            if (sticky_keyboard::hitTestKeyRect(kbd_, x, y, rx, ry, rw, rh)) {
                pressed_rect_ = {(int16_t)rx, (int16_t)ry, (int16_t)rw, (int16_t)rh, true};
                request_draw();
            }
        } else {
            return true;
        }

        const ModalLayout ml = computeModalLayout(kbd_top, chip_count_);

        /* 1. Header taps: Back (cancel) / Check (confirm) */
        if (y <= ml.hdr_h) {
            if (hit_header_back(x, y, ml.hdr_h)) {
                close(false);
                return true;
            }
            if (x >= W - 96) {
                commit_and_close();
                return true;
            }
            return true;
        }

        /* 2. Quick chips */
        if (chip_count_ > 0 && ml.chip_h > 0 &&
            y >= ml.chip_y && y < ml.chip_y + ml.chip_h && x >= 0 && x < W) {
            const int cw = W / chip_count_;
            if (cw > 0) {
                int idx = x / cw;
                if (idx >= chip_count_) idx = chip_count_ - 1;
                if (idx >= 0) {
                    kbd_.appendSymbolUtf8(chips_[idx]);
                    enforce_max_bytes();
                    request_draw();
                }
            }
            return true;
        }

        /* 3. Input box clear icon */
        if (y >= ml.input_y && y < ml.input_y + ml.input_h && x >= W - 64) {
            const bool has_txt = (kbd_.text() && kbd_.text()[0]) ||
                                 (kbd_.preedit() && kbd_.preedit()[0]);
            if (has_txt) {
                kbd_.clearPreedit();
                kbd_.setText("");
                request_draw();
            }
            return true;
        }

        /* 4. Keyboard touch */
        if (y >= kbd_top) {
            int8_t grp = 0;
            int res = sticky_keyboard::handleUnifiedTouch(kbd_, grp, x, y, W, H, nullptr, true);
            if (res == 1) {
                commit_and_close();
                return true;
            } else if (res == -1) {
                close(false);
                return true;
            }
            enforce_max_bytes();
            request_draw();
            return true;
        }

        return true;
    }

    struct ModalLayout {
        int hdr_h;
        int chip_y;
        int chip_h;
        int input_y;
        int input_h;
        int body_top;
        int body_bot;
    };

    static ModalLayout computeModalLayout(int kbd_top, int chip_count)
    {
        ModalLayout m{};
        if (kbd_top < 200) {
            /* Compact landscape layout (e.g. 800x480 where kbd_top == 132): prevent header/chip collision */
            m.hdr_h = 50;
            if (chip_count > 0) {
                m.chip_y = 52;
                m.chip_h = 34;
                m.input_y = 88;
                m.input_h = std::max(36, kbd_top - 92);
            } else {
                m.chip_y = 0;
                m.chip_h = 0;
                m.input_y = 60;
                m.input_h = std::max(44, kbd_top - 64);
            }
            m.body_top = 0;
            m.body_bot = 0;
        } else {
            m.hdr_h = 66;
            m.input_h = 54;
            m.input_y = kbd_top - 60;
            m.chip_h = (chip_count > 0) ? 48 : 0;
            m.chip_y = kbd_top - 64 - m.chip_h;
            m.body_top = m.hdr_h + 14;
            m.body_bot = (chip_count > 0) ? (m.chip_y - 8) : (m.input_y - 10);
        }
        return m;
    }

private:
    void enforce_max_bytes()
    {
        const char *cur = kbd_.text();
        if (!cur || strlen(cur) <= max_bytes_) return;
        char clamped[512] = {};
        size_t cap = std::min<size_t>(max_bytes_ + 1u, sizeof(clamped));
        copy_utf8_safe_kbd(clamped, cap, cur);
        kbd_.setText(clamped);
    }

    void commit_and_close()
    {
        if (kbd_.preedit() && kbd_.preedit()[0]) {
            kbd_.pressSpace();
        }
        char final_buf[512] = {};
        const char *raw = kbd_.text() ? kbd_.text() : "";
        size_t cap = sizeof(final_buf);
        if (max_bytes_ + 1 < cap) cap = max_bytes_ + 1;
        copy_utf8_safe_kbd(final_buf, cap, raw);
        if (final_buf[0] && sticky_settings_kb_learning()) {
            learner_.learnSentMessage(final_buf);
            nvs_handle_t nh = 0;
            if (nvs_open("taurus_ime", NVS_READWRITE, &nh) == ESP_OK) {
                char *buf = static_cast<char *>(heap_caps_calloc(1, 2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                if (!buf) buf = static_cast<char *>(calloc(1, 2048));
                if (buf) {
                    if (kbd_.exportMru(buf, 2048) > 0) nvs_set_str(nh, "mru_v2", buf);
                    else nvs_erase_key(nh, "mru_v2");
                    buf[0] = '\0';
                    if (learner_.exportCsv(buf, 2048) > 0) nvs_set_str(nh, "ctx_v1", buf);
                    else nvs_erase_key(nh, "ctx_v1");
                    nvs_commit(nh);
                    heap_caps_free(buf);
                }
                nvs_close(nh);
            }
        }
        ConfirmCb cb = on_confirm_;
        void *ctx = user_ctx_;
        close(false);
        if (cb) cb(final_buf, ctx);
    }

    bool open_ = false;
    char title_[48] = {};
    size_t max_bytes_ = 128;
    char chips_[6][16] = {};
    int chip_count_ = 0;
    ConfirmCb on_confirm_ = nullptr;
    void *user_ctx_ = nullptr;

    sticky_keyboard::AdaptiveKeyboard kbd_;
    taurus_phrase::ContextLearner learner_;
    sticky_perf::DirtyRect pressed_rect_ = {};
    bool touch_down_ = false;
    int64_t touch_down_us_ = 0;
    bool cand_swiping_ = false;
    int cand_down_x_ = 0;
    int cand_down_y_ = 0;
};

inline ToolboxKbdModal &modal()
{
    static ToolboxKbdModal inst;
    return inst;
}

}  // namespace toolbox_kbd
}  // namespace muse_eink
