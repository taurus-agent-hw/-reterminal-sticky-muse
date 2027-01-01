/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#pragma once
/* What the e-ink face (muse_eink_ui.cpp) and Settings (muse_eink_settings.cpp) share. */
#include <cmath>
#include <FreeInkApp.h>
#include <FreeInkUIDisplayTarget.h>
#include "muse_eink_text.h"

namespace muse_eink {

using freeink::ui::Color;
using freeink::ui::FontId;
using freeink::ui::Paint;
using freeink::ui::Rect;

using App = freeink::ui::FreeInkApp<160, 96>;
using Screen = App::ScreenType;

/* The DisplayTarget's font slots: the LVGL UI's fonts. */
enum : FontId { FONT_UNSCII8, FONT_UNSCII16, FONT_M14, FONT_M16, FONT_M20, FONT_M28, FONT_M84, FONT_M36 };
/* Semantic font aliases for consistent CJK sharpness and maintenance across screens.
 * Avoid FONT_M14 for Chinese text: Unifont 16x16 bitmap crushed to 14 px loses legibility. */
static constexpr FontId FONT_CAPTION = FONT_M16;
static constexpr FontId FONT_BODY    = FONT_M20;
static constexpr FontId FONT_TITLE   = FONT_M28;

/* Action ids: the face's are below 100, Settings' from 100. */
enum : freeink::ui::ActionId { ACTION_SETTINGS_BASE = 100 };

extern App *g_app;
extern int g_w, g_h;
freeink::ui::DisplayTarget *target(void);

/* Drawing in the LVGL UI's terms: text by its pen position or centred. */
int text_width(FontId font, const char *text, int letter_space = 0);
int line_height(FontId font);
void draw_text(int x, int y, FontId font, const char *text, Color color = Color::Black, int letter_space = 0);
void draw_text_centered(int cx, int y, FontId font, const char *text, Color color = Color::Black,
                        int letter_space = 0);
/* Compact vector status icons (thermometer, droplet, battery). */
void draw_icon_temp(int x, int y, Color color = Color::Black);
void draw_icon_hum(int x, int y, Color color = Color::Black);
void draw_icon_batt(int x, int y, int pct, Color color = Color::Black);
void draw_icon_lock(int x, int y, Color color = Color::Black);
void shear_rect_oblique(int x, int y, int w, int h, int shear_px = 4);
/* Shared official pixel-art mascot renderer (reuses s_art / render_art). */
void draw_muse_avatar_at(int cx, int cy, int px);
bool sticky_settings_show_top_batt(void);
void sticky_settings_set_show_top_batt(bool show);
bool sticky_settings_show_top_wifi(void);
void sticky_settings_set_show_top_wifi(bool show);
bool muse_is_wifi_connected(void);
/* Shared icon & scaled CJK helpers reused across Home, HA, and Sleep Calendar. */
enum class WifiBadgeState : uint8_t { Connected, Connecting, Disconnected };
void draw_wifi_badge(int cx, int cy, int r, WifiBadgeState st, Color color = Color::Black);
void draw_weather_icon(int cx, int cy, int r, const char *summary, Color color = Color::Black);
void draw_raindrop_icon(int x, int y, int sz, Color color = Color::Black);
void draw_indoor_icon(int cx, int cy, int r, Color color = Color::Black);
void draw_frame_icon(freeink::ui::DisplayTarget *t, int cx, int cy, int r);
/* Shared circular refresh icon used by HA, Stocks, and Weather headers. */
inline void draw_vec_refresh(freeink::ui::DisplayTarget *t, int cx, int cy, int r)
{
    if (!t) return;
    Paint ink = Paint::solid(Color::Black);
    const int steps = 36;
    for (int i = 0; i < steps; ++i) {
        float a = -0.35f + (float)i * 4.85f / (float)steps;
        int x = cx + (int)lroundf((float)r * cosf(a));
        int y = cy + (int)lroundf((float)r * sinf(a));
        t->fill(Rect{(int16_t)(x - 1), (int16_t)(y - 1), 2, 2}, ink);
    }
    t->line(freeink::ui::Point{(int16_t)(cx + r - 2), (int16_t)(cy - 9)},
            freeink::ui::Point{(int16_t)(cx + r + 1), (int16_t)(cy - 2)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx + r + 1), (int16_t)(cy - 2)},
            freeink::ui::Point{(int16_t)(cx + r - 7), (int16_t)(cy - 2)}, 2, ink);
}
void draw_cjk_scaled_centered(int cx, int cy, int target_px, const char *utf8,
                              Color color = Color::Black, int gap = 4);
void ha_short_label_2chars(const char *src, char *out, size_t cap);
/* Scaled crisp mixed TTF + CJK text helpers (exact 1:1 TTF at target px + crisp CJK scaling). */
int text_width_sized(uint16_t px, const char *text);
int line_height_sized(uint16_t px);
void draw_text_sized(int x, int y, uint16_t px, const char *text, Color color = Color::Black);
void draw_text_centered_sized(int cx, int y, uint16_t px, const char *text, Color color = Color::Black);
int count_wrapped_sized(int max_w, uint16_t px, const char *text);
void fit_utf8_sized(uint16_t px, const char *src, int max_w, char *dst, size_t cap);
int draw_wrapped_sized(int x, int y, int max_w, int line_h, int max_lines, uint16_t px,
                       const char *text, Color color = Color::Black);
/* Word-wrapped into w px, at most max_lines, the last ending in "..." if
 * there's more. Returns the lines drawn. */
int draw_wrapped(int x, int y, int w, FontId font, const char *text, int max_lines, int line_space,
                 bool center, Color color = Color::Black);
int wrapped_lines(int w, FontId font, const char *text);
/* LVGL's LV_SYMBOL_* (lv_symbol_def.h): FontAwesome codepoints, drawn in
 * the Montserrat slots' chain as LVGL's own fonts draw them. */
#define LV_SYMBOL_WIFI "\xEF\x87\xAB"
#define LV_SYMBOL_BLUETOOTH "\xEF\x8A\x93"
#define LV_SYMBOL_OK "\xEF\x80\x8C"
#define LV_SYMBOL_LEFT "\xEF\x81\x93"
#define LV_SYMBOL_CHARGE "\xEF\x83\xA7"
#define LV_SYMBOL_EYE_CLOSE "\xEF\x81\xB0"
#define LV_SYMBOL_POWER "\xEF\x80\x91"
#define LV_SYMBOL_REFRESH "\xEF\x80\xA1"
#define LV_SYMBOL_EDIT "\xEF\x8C\x84"
#define LV_SYMBOL_HOME "\xEF\x80\x95"
#define LV_SYMBOL_BATTERY_FULL "\xEF\x89\x80"
#define LV_SYMBOL_VOLUME_MAX "\xEF\x80\xA8"

/* The fonts (muse_eink_fonts.cpp), into the target's slots. */
bool fonts_init(freeink::ui::DisplayTarget &target);
bool font_has_glyph(uint32_t cp);

/* Settings (muse_eink_settings.cpp), drawn in place of the face. */
void settings_setup(App &app);
void settings_screen(Screen &screen);
bool settings_in_subpage(void);
bool settings_back(void);           /* false at its home page */
void settings_home(void);
bool settings_tick(void);           /* true when its page needs drawing again */
bool settings_typing(void);         /* the keyboard is up: swipes don't leave */
bool settings_keyboard_changed(void); /* rebuild key IDs before draining more input */
void settings_scroll(int dy);       /* a vertical swipe of dy px */
bool settings_handle_key(bool is_up);
const char *sticky_sleep_block_reason(void);

/* Shared list scroll clamp & UTF-8 pixel-width truncation helpers. */
inline int scroll_step(int cur, int content_h, int view_h, int dir)
{
    int max_scroll = content_h - view_h;
    if (max_scroll <= 0) return 0;
    int delta = (view_h * 2) / 3;
    if (delta < 40) delta = 40;
    int to = cur + (dir < 0 ? delta : -delta);
    if (to < 0) to = 0;
    if (to > max_scroll) to = max_scroll;
    return to;
}

inline void fit_utf8_text(FontId font, const char *src, int max_w, char *dst, size_t cap)
{
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src || !src[0]) return;
    size_t slen = strlen(src);
    if (text_width(font, src) <= max_w && slen < cap) {
        memcpy(dst, src, slen + 1);
        return;
    }
    if (cap <= 4) {
        size_t dots = cap - 1;
        memset(dst, '.', dots);
        dst[dots] = '\0';
        return;
    }
    char probe[96];
    size_t max_prefix = sizeof(probe) - 5;
    if (cap - 4 < max_prefix) max_prefix = cap - 4;
    size_t len = slen < max_prefix ? slen : max_prefix;
    while (len > 0) {
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) len--;
        if (len == 0) break;
        memcpy(probe, src, len);
        memcpy(probe + len, "...", 4);
        if (text_width(font, probe) <= max_w) {
            memcpy(dst, probe, len + 4);
            return;
        }
        len--;
    }
    memcpy(dst, "...", 4);
}

/* From a handler: draw again as soon as the current refresh is done. */
void request_draw(void);
void request_clean_refresh(void);
void request_weighted_refresh(uint16_t weight);
/* Fence old-page touches until the replacement page is presented. */
void navigation_changed(void);
void request_face(void);

inline bool hit_header_back(int16_t x, int16_t y, int hdr_h = 66)
{
    return y <= hdr_h && x <= 104;
}

void muse_ui_open_settings(void);
void muse_ui_open_settings_from_toolbox(void);
void muse_ui_close_settings(void);

}  // namespace muse_eink
