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

/*
 * Settings on e-paper: muse_settings_ui.c's pages, rows and wording, drawn
 * with FreeInk. Each page is drawn whole from what its tick last read, in the
 * LVGL UI's 330 px column of cards. Two things suit the panel better than a
 * copy would: a page longer than the screen moves a screenful per vertical
 * swipe rather than scrolling under the finger, and a slider takes the value
 * where it's tapped rather than following a drag.
 */

#include <algorithm>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_timer.h"

#include "muse_eink_priv.h"
#include "muse_eink_util.h"
#include "taurus/sticky_toolbox_kbd.h"
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
#include "sticky_env_rtc.h"
#include "muse_clock.h"
#include <time.h>
extern "C" void muse_eink_taurus_clear_all_history(void);
#include "muse_sticky_push.h"
#include "muse_sd_worker.h"
#include "muse_eink_stocks.h"
#include "muse_eink_ha.h"
#include "esp_app_desc.h"
#endif

extern "C" {
#include "muse_audio.h"
#include "muse_battery.h"
#include "muse_ble.h"
#include "muse_board.h"
#include "muse_chat.h"
#include "muse_input.h"
#include "muse_link.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_text.h"
#include "muse_ui.h"
#include "muse_voice.h"
#include "muse_wifi.h"
#include "network_proxy.h"
}

namespace muse_eink {

using freeink::ui::ActionEvent;
using freeink::ui::ActionId;

/* Responsive layout helpers: 330 px column in 480x800 portrait, 560 px in 800x480 landscape. */
static inline int16_t settings_hdr_h() { return (g_w > g_h) ? 54 : 72; }
static inline Rect settings_back_rect() { return Rect{0, 0, 88, settings_hdr_h()}; }
static inline int16_t settings_list_w() {
    return (int16_t)((g_w > g_h) ? std::min(560, g_w - 80) : 330);
}
static inline int16_t settings_list_top() {
    return (int16_t)(settings_hdr_h() + ((g_w > g_h) ? 8 : 12));
}
static inline int settings_pad_bottom() { return (g_w > g_h) ? 32 : 110; }
#define LIST_W (settings_list_w())
#define BACK (settings_back_rect())
#define TITLE_Y (BACK.y + (BACK.height - line_height(FONT_M20)) / 2)
#define LIST_TOP (settings_list_top())
#define ROW_H 58
#define INFO_H 44
#define GAP 10
#define PAD_BOTTOM (settings_pad_bottom())
#define MAX_APS 12
#define SHOWN_MAX 96
#define TEXT_MAX (MUSE_TOKEN_MAX + 1)

enum Page { HOME, NETWORK, DISPLAY_CFG, WIFI, HATCH, BLE, SOUND, SLEEP, KEYBOARD, ENV_SENSORS, MAINT, BATTERY, POWER, CLOCK, PROXY, TEXT, PAGE_COUNT };

enum : ActionId {
    ACT_NAV = ACTION_SETTINGS_BASE,
    ACT_BACK,
    ACT_WIFI_SW,
    ACT_WIFI_SCAN,
    ACT_WIFI_AP,
    ACT_WIFI_SAVED,
    ACT_WIFI_OTHER,
    ACT_HATCH_RESET,
    ACT_HATCH_HOST,
    ACT_HATCH_VM,
    ACT_HATCH_TOKEN,
    ACT_HATCH_SDK,
    ACT_HATCH_TEST,
    ACT_BLE_SW,
    ACT_BLE_FORGET,
    ACT_SPK_SW,
    ACT_VOLUME,
    ACT_GAIN,
    ACT_SLEEP_CHOICE,
    ACT_SLEEP_NOW,
    ACT_STICKY_DS_MODE,
    ACT_STICKY_DS_STYLE,
    ACT_STICKY_DS_CADENCE,
    ACT_STICKY_DS_SYNC_MODE,
    ACT_STICKY_PUSH_WAKE,
    ACT_STICKY_USB_TEMP_OFF,
    ACT_CLK_ADJ,
    ACT_CLK_SAVE,
    ACT_CLEAR_HIST,
    ACT_STICKY_DND_TOGGLE,
    ACT_STICKY_DND_START,
    ACT_STICKY_DND_END,
    ACT_STICKY_DND_URGENT,
    ACT_STICKY_KB_FUZZY,
    ACT_STICKY_KB_LEARN,
    ACT_STICKY_KB_CAND,
    ACT_STICKY_ALERT_TEMP,
    ACT_STICKY_ALERT_HUM,
    ACT_STICKY_SENSORS_IV,
    ACT_STICKY_LAN_DISC,
    ACT_STICKY_CLEAR_MRU,
    ACT_STICKY_BZ_MUTE,
    ACT_STICKY_TOP_BATT,
    ACT_STICKY_TOP_WIFI,
    ACT_STICKY_SAVE_IMG,
    ACT_STICKY_CLEAR_IMG,
    ACT_STICKY_SYNC_SD,
    ACT_STICKY_CLEAR_HIST,
    ACT_BATT_RESET,
    ACT_POWER_OFF,
    ACT_TEXT_SHOW,
    ACT_KB_KEY,
    ACT_KB_SHIFT,
    ACT_KB_MODE,
    ACT_KB_DEL,
    ACT_KB_OK,
    ACT_KB_LANG,
    ACT_WIFI_PROXY,
    ACT_PROXY_MODE,
    ACT_PROXY_FIELD,
    ACT_PROXY_SAVE,
    ACT_LAST,
};

static Page s_page = HOME;
static int s_scroll;            /* how far the page's list has moved up */
static int s_content_h;         /* the list's height, as last drawn */
static bool s_changed;

/* Text that changed since the page was last drawn makes it draw again. */
static void set_text(char *dst, size_t cap, const char *text)
{
    char shown[SHOWN_MAX];
    text = muse_text_showable(text, shown, sizeof(shown));
    if (strncmp(dst, text, cap) != 0) {
        strlcpy(dst, text, cap);
        s_changed = true;
    }
}
#define SET(dst, text) set_text(dst, sizeof(dst), text)

static void set_flag(bool *dst, bool v)
{
    if (*dst != v) {
        *dst = v;
        s_changed = true;
    }
}

/* ─── Drawing: the LVGL page's column, top down ─────────────────────────── */

struct Column {
    Screen *screen;
    int x, y;           /* the next item's top, on screen */
};

static freeink::ui::DrawTarget &T(Column &c)
{
    return c.screen->target();
}

static bool flashing(Column &c, ActionId action, int16_t value)
{
    return c.screen->frame().stateFor(action, value) & freeink::ui::StateFocused;
}

static bool visible(int y, int h)
{
    return y + h > LIST_TOP && y < g_h;
}

static void hit(Column &c, int y, int h, ActionId action, int16_t value)
{
    if (!visible(y, h)) return;
    int top = y < LIST_TOP ? LIST_TOP : y;
    c.screen->frame().hit(Rect{(int16_t)c.x, (int16_t)top, LIST_W, (int16_t)(y + h - top)}, action, value);
}

/* A card: outlined, and inked in while a tap on it shows. Returns the colour
 * of text on it. */
static Color card(Column &c, int h, bool pressed)
{
    Rect r{(int16_t)c.x, (int16_t)c.y, LIST_W, (int16_t)h};
    if (pressed) {
        T(c).fill(r, Paint::solid(Color::Black), 18);
        return Color::White;
    }
    T(c).stroke(r, Paint::solid(Color::Black), 2, 18);
    return Color::Black;
}

static void advance(Column &c, int h)
{
    c.y += h + GAP;
}

static int note_height(const char *text)
{
    return wrapped_lines(LIST_W, FONT_M16, text) * line_height(FONT_M16);
}

/* Only variable-height notes move the hit regions below them. */
static bool set_note(char *dst, size_t cap, const char *text)
{
    int old_h = note_height(dst);
    set_text(dst, cap, text);
    return old_h != note_height(dst);
}
#define SET_NOTE(dst, text) set_note(dst, sizeof(dst), text)

/* Text cut to w px, ending in dots, as LONG_MODE_DOTS. */
static void fit(char *out, size_t cap, const char *text, FontId font, int w)
{
    if (!cap) return;
    size_t n = utf8_prefix_bytes(text, cap - 1);
    memcpy(out, text, n);
    out[n] = 0;
    sanitize_utf8(out);
    if (text_width(font, out) <= w) return;
    size_t room = cap > 3 ? cap - 4 : 0;
    n = utf8_prefix_bytes(out, room);
    out[n] = 0;
    while (n && text_width(font, out) + text_width(font, "...") > w) {
        n = utf8_pop_bytes(out, n);
        out[n] = 0;
    }
    strlcat(out, "...", cap);
}

static void note(Column &c, const char *text)
{
    if (!text[0]) return;
    int h = note_height(text);
    if (visible(c.y, h)) draw_wrapped(c.x, c.y, LIST_W, FONT_M16, text, 40, 0, true);
    advance(c, h);
}

static void row(Column &c, const char *icon, const char *text, const char *value, ActionId action,
                int16_t value_id = 0, bool selected = false)
{
    bool tappable = action != 0;
    if (visible(c.y, ROW_H)) {
        bool pressed = tappable && flashing(c, action, value_id);
        if (selected && !pressed) {
            /* The current choice, on e-paper (muse_settings_ui.c's tick_sleep). */
            T(c).fill(Rect{(int16_t)c.x, (int16_t)c.y, LIST_W, ROW_H}, Paint::dither(Color::LightGray), 18);
        }
        Color ink = card(c, ROW_H, pressed);
        int x = c.x + 16, ty = c.y + (ROW_H - line_height(FONT_M20)) / 2;
        if (icon) {
            draw_text(x, ty, FONT_M20, icon, ink);
            x += text_width(FONT_M20, icon) + 12;
        }
        char v[SHOWN_MAX] = "";
        int vw = 0;
        if (value && value[0]) {
            fit(v, sizeof(v), value, FONT_M16, 130);
            vw = text_width(FONT_M16, v);
        }
        char t[SHOWN_MAX];
        fit(t, sizeof(t), text, FONT_M20, c.x + LIST_W - 16 - x - (vw ? vw + 12 : 0));
        draw_text(x, ty, FONT_M20, t, ink);
        if (vw) draw_text(c.x + LIST_W - 16 - vw, c.y + (ROW_H - line_height(FONT_M16)) / 2, FONT_M16, v, ink);
    }
    if (tappable) hit(c, c.y, ROW_H, action, value_id);
    advance(c, ROW_H);
}

static void switch_row(Column &c, const char *text, bool on, ActionId action)
{
    if (visible(c.y, ROW_H)) {
        Color ink = card(c, ROW_H, flashing(c, action, 0));
        draw_text(c.x + 16, c.y + (ROW_H - line_height(FONT_M20)) / 2, FONT_M20, text, ink);
        /* LVGL's switch: 60 x 32, its knob at the end it's switched to. */
        Rect sw{(int16_t)(c.x + LIST_W - 16 - 60), (int16_t)(c.y + (ROW_H - 32) / 2), 60, 32};
        Paint p = Paint::solid(ink);
        if (on) T(c).fill(sw, p, 16);
        else T(c).stroke(sw, p, 2, 16);
        int kx = on ? sw.x + 60 - 28 : sw.x + 4;
        T(c).fill(Rect{(int16_t)kx, (int16_t)(sw.y + 4), 24, 24},
                  Paint::solid(on ? (ink == Color::Black ? Color::White : Color::Black) : ink), 12);
    }
    hit(c, c.y, ROW_H, action, 0);
    advance(c, ROW_H);
}

static void button(Column &c, const char *text, ActionId action, int16_t value_id = 0)
{
    if (visible(c.y, ROW_H)) {
        Color ink = card(c, ROW_H, flashing(c, action, value_id));
        draw_text_centered(c.x + LIST_W / 2, c.y + (ROW_H - line_height(FONT_M20)) / 2, FONT_M20, text, ink);
    }
    hit(c, c.y, ROW_H, action, value_id);
    advance(c, ROW_H);
}

static void info_row(Column &c, const char *text, const char *value)
{
    if (visible(c.y, INFO_H)) {
        card(c, INFO_H, false);
        int ty = c.y + (INFO_H - line_height(FONT_M16)) / 2;
        draw_text(c.x + 16, ty, FONT_M16, text);
        char v[SHOWN_MAX];
        fit(v, sizeof(v), value, FONT_M16, 160);
        draw_text(c.x + LIST_W - 16 - text_width(FONT_M16, v), ty, FONT_M16, v);
    }
    advance(c, INFO_H);
}

/* Label and value on a line, the slider under them: a tap sets the value
 * there, one of `steps + 1` stops from lo. */
static void slider(Column &c, const char *text, const char *value, int lo, int hi, int v, ActionId action)
{
    const int h = 76;
    int bar_x = c.x + 8 + 10, bar_w = LIST_W - 16 - 20, bar_y = c.y + 6 + 40;
    if (visible(c.y, h)) {
        draw_text(c.x + 8, c.y + 6, FONT_M20, text);
        draw_text(c.x + LIST_W - 8 - text_width(FONT_M20, value), c.y + 6, FONT_M20, value);
        Rect bar{(int16_t)bar_x, (int16_t)bar_y, (int16_t)bar_w, 12};
        T(c).stroke(bar, Paint::solid(Color::Black), 1, 6);
        int fill = hi > lo ? (v - lo) * bar_w / (hi - lo) : 0;
        if (fill > 0) T(c).fill(Rect{bar.x, bar.y, (int16_t)fill, 12}, Paint::solid(Color::Black), 6);
        int kx = bar_x + fill;
        T(c).fill(Rect{(int16_t)(kx - 12), (int16_t)(bar_y + 6 - 12), 24, 24}, Paint::solid(Color::White), 12);
        T(c).stroke(Rect{(int16_t)(kx - 12), (int16_t)(bar_y + 6 - 12), 24, 24}, Paint::solid(Color::Black), 2, 12);
    }
    /* A stop per value, each as wide as its share of the bar. */
    int n = hi - lo + 1;
    for (int i = 0; i < n && visible(c.y, h); i++) {
        int x0 = bar_x + (2 * i - 1) * bar_w / (2 * (n - 1 > 0 ? n - 1 : 1));
        int x1 = bar_x + (2 * i + 1) * bar_w / (2 * (n - 1 > 0 ? n - 1 : 1));
        if (i == 0) x0 = c.x;
        if (i == n - 1) x1 = c.x + LIST_W;
        int top = bar_y - 22 < LIST_TOP ? LIST_TOP : bar_y - 22;
        c.screen->frame().hit(Rect{(int16_t)x0, (int16_t)top, (int16_t)(x1 - x0), (int16_t)(bar_y + 34 - top)}, action,
                              (int16_t)(lo + i));
    }
    advance(c, h);
}

/* ─── The pages' state, read by their ticks ─────────────────────────────── */

/* Home. */
static char s_home_wifi[48], s_home_hatch[48], s_home_ble[16], s_home_sound[24], s_home_sleep[24], s_home_battery[24],
    s_about[96];

/* Wi-Fi. */
static char s_wifi_status[128];
static bool s_wifi_on, s_wifi_scanning;
static muse_wifi_ap_t s_aps[MAX_APS];
static int s_ap_n;
static char s_ap_vals[MAX_APS][16];
static uint32_t s_shown_scan_gen = UINT32_MAX;
static bool s_scan_empty;
static muse_wifi_saved_t s_saved[MUSE_WIFI_SAVED_MAX];
static char s_saved_vals[MUSE_WIFI_SAVED_MAX][24];
static int s_saved_n = -1;
static int s_forget_armed = -1;
static int64_t s_forget_armed_us;
static char s_join_ssid[MUSE_SSID_MAX + 1];
static char s_mac[18];

/* Proxy. */
static char s_proxy_ssid[MUSE_SSID_MAX + 1], s_proxy_mode[32], s_proxy_port[6], s_proxy_status[96];
static network_proxy_config_t s_proxy_edit;
static bool s_proxy_saving;

/* Muse. */
static char s_link_status[128], s_link_reset_lbl[24] = "Reset pairing", s_hatch_status[128];
static char s_hatch_host[MUSE_HOST_MAX + 1], s_hatch_vm[MUSE_VM_MAX + 1], s_hatch_token[16], s_hatch_sdk[24];
static int64_t s_link_reset_armed_us, s_sdk_token_bad_us, s_host_bad_us, s_token_bad_us;

/* Bluetooth. */
static char s_ble_status[96];
static bool s_ble_on;
static int64_t s_ble_forgot_until_us;

/* Sound. */
static int s_volume, s_gain_db;
static bool s_speaker_on;

/* Sleep. */
static const int SLEEP_CHOICES[] = {0, 30, 60, 120, 300, 600};
static const char *const SLEEP_NAMES[] = {"永不", "30 秒", "1 分鐘", "2 分鐘", "5 分鐘", "10 分鐘"};
#define SLEEP_COUNT (int)(sizeof(SLEEP_CHOICES) / sizeof(SLEEP_CHOICES[0]))
static int s_sleep_cur = -1;

/* Battery. */
static char s_batt_status[96], s_batt_level[32], s_batt_drain[32], s_batt_full[24], s_batt_off[16], s_batt_slept[16],
    s_batt_wakes[16], s_batt_busy[16], s_batt_awake[96];
static int64_t s_batt_shown_us;

/* Text entry. */
typedef void (*text_done_cb_t)(const char *text);
static char *s_text;            /* the field, TEXT_MAX bytes, wiped after use */
static char s_text_title[SHOWN_MAX], s_text_hint[64];
static size_t s_text_max;
static bool s_text_password, s_text_reveal;
static text_done_cb_t s_text_done;
static Page s_text_back;
static freeink::ui::KeyboardEntry s_entry;
static const freeink::ui::KeyboardLayout *s_keyboard_frame;

static const freeink::ui::KeyboardLayout &keyboard_for_frame(void)
{
    s_keyboard_frame = &freeink::ui::builtinKeyboardLayout(s_entry.layout, s_entry.shifted, s_entry.symbols,
                                                          s_entry.numberRow, /*langKey=*/true);
    return *s_keyboard_frame;
}

bool settings_keyboard_changed(void)
{
    return s_page == TEXT && s_keyboard_frame &&
           s_keyboard_frame != &freeink::ui::builtinKeyboardLayout(s_entry.layout, s_entry.shifted, s_entry.symbols,
                                                                   s_entry.numberRow, /*langKey=*/true);
}

static const char *sleep_name(int secs)
{
    for (int i = 0; i < SLEEP_COUNT; i++) {
        if (SLEEP_CHOICES[i] == secs) return SLEEP_NAMES[i];
    }
    return "自訂";
}

/* ─── Navigation ────────────────────────────────────────────────────────── */

static void show(Page p)
{
    if (p == s_page) return;
    navigation_changed();
    s_page = p;
    s_scroll = 0;
    s_changed = true;
    if (p == WIFI) {
        s_shown_scan_gen = UINT32_MAX;
        s_saved_n = -1;
        s_forget_armed = -1;
    } else if (p == HATCH) {
        s_link_reset_armed_us = 0;
        strlcpy(s_link_reset_lbl, "Reset pairing", sizeof(s_link_reset_lbl));
    } else if (p == BATTERY) {
        s_batt_shown_us = 0;
    }
    settings_tick();   /* fill it in now, not at the next tick */
}

static void settings_secure_zero(void *p, size_t n)
{
    muse_eink_util::secure_zero(p, n);
}

static void close_text(void)
{
    if (s_text) settings_secure_zero(s_text, TEXT_MAX);   /* don't leave secrets around */
    show(s_text_back);
}

static void open_text(const char *title, const char *initial, bool password, size_t max_len, const char *hint,
                      text_done_cb_t done, Page back)
{
    if (!s_text) s_text = (char *)calloc(1, TEXT_MAX);
    if (!s_text) return;
    char shown[SHOWN_MAX];
    strlcpy(s_text_title, muse_text_showable(title ? title : "", shown, sizeof(shown)), sizeof(s_text_title));
    strlcpy(s_text_hint, hint ? hint : "", sizeof(s_text_hint));
    s_text_max = max_len < TEXT_MAX - 1 ? max_len : TEXT_MAX - 1;
    strlcpy(s_text, initial ? initial : "", s_text_max + 1);
    s_entry.attach(s_text, s_text_max + 1);
    s_text_password = password;
    s_text_reveal = false;
    s_text_done = done;
    s_text_back = back;
    show(TEXT);
}

bool settings_in_subpage(void)
{
    return s_page != HOME;
}

bool settings_back(void)
{
    if (s_page == TEXT) {
        close_text();
        return true;
    }
    if (s_page == PROXY) {
        network_proxy_wipe(&s_proxy_edit, sizeof(s_proxy_edit));
        show(WIFI);
        return true;
    }
    if (s_page == WIFI || s_page == HATCH || s_page == BLE) {
        show(NETWORK);
        return true;
    }
    if (s_page == BATTERY || s_page == CLOCK || s_page == POWER) {
        show(MAINT);
        return true;
    }
    if (s_page != HOME) {
        show(HOME);
        return true;
    }
    return false;
}

void settings_home(void)
{
    network_proxy_wipe(&s_proxy_edit, sizeof(s_proxy_edit));
    if (s_page == TEXT && s_text) settings_secure_zero(s_text, TEXT_MAX);
    show(HOME);
}

bool settings_typing(void)
{
    return s_page == TEXT;   /* a sloppy swipe mustn't lose the text */
}

void settings_scroll(int dy)
{
    if (s_page == TEXT) return;
    int view = g_h - LIST_TOP;
    int to = scroll_step(s_scroll, s_content_h + PAD_BOTTOM, view, dy);
    if (to != s_scroll) {
        navigation_changed();
        s_scroll = to;
        s_changed = true;
    }
}

bool settings_handle_key(bool is_up)
{
    if (s_page == TEXT) return false;
    settings_scroll(is_up ? 1 : -1);
    return true;
}

/* ─── Handlers ──────────────────────────────────────────────────────────── */

static void on_wifi_pass(const char *pass) { muse_settings_set_wifi(s_join_ssid, pass); }

static void on_other_ssid(const char *ssid)
{
    if (!ssid[0]) return;
    strlcpy(s_join_ssid, ssid, sizeof(s_join_ssid));
    open_text(ssid, "", true, MUSE_PASS_MAX, "Empty if it's open", on_wifi_pass, WIFI);
}

static void on_hatch_host_done(const char *text)
{
    s_host_bad_us = muse_settings_set_hatch_host(text) ? 0 : esp_timer_get_time();
}
static void on_hatch_vm_done(const char *text) { muse_settings_set_hatch_vm(text); }

static void on_hatch_token_done(const char *text)
{
    if (text[0]) s_token_bad_us = muse_settings_set_hatch_token(text, false) == ESP_OK ? 0 : esp_timer_get_time();
}

static void on_hatch_sdk_token_done(const char *text)
{
    if (text[0] && !muse_link_sdk_token_set(text)) s_sdk_token_bad_us = esp_timer_get_time();
}

static void proxy_host_done(const char *v) { strlcpy(s_proxy_edit.host, v, sizeof(s_proxy_edit.host)); }
static void proxy_user_done(const char *v) { strlcpy(s_proxy_edit.username, v, sizeof(s_proxy_edit.username)); }
static void proxy_pass_done(const char *v) { strlcpy(s_proxy_edit.password, v, sizeof(s_proxy_edit.password)); }
static void proxy_port_done(const char *v) {
    char *end;
    long port = strtol(v, &end, 10);
    s_proxy_edit.port = *v && !*end && port > 0 && port <= 65535 ? port : 0;
}

static void text_ready(void)
{
    text_done_cb_t done = s_text_done;
    char *text = s_text ? strdup(s_text) : nullptr;
    close_text();
    if (done && text) done(text);
    if (text) {
        settings_secure_zero(text, strlen(text));
        free(text);
    }
}

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
static char s_home_clock[32] = "未校時";
static int s_clk_yr = 2026, s_clk_mon = 12, s_clk_day = 9, s_clk_hr = 12, s_clk_min = 0;
static char s_clk_saved_msg[64] = "";
static int64_t s_clear_hist_armed_us = 0;
static int64_t s_clear_img_arm_us = 0;
static int64_t s_clear_maint_hist_arm_us = 0;
static int64_t s_clear_mru_arm_us = 0;
static char s_clear_hist_lbl[48] = "清空全部對話歷史";

using muse_eink_util::days_in_month;

static int64_t civil_days_utc(int y, unsigned m, unsigned d)
{
    y -= (m <= 2) ? 1 : 0;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}
#endif

static void on_action(const ActionEvent &e, void *)
{
    s_changed = true;
    int64_t now = esp_timer_get_time();
    switch (e.action) {
    case ACT_NAV:
        if (e.value < 0 || e.value >= PAGE_COUNT) break;
        g_app->clearTapFlash();
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        if ((Page)e.value == CLOCK) {
            struct tm ltm{};
            if (muse_clock_local(&ltm)) {
                s_clk_yr = std::clamp(ltm.tm_year + 1900, 1900, 2100);
                s_clk_mon = std::clamp(ltm.tm_mon + 1, 1, 12);
                s_clk_day = std::clamp(ltm.tm_mday, 1, days_in_month(s_clk_yr, s_clk_mon));
                s_clk_hr = std::clamp(ltm.tm_hour, 0, 23);
                s_clk_min = std::clamp(ltm.tm_min, 0, 59);
            } else {
                s_clk_yr = 2026; s_clk_mon = 12; s_clk_day = 9;
                s_clk_hr = 12; s_clk_min = 0;
            }
            s_clk_saved_msg[0] = '\0';
        }
#endif
        show((Page)e.value);
        break;
    case ACT_BACK:
        g_app->clearTapFlash();
        if (!settings_back()) muse_ui_close_settings();
        break;
    case ACT_WIFI_SW: g_app->clearTapFlash(); muse_settings_set_wifi_on(!muse_settings_wifi_on()); break;
    case ACT_WIFI_SCAN: muse_wifi_scan(); break;
    case ACT_WIFI_AP: {
        if (s_page != WIFI || e.value < 0 || e.value >= s_ap_n) break;
        /* A saved network asks again too, in case its password changed. */
        const muse_wifi_ap_t *ap = &s_aps[e.value];
        strlcpy(s_join_ssid, ap->ssid, sizeof(s_join_ssid));
        if (ap->secure) {
            g_app->clearTapFlash();
            open_text(ap->ssid, "", true, MUSE_PASS_MAX, "Password", on_wifi_pass, WIFI);
        } else {
            muse_settings_set_wifi(s_join_ssid, "");
        }
        break;
    }
    case ACT_WIFI_SAVED:
        if (s_page != WIFI || e.value < 0 || e.value >= s_saved_n) break;
        /* Two taps within a few seconds forget a saved network. */
        if (s_forget_armed == e.value && now - s_forget_armed_us < 4000000) {
            muse_wifi_forget(s_saved[e.value].ssid);
            s_forget_armed = -1;
            s_forget_armed_us = 0;
        } else {
            s_forget_armed = e.value;
            s_forget_armed_us = now;
        }
        settings_tick();
        break;
    case ACT_WIFI_PROXY:
        if (s_page != WIFI || e.value < 0 || e.value >= s_saved_n) break;
        strlcpy(s_proxy_ssid, s_saved[e.value].ssid, sizeof(s_proxy_ssid));
        muse_link_wifi_proxy_get(s_proxy_ssid, &s_proxy_edit);
        s_proxy_saving = false;
        s_proxy_status[0] = 0;
        show(PROXY);
        break;
    case ACT_PROXY_MODE:
        if (s_page != PROXY) break;
        s_proxy_edit.type = s_proxy_edit.type == NETWORK_PROXY_OFF ? NETWORK_PROXY_HTTP
            : s_proxy_edit.type == NETWORK_PROXY_HTTP ? NETWORK_PROXY_SOCKS5 : NETWORK_PROXY_OFF;
        if (s_proxy_edit.type == NETWORK_PROXY_OFF) network_proxy_wipe(&s_proxy_edit, sizeof(s_proxy_edit));
        break;
    case ACT_PROXY_FIELD:
        if (s_page != PROXY) break;
        if (e.value == 0) open_text("Proxy server", s_proxy_edit.host, false, NETWORK_PROXY_HOST_MAX, "Host name or IP", proxy_host_done, PROXY);
        if (e.value == 1) open_text("Proxy port", s_proxy_port, false, 5, "1-65535", proxy_port_done, PROXY);
        if (e.value == 2) open_text("Proxy username", s_proxy_edit.username, false, NETWORK_PROXY_AUTH_MAX, "Optional", proxy_user_done, PROXY);
        if (e.value == 3) open_text("Proxy password", s_proxy_edit.password, true, NETWORK_PROXY_AUTH_MAX, "Optional", proxy_pass_done, PROXY);
        break;
    case ACT_PROXY_SAVE:
        if (s_page != PROXY) break;
        if (!network_proxy_valid(&s_proxy_edit)) {
            strlcpy(s_proxy_status, "Check server, port and authentication", sizeof(s_proxy_status));
        } else {
            s_proxy_saving = muse_link_wifi_proxy_set(s_proxy_ssid, &s_proxy_edit);
            strlcpy(s_proxy_status, s_proxy_saving ? "Saving..." : "Busy or network forgotten; try again", sizeof(s_proxy_status));
        }
        break;
    case ACT_WIFI_OTHER:
        g_app->clearTapFlash();
        open_text("Other network", "", false, MUSE_SSID_MAX, "Network name", on_other_ssid, WIFI);
        break;
    case ACT_HATCH_RESET:
        /* Two taps within a few seconds: this wipes Wi-Fi and the Muse app pairing. */
        if (s_link_reset_armed_us && now - s_link_reset_armed_us < 5000000) {
            SET(s_link_reset_lbl, "Resetting...");
            muse_link_reset_setup();
        } else {
            s_link_reset_armed_us = now;
            SET(s_link_reset_lbl, "Tap again to reset");
        }
        break;
    case ACT_HATCH_HOST: {
        char host[MUSE_HOST_MAX + 1];
        muse_settings_hatch_host(host);
        g_app->clearTapFlash();
        open_text("Muse server", host, false, MUSE_HOST_MAX, "Empty for the default", on_hatch_host_done, HATCH);
        break;
    }
    case ACT_HATCH_VM: {
        char vm[MUSE_VM_MAX + 1];
        muse_settings_hatch_vm(vm);
        g_app->clearTapFlash();
        open_text("VM ID", vm, false, MUSE_VM_MAX, "Optional", on_hatch_vm_done, HATCH);
        break;
    }
    case ACT_HATCH_TOKEN:
        g_app->clearTapFlash();
        open_text("Device token", "", true, MUSE_TOKEN_MAX, "Empty keeps the current one", on_hatch_token_done, HATCH);
        break;
    case ACT_HATCH_SDK:
        g_app->clearTapFlash();
        open_text("SDK token", "", true, 48 /* mgst_ and 43 more */, "Empty keeps the current one; a new one restarts",
                  on_hatch_sdk_token_done, HATCH);
        break;
    case ACT_HATCH_TEST: muse_hatch_test(); break;
    case ACT_BLE_SW: g_app->clearTapFlash(); muse_ble_phone_setup(!muse_settings_ble_on()); break;   /* on: the setup window too */
    case ACT_BLE_FORGET:
        g_app->clearTapFlash();
        muse_ble_forget_all();
        s_ble_forgot_until_us = esp_timer_get_time() + 3000000LL;
        if (SET_NOTE(s_ble_status, "Paired phones cleared")) navigation_changed();
        request_draw();
        break;
    case ACT_SPK_SW: g_app->clearTapFlash(); muse_settings_set_speaker_on(!muse_settings_speaker_on()); break;
    case ACT_VOLUME:
        g_app->clearTapFlash();
        muse_settings_set_volume(e.value * 5);
        muse_voice_request_chirp();
        break;
    case ACT_GAIN: g_app->clearTapFlash(); muse_settings_set_mic_gain(e.value * 3); break;
    case ACT_SLEEP_CHOICE:
        g_app->clearTapFlash();
        if (e.value >= 0 && e.value < SLEEP_COUNT) {
            muse_settings_set_sleep_s(SLEEP_CHOICES[e.value]);
        }
        break;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    case ACT_STICKY_DS_STYLE:
        g_app->clearTapFlash();
        sticky_cycle_ds_style();
        show(SLEEP);
        break;
    case ACT_STICKY_DS_MODE:
        g_app->clearTapFlash();
        sticky_cycle_ds_mode();
        request_draw();
        return;
    case ACT_STICKY_DS_CADENCE:
        g_app->clearTapFlash();
        sticky_cycle_ds_clock_cadence();
        sticky_buzzer_beep_async(25);
        request_draw();
        return;
    case ACT_STICKY_DS_SYNC_MODE:
        g_app->clearTapFlash();
        sticky_cycle_ds_sync_mode();
        sticky_buzzer_beep_async(25);
        request_draw();
        return;
    case ACT_STICKY_PUSH_WAKE: {
        g_app->clearTapFlash();
        const bool on = (sticky_get_ds_sync_mode() == 1);
        int cur = on ? sticky_settings_wakeup_interval_min() : 0;
        int next = (cur == 0) ? 15 : (cur == 15 ? 30 : (cur == 30 ? 60 : 0));
        sticky_set_ds_sync_mode(next > 0 ? 1 : 0);
        cJSON *p = cJSON_CreateObject();
        if (p) {
            cJSON_AddNumberToObject(p, "wakeup_interval_min", next);
            sticky_settings_set_json(p, nullptr);
            cJSON_Delete(p);
        }
        sticky_buzzer_beep_async(25);
        request_draw();
        return;
    }
    case ACT_STICKY_USB_TEMP_OFF: {
        g_app->clearTapFlash();
        float cur = sticky_get_usb_temp_offset_c();
        int step = (int)(cur * 2.0f + 0.5f);
        float next = (step >= 6) ? 0.0f : (float)(step + 1) * 0.5f;
        sticky_set_usb_temp_offset_c(next);
        sticky_sht40_get_cached(nullptr, nullptr, true);
        sticky_buzzer_beep_async(25);
        request_draw();
        return;
    }
    case ACT_CLK_ADJ: {
        g_app->clearTapFlash();
        s_clk_saved_msg[0] = '\0';
        switch (e.value) {
        case 1: s_clk_yr = (s_clk_yr >= 2035) ? 2025 : (s_clk_yr + 1); break;
        case 2: s_clk_mon = (s_clk_mon % 12) + 1; break;
        case 3: {
            int md = days_in_month(s_clk_yr, s_clk_mon);
            s_clk_day = (s_clk_day % md) + 1;
            break;
        }
        case 4: s_clk_hr = (s_clk_hr + 1) % 24; break;
        case 5: s_clk_hr = (s_clk_hr + 23) % 24; break;
        case 6: s_clk_min = (s_clk_min + 10) % 60; break;
        case 7: s_clk_min = (s_clk_min + 1) % 60; break;
        case 8: s_clk_min = (s_clk_min + 59) % 60; break;
        default: break;
        }
        int md = days_in_month(s_clk_yr, s_clk_mon);
        if (s_clk_day > md) s_clk_day = md;
        break;
    }
    case ACT_CLK_SAVE: {
        g_app->clearTapFlash();
        int64_t ums = 0;
        int16_t off_min = 480;
        uint8_t fl = 1;
        muse_clock_get(&ums, &off_min, &fl);
        int64_t days = civil_days_utc(s_clk_yr, (unsigned)s_clk_mon, (unsigned)s_clk_day);
        int64_t local_sec = days * 86400LL + (int64_t)s_clk_hr * 3600LL + (int64_t)s_clk_min * 60LL;
        int64_t utc_sec = local_sec - (int64_t)off_min * 60LL;
        muse_clock_set(utc_sec * 1000LL, true, off_min, true, fl, true);
        int64_t verify_ms = INT64_MIN;
        int16_t verify_off = 0;
        uint8_t verify_fl = 0;
        muse_clock_get(&verify_ms, &verify_off, &verify_fl);
        if (verify_ms != INT64_MIN && verify_ms > 0) {
            snprintf(s_clk_saved_msg, sizeof(s_clk_saved_msg), "已儲存並寫入硬體 RTC (%02d:%02d)", s_clk_hr, s_clk_min);
        } else {
            snprintf(s_clk_saved_msg, sizeof(s_clk_saved_msg), "寫入硬體 RTC 失敗，請重試");
        }
        break;
    }
    case ACT_CLEAR_HIST:
        g_app->clearTapFlash();
        if (s_clear_hist_armed_us && now - s_clear_hist_armed_us < 5000000LL) {
            muse_eink_taurus_clear_all_history();
            s_clear_hist_armed_us = 0;
            snprintf(s_clear_hist_lbl, sizeof(s_clear_hist_lbl), "已清空所有對話歷史");
        } else {
            s_clear_hist_armed_us = now;
            snprintf(s_clear_hist_lbl, sizeof(s_clear_hist_lbl), "再點一次確認清空歷史");
        }
        break;
    case ACT_STICKY_DND_TOGGLE: {
        g_app->clearTapFlash();
        sticky_dnd_cfg_t d{};
        sticky_dnd_get(&d);
        d.enabled = !d.enabled;
        sticky_dnd_set(&d);
        break;
    }
    case ACT_STICKY_DND_START: {
        g_app->clearTapFlash();
        sticky_dnd_cfg_t d{};
        sticky_dnd_get(&d);
        d.start_hour = (uint8_t)((d.start_hour + 1) % 24);
        sticky_dnd_set(&d);
        break;
    }
    case ACT_STICKY_DND_END: {
        g_app->clearTapFlash();
        sticky_dnd_cfg_t d{};
        sticky_dnd_get(&d);
        d.end_hour = (uint8_t)((d.end_hour + 1) % 24);
        sticky_dnd_set(&d);
        break;
    }
    case ACT_STICKY_DND_URGENT: {
        g_app->clearTapFlash();
        sticky_dnd_cfg_t d{};
        sticky_dnd_get(&d);
        d.urgent_bypass = !d.urgent_bypass;
        sticky_dnd_set(&d);
        break;
    }
    case ACT_STICKY_KB_FUZZY:
        g_app->clearTapFlash();
        sticky_settings_set_kb_fuzzy_tone(!sticky_settings_kb_fuzzy_tone());
        break;
    case ACT_STICKY_KB_LEARN:
        g_app->clearTapFlash();
        sticky_settings_set_kb_learning(!sticky_settings_kb_learning());
        break;
    case ACT_STICKY_KB_CAND: {
        g_app->clearTapFlash();
        int nxt = sticky_settings_kb_cand_count() + 1;
        if (nxt > 8) nxt = 3;
        sticky_settings_set_kb_cand_count(nxt);
        break;
    }
    case ACT_STICKY_ALERT_TEMP: {
        g_app->clearTapFlash();
        static constexpr float kSteps[] = {0.0f, 35.0f, 38.0f, 40.0f, 42.0f};
        float cur = sticky_settings_alert_temp();
        int next_i = 0;
        for (int i = 0; i < 5; ++i) {
            if (cur <= kSteps[i] + 0.5f) { next_i = (i + 1) % 5; break; }
        }
        sticky_settings_set_alert_temp(kSteps[next_i]);
        break;
    }
    case ACT_STICKY_ALERT_HUM: {
        g_app->clearTapFlash();
        static constexpr float kSteps[] = {0.0f, 70.0f, 75.0f, 80.0f, 85.0f};
        float cur = sticky_settings_alert_hum();
        int next_i = 0;
        for (int i = 0; i < 5; ++i) {
            if (cur <= kSteps[i] + 0.5f) { next_i = (i + 1) % 5; break; }
        }
        sticky_settings_set_alert_hum(kSteps[next_i]);
        break;
    }
    case ACT_STICKY_SENSORS_IV: {
        g_app->clearTapFlash();
        static constexpr int kSteps[] = {30, 60, 120, 300};
        int cur = sticky_settings_sensors_interval_s();
        int next_i = 0;
        for (int i = 0; i < 4; ++i) {
            if (cur <= kSteps[i]) { next_i = (i + 1) % 4; break; }
        }
        sticky_settings_set_sensors_interval_s(kSteps[next_i]);
        break;
    }
    case ACT_STICKY_LAN_DISC:
        g_app->clearTapFlash();
        sticky_settings_set_lan_discover(!sticky_settings_lan_discover());
        break;
    case ACT_STICKY_CLEAR_MRU: {
        g_app->clearTapFlash();
        if (s_clear_mru_arm_us && now - s_clear_mru_arm_us < 5000000LL) {
            s_clear_mru_arm_us = 0;
            muse_eink_util::nvs_erase_all_commit("taurus_mru");
            sticky_buzzer_beep_async(50);
        } else {
            s_clear_mru_arm_us = now;
        }
        break;
    }
    case ACT_STICKY_BZ_MUTE:
        g_app->clearTapFlash();
        sticky_settings_set_buzzer_muted(!sticky_settings_buzzer_muted());
        if (!sticky_settings_buzzer_muted()) sticky_buzzer_beep_async(50);
        break;
    case ACT_STICKY_TOP_BATT:
        g_app->clearTapFlash();
        sticky_settings_set_show_top_batt(!sticky_settings_show_top_batt());
        break;
    case ACT_STICKY_TOP_WIFI:
        g_app->clearTapFlash();
        sticky_settings_set_show_top_wifi(!sticky_settings_show_top_wifi());
        break;
    case ACT_STICKY_SAVE_IMG:
        g_app->clearTapFlash();
        sticky_settings_set_save_push_images(!sticky_settings_save_push_images());
        break;
    case ACT_STICKY_CLEAR_IMG: {
        g_app->clearTapFlash();
        if (s_clear_img_arm_us && now - s_clear_img_arm_us < 5000000LL) {
            s_clear_img_arm_us = 0;
            sticky_push_clear_images(false);
            sticky_buzzer_beep_async(50);
        } else {
            s_clear_img_arm_us = now;
        }
        break;
    }
    case ACT_STICKY_SYNC_SD:
        g_app->clearTapFlash();
        muse_sd_worker_post_sync(true);
        break;
    case ACT_STICKY_CLEAR_HIST: {
        g_app->clearTapFlash();
        if (s_clear_maint_hist_arm_us && now - s_clear_maint_hist_arm_us < 5000000LL) {
            s_clear_maint_hist_arm_us = 0;
            muse_eink_history_clear(nullptr);
            sticky_buzzer_beep_async(50);
        } else {
            s_clear_maint_hist_arm_us = now;
        }
        break;
    }
#endif
    case ACT_SLEEP_NOW: g_app->clearTapFlash(); muse_state_set_asleep(true); break;
    case ACT_BATT_RESET:
        g_app->clearTapFlash();
        muse_battery_reset();
        s_batt_shown_us = 0;   /* show it now */
        break;
    case ACT_POWER_OFF:
        g_app->clearTapFlash();
        show(HOME);
        muse_ui_show_face();
        muse_input_request_power_off();
        break;
    case ACT_TEXT_SHOW: g_app->clearTapFlash(); s_text_reveal = !s_text_reveal; break;
    case ACT_KB_KEY: g_app->clearTapFlash(); s_entry.key(e.value, e.longPress); break;
    case ACT_KB_SHIFT:
        g_app->clearTapFlash();
        s_entry.shift();
        if (s_entry.symbols) navigation_changed();   /* symbol pages change hit geometry */
        break;
    case ACT_KB_MODE:
        g_app->clearTapFlash();
        s_entry.mode();
        navigation_changed();
        break;
    case ACT_KB_DEL: g_app->clearTapFlash(); s_entry.backspace(); break;
    case ACT_KB_LANG:
        g_app->clearTapFlash();
        if (s_entry.symbols) navigation_changed();
        s_entry.layout = freeink::ui::KeyboardLayoutId::QwertyEn;
        s_entry.shifted = false;
        s_entry.symbols = false;
        break;
    case ACT_KB_OK:
        g_app->clearTapFlash();
        text_ready();
        break;
    default: break;
    }
    settings_tick();
}

/* ─── Ticks: muse_settings_ui.c's, into the strings above ───────────────── */

static void tick_home(void)
{
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    struct tm ltm{};
    if (muse_clock_local(&ltm)) {
        char cb[32];
        snprintf(cb, sizeof(cb), "%02d/%02d %02d:%02d", ltm.tm_mon + 1, ltm.tm_mday, ltm.tm_hour, ltm.tm_min);
        SET(s_home_clock, cb);
    } else {
        SET(s_home_clock, "未校時");
    }
    if (s_clear_hist_armed_us && esp_timer_get_time() - s_clear_hist_armed_us >= 5000000LL) {
        s_clear_hist_armed_us = 0;
        SET(s_clear_hist_lbl, "清空全部對話歷史");
    }
#endif
    muse_wifi_status_t w;
    muse_wifi_status(&w);
    static const char *const WIFI_VALUES[] = {"Off", "Not set", "Joining", "", "Failed", "Not nearby"};
    SET(s_home_wifi, w.state == MUSE_WIFI_CONNECTED ? w.ssid : WIFI_VALUES[w.state]);
    muse_hatch_status_t h;
    muse_hatch_status(&h);
    SET(s_home_hatch, muse_hatch_state_name(h.state));
    muse_ble_status_t b;
    muse_ble_status(&b);
    SET(s_home_ble, b.state == MUSE_BLE_OFF ? "Off" : (b.state == MUSE_BLE_CONNECTED ? "Connected" : "On"));
    char buf[96];
    if (!muse_board->audio_init) {
        SET(s_home_sound, muse_board->mic_init ? "Mic only" : "No audio");
    } else if (muse_settings_speaker_on()) {
        snprintf(buf, sizeof(buf), "Vol %d%%", muse_settings_volume());
        SET(s_home_sound, buf);
    } else {
        SET(s_home_sound, "Muted");
    }
    SET(s_home_sleep, sleep_name(muse_settings_sleep_s()));
    muse_power_t p = muse_state_power();
    if (p.battery_pct < 0) strlcpy(buf, p.usb ? "USB" : "讀取中", sizeof(buf));
    else snprintf(buf, sizeof(buf), "%s%d%%", p.charging ? LV_SYMBOL_CHARGE " " : "", p.battery_pct);
    SET(s_home_battery, buf);
    snprintf(buf, sizeof(buf), "Muse %s  -  %s", esp_app_get_description()->version,
             w.state == MUSE_WIFI_CONNECTED ? w.ip : "offline");
    SET(s_about, buf);
}

static bool is_saved(const char *ssid)
{
    for (int i = 0; i < s_saved_n; i++) {
        if (!strcmp(s_saved[i].ssid, ssid)) return true;
    }
    return false;
}

static void tick_wifi(void)
{
    muse_wifi_status_t w;
    muse_wifi_status(&w);
    char buf[128];
    switch (w.state) {
    case MUSE_WIFI_OFF: strlcpy(buf, "Wi-Fi is off", sizeof(buf)); break;
    case MUSE_WIFI_NO_NETWORK: strlcpy(buf, "No saved networks. Scan and pick one.", sizeof(buf)); break;
    case MUSE_WIFI_CONNECTING: snprintf(buf, sizeof(buf), "Joining %s\n%s", w.ssid, w.detail); break;
    case MUSE_WIFI_CONNECTED: snprintf(buf, sizeof(buf), "Connected to %s\n%s", w.ssid, w.ip); break;
    case MUSE_WIFI_NOT_NEARBY: strlcpy(buf, "No saved network nearby\nLooking again within a minute", sizeof(buf)); break;
    case MUSE_WIFI_FAILED:
    default: snprintf(buf, sizeof(buf), "Couldn't join %s\n%s", w.ssid, w.detail); break;
    }
    bool layout_changed = SET_NOTE(s_wifi_status, buf);
    layout_changed |= s_wifi_on != (w.state != MUSE_WIFI_OFF);
    set_flag(&s_wifi_on, w.state != MUSE_WIFI_OFF);
    set_flag(&s_wifi_scanning, muse_wifi_scanning());

    muse_wifi_saved_t saved[MUSE_WIFI_SAVED_MAX];
    int n = std::clamp(muse_wifi_saved(saved, MUSE_WIFI_SAVED_MAX), 0, MUSE_WIFI_SAVED_MAX);
    if (n != s_saved_n || (n > 0 && memcmp(saved, s_saved, (size_t)n * sizeof(saved[0])) != 0)) {
        bool rows_changed = n != s_saved_n;
        for (int i = 0; !rows_changed && i < n; i++) rows_changed = strcmp(saved[i].ssid, s_saved[i].ssid) != 0;
        layout_changed |= rows_changed;
        if (n > 0) memcpy(s_saved, saved, (size_t)n * sizeof(saved[0]));
        s_saved_n = n;
        s_forget_armed = -1;
        s_shown_scan_gen = UINT32_MAX;   /* re-mark the saved ones in the scan list */
        s_changed = true;
    }
    if (s_forget_armed >= 0 && esp_timer_get_time() - s_forget_armed_us >= 4000000) {
        s_forget_armed = -1;
        s_changed = true;
    }
    uint32_t gen;
    muse_wifi_ap_t aps[MAX_APS];
    n = std::clamp(muse_wifi_scan_results(aps, MAX_APS, &gen), 0, MAX_APS);
    bool rows_changed = n != s_ap_n;
    for (int i = 0; !rows_changed && i < n; i++) {
        rows_changed = strcmp(aps[i].ssid, s_aps[i].ssid) != 0 || aps[i].secure != s_aps[i].secure;
    }
    layout_changed |= rows_changed;
    memcpy(s_aps, aps, n * sizeof(aps[0]));
    if (gen != s_shown_scan_gen || rows_changed) {
        bool fresh = s_shown_scan_gen != UINT32_MAX, saved_seen = false;
        s_shown_scan_gen = gen;
        s_ap_n = n;
        for (int i = 0; i < n; i++) {
            bool sv = is_saved(s_aps[i].ssid);
            saved_seen |= sv;
            strlcpy(s_ap_vals[i], sv ? "saved" : s_aps[i].secure ? "secured" : "open", sizeof(s_ap_vals[i]));
        }
        layout_changed |= s_wifi_on && s_scan_empty != (gen && !n);
        s_scan_empty = gen && !n;
        s_changed = true;
        /* The scan found one: join it now rather than at the next look. */
        if (fresh && saved_seen && w.state == MUSE_WIFI_NOT_NEARBY) muse_wifi_apply();
    }
    if (layout_changed) {
        /* FreeInk publishes new hit regions before the panel refresh finishes. */
        navigation_changed();
        s_forget_armed = -1;
        s_forget_armed_us = 0;
    }
    for (int i = 0; i < s_saved_n; i++) {
        const char *text = i == s_forget_armed ? "Tap to forget"
                           : w.state == MUSE_WIFI_CONNECTED && !strcmp(w.ssid, s_saved[i].ssid) ? "Connected"
                           : s_saved[i].hidden ? "Hidden"
                                               : "";
        SET(s_saved_vals[i], text);
    }
}

static void tick_hatch(void)
{
    char buf[128];
    const char *paired = !muse_link_hatch_linked()        ? "not paired"
                         : muse_link_sdk_token_changed() ? "paired with another SDK token, pair again to use this one"
                                                         : "paired";
    snprintf(buf, sizeof(buf), "Muse app: %s\n%s", paired, muse_link_state_name(muse_link_state()));
    bool layout_changed = SET_NOTE(s_link_status, buf);
    if (s_link_reset_armed_us && esp_timer_get_time() - s_link_reset_armed_us >= 5000000) {
        s_link_reset_armed_us = 0;
        SET(s_link_reset_lbl, "Reset pairing");
    }
    muse_hatch_status_t h;
    muse_hatch_status(&h);
    if (h.detail[0]) snprintf(buf, sizeof(buf), "%s\n%s", muse_hatch_state_name(h.state), h.detail);
    else strlcpy(buf, muse_hatch_state_name(h.state), sizeof(buf));
    layout_changed |= SET_NOTE(s_hatch_status, buf);
    if (layout_changed) {
        navigation_changed();
        s_link_reset_armed_us = 0;
        SET(s_link_reset_lbl, "Reset pairing");
    }
    char host[MUSE_HOST_MAX + 1], vm[MUSE_VM_MAX + 1];
    muse_settings_hatch_host(host);
    muse_settings_hatch_vm(vm);
    if (s_host_bad_us && esp_timer_get_time() - s_host_bad_us < 5000000) {
        SET(s_hatch_host, "Not allowed");
    } else {
        s_host_bad_us = 0;
        SET(s_hatch_host, host);
    }
    SET(s_hatch_vm, vm[0] ? vm : h.vm_id[0] ? h.vm_id : "Not set");
    /* The device token is a credential, so none of it shows. */
    if (s_token_bad_us && esp_timer_get_time() - s_token_bad_us < 5000000) {
        SET(s_hatch_token, "Not saved");   /* the store refused it */
    } else {
        s_token_bad_us = 0;
        SET(s_hatch_token, muse_settings_hatch_token_len() ? "Set here" : muse_link_hatch_linked() ? "Set" : "Not set");
    }
    /* None of the SDK token shows (a screenshot ends up in a transcript):
     * whether one is set, its length and the start of its SHA-256, as the
     * firmware logs it (main/token_fp.h; the LVGL Settings do the same). */
    unsigned sdk_len;
    char sdk_fp[MUSE_LINK_FP_HEX];
    bool sdk = muse_link_sdk_token_fp(&sdk_len, sdk_fp);
    if (sdk) snprintf(buf, sizeof(buf), sdk_fp[0] ? "Set, %u chars, %s" : "Set, %u chars", sdk_len, sdk_fp);
    if (s_sdk_token_bad_us && esp_timer_get_time() - s_sdk_token_bad_us < 5000000) {
        SET(s_hatch_sdk, "Not a token");
    } else {
        s_sdk_token_bad_us = 0;
        SET(s_hatch_sdk, sdk ? buf : "Not set");
    }
}

static void tick_ble(void)
{
    if (s_ble_forgot_until_us && esp_timer_get_time() < s_ble_forgot_until_us) {
        set_flag(&s_ble_on, muse_settings_ble_on());
        return;
    }
    s_ble_forgot_until_us = 0;
    muse_ble_status_t b;
    muse_ble_status(&b);
    char buf[96];
    switch (b.state) {
    case MUSE_BLE_OFF: strlcpy(buf, "Off", sizeof(buf)); break;
    case MUSE_BLE_ADVERTISING: snprintf(buf, sizeof(buf), "Visible as %s", b.name); break;
    case MUSE_BLE_CONNECTED:
    default: snprintf(buf, sizeof(buf), "Phone connected\n%s", b.secure ? "Paired" : "Waiting for pairing"); break;
    }
    if (SET_NOTE(s_ble_status, buf)) navigation_changed();
    set_flag(&s_ble_on, muse_settings_ble_on());
}

static void tick_sound(void)
{
    set_flag(&s_speaker_on, muse_settings_speaker_on());
    int v = muse_settings_volume(), g = muse_settings_mic_gain() / 3 * 3;
    if (v != s_volume || g != s_gain_db) {
        s_volume = v;
        s_gain_db = g;
        s_changed = true;
    }
}

static void tick_sleep(void)
{
    int cur = muse_settings_sleep_s();
    if (cur != s_sleep_cur) {
        s_sleep_cur = cur;
        s_changed = true;
    }
}

static void set_pm(char *dst, size_t cap, int pm)
{
    char buf[16] = "-";
    if (pm >= 0) snprintf(buf, sizeof(buf), "%d.%d%%", pm / 10, pm % 10);
    set_text(dst, cap, buf);
}

static void tick_battery(void)
{
    int64_t now = esp_timer_get_time();
    muse_power_t p = muse_state_power();
    int64_t interval_us = (p.battery_pct < 0) ? 2000000 : 30000000;   /* retry every 2 s if gauge not ready */
    if (s_batt_shown_us && now - s_batt_shown_us < interval_us) return;
    s_batt_shown_us = now;
    muse_battery_t b;
    muse_battery_read(&b);
    char buf[96], t[24];
    int h = (int)(b.secs / 3600), m = (int)(b.secs / 60 % 60);
    if (h) snprintf(t, sizeof(t), "%d h %d min", h, m);
    else snprintf(t, sizeof(t), "%d min", m);
    if (!b.started) strlcpy(buf, p.battery_pct < 0 ? "Reading battery..." : "Unplug USB to start measuring.", sizeof(buf));
    else snprintf(buf, sizeof(buf), b.running ? "On battery for %s" : "Last run: %s on battery", t);
    bool layout_changed = SET_NOTE(s_batt_status, buf);

    if (p.battery_pct < 0) strlcpy(buf, "讀取中...", sizeof(buf));
    else if (p.battery_mv)
        snprintf(buf, sizeof(buf), "%s%d%%  %d.%02d V", p.charging ? LV_SYMBOL_CHARGE " " : "", p.battery_pct,
                 p.battery_mv / 1000, p.battery_mv % 1000 / 10);
    else snprintf(buf, sizeof(buf), "%s%d%%", p.charging ? LV_SYMBOL_CHARGE " " : "", p.battery_pct);
    SET(s_batt_level, buf);

    int used = b.pct_start - b.pct_now, rate10, full_h;
    if (!b.started) {
        SET(s_batt_drain, "-");
        SET(s_batt_full, "-");
    } else if (muse_battery_drain(&b, &rate10, &full_h)) {
        snprintf(buf, sizeof(buf), "%d%%, %d.%d%%/h", used, rate10 / 10, rate10 % 10);
        SET(s_batt_drain, buf);
        snprintf(buf, sizeof(buf), "lasts ~%d h", full_h);
        SET(s_batt_full, buf);
    } else {
        snprintf(buf, sizeof(buf), "%d%% so far", used > 0 ? used : 0);
        SET(s_batt_drain, buf);
        SET(s_batt_full, "測量中（樣本不足）");
    }
    set_pm(s_batt_off, sizeof(s_batt_off), b.started ? b.screen_off_pm : -1);
    set_pm(s_batt_slept, sizeof(s_batt_slept), b.started ? b.slept_pm : -1);
    set_pm(s_batt_busy, sizeof(s_batt_busy), b.started ? b.busy_pm : -1);
    if (b.started && b.secs && b.slept_pm >= 0) {
        int per10 = (int)(b.sleeps * 10LL / b.secs);
        snprintf(buf, sizeof(buf), "%d.%d/s", per10 / 10, per10 % 10);
        SET(s_batt_wakes, buf);
    } else {
        SET(s_batt_wakes, "-");
    }
    buf[0] = 0;
    if (b.started && b.awake[0]) snprintf(buf, sizeof(buf), "Also kept awake by: %s", b.awake);
    layout_changed |= SET_NOTE(s_batt_awake, buf);
    if (layout_changed) navigation_changed();
}

static void tick_proxy(void) {
    SET(s_proxy_mode, s_proxy_edit.type == NETWORK_PROXY_OFF ? "Off"
        : s_proxy_edit.type == NETWORK_PROXY_HTTP ? "Manual: HTTP CONNECT"
        : s_proxy_edit.type == NETWORK_PROXY_SOCKS5 ? "Manual: SOCKS5" : "Invalid; select mode");
    char port[8];
    snprintf(port, sizeof(port), "%u", (unsigned)s_proxy_edit.port);
    SET(s_proxy_port, s_proxy_edit.port ? port : "");
    if (s_proxy_saving) {
        network_proxy_config_t check;
        int state = muse_link_wifi_proxy_get(s_proxy_ssid, &check);
        network_proxy_wipe(&check, sizeof(check));
        if (state != 1) {
            s_proxy_saving = false;
            if (SET_NOTE(s_proxy_status, state == 0 ? "Saved" : "Save failed; try again")) navigation_changed();
        }
    }
}

static void tick_maint(void)
{
    int64_t now = esp_timer_get_time();
    if (s_clear_img_arm_us && now - s_clear_img_arm_us >= 5000000LL) {
        s_clear_img_arm_us = 0;
        s_changed = true;
        navigation_changed();
    }
    if (s_clear_maint_hist_arm_us && now - s_clear_maint_hist_arm_us >= 5000000LL) {
        s_clear_maint_hist_arm_us = 0;
        s_changed = true;
        navigation_changed();
    }
}

bool settings_tick(void)
{
    switch (s_page) {
    case HOME: tick_home(); break;
    case NETWORK: tick_home(); break;
    case WIFI: tick_wifi(); break;
    case PROXY: tick_proxy(); break;
    case HATCH: tick_hatch(); break;
    case BLE: tick_ble(); break;
    case SOUND: tick_sound(); break;
    case SLEEP: tick_sleep(); break;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    case MAINT: tick_maint(); break;
#endif
    case BATTERY: tick_battery(); break;
    default: break;
    }
    bool changed = s_changed;
    s_changed = false;
    return changed;
}

/* ─── Pages ─────────────────────────────────────────────────────────────── */

static void title(Screen &screen, const char *text, bool back)
{
    draw_text_centered(g_w / 2, TITLE_Y, FONT_M20, text, Color::Black, 2);
    if (back) {
        /* Unified crisp vector back arrow matching Toolbox / Home / Apps (NEW-UX-5). */
        Rect r = BACK;
        bool pressed = screen.frame().stateFor(ACT_BACK, 0) & freeink::ui::StateFocused;
        if (pressed) screen.target().fill(r, Paint::solid(Color::Black), 12);
        toolbox_kbd::draw_vec_back(target(), r.x + 18, r.y + r.height / 2,
                                   pressed ? Color::White : Color::Black);
        screen.frame().hit(r, ACT_BACK);
    }
}

static void page_home(Column &c)
{
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    row(c, LV_SYMBOL_WIFI, "網路與帳號", s_home_wifi, ACT_NAV, NETWORK);
    row(c, LV_SYMBOL_HOME, "畫面與外觀", sticky_ds_style_label(sticky_get_ds_style()), ACT_NAV, DISPLAY_CFG);
    row(c, LV_SYMBOL_EYE_CLOSE, "睡眠與省電", s_home_sleep, ACT_NAV, SLEEP);
    row(c, LV_SYMBOL_VOLUME_MAX, "聲音與勿擾", sticky_settings_buzzer_muted() ? "靜音" : s_home_sound, ACT_NAV, SOUND);
    row(c, LV_SYMBOL_EDIT, "鍵盤與輸入", nullptr, ACT_NAV, KEYBOARD);
    row(c, LV_SYMBOL_REFRESH, "環境與感測器", nullptr, ACT_NAV, ENV_SENSORS);
    row(c, LV_SYMBOL_BATTERY_FULL, "電池與系統", s_home_battery, ACT_NAV, MAINT);
#else
    row(c, LV_SYMBOL_WIFI, "Wi-Fi", s_home_wifi, ACT_NAV, WIFI);
    row(c, LV_SYMBOL_HOME, "Muse", s_home_hatch, ACT_NAV, HATCH);
    row(c, LV_SYMBOL_BLUETOOTH, "Bluetooth", s_home_ble, ACT_NAV, BLE);
    row(c, LV_SYMBOL_VOLUME_MAX, "Sound", s_home_sound, ACT_NAV, SOUND);
    row(c, LV_SYMBOL_EYE_CLOSE, "待機與深眠", s_home_sleep, ACT_NAV, SLEEP);
    row(c, LV_SYMBOL_BATTERY_FULL, "Battery", s_home_battery, ACT_NAV, BATTERY);
    if (muse_board->power_off) row(c, LV_SYMBOL_POWER, "Power off", nullptr, ACT_NAV, POWER);
#endif
    note(c, s_about);
}

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
static void page_network(Column &c)
{
    row(c, LV_SYMBOL_WIFI, "Wi-Fi 網路", s_home_wifi, ACT_NAV, WIFI);
    row(c, LV_SYMBOL_HOME, "Muse 雲端", s_home_hatch, ACT_NAV, HATCH);
    row(c, LV_SYMBOL_BLUETOOTH, "藍牙配對", s_home_ble, ACT_NAV, BLE);
}

static void page_display_cfg(Column &c)
{
    row(c, nullptr, "休眠畫面樣式", sticky_ds_style_label(sticky_get_ds_style()), ACT_STICKY_DS_STYLE);
    row(c, nullptr, "頂端列電量", sticky_settings_show_top_batt() ? "顯示" : "隱藏", ACT_STICKY_TOP_BATT);
    row(c, nullptr, "頂端列 Wi-Fi", sticky_settings_show_top_wifi() ? "顯示" : "隱藏", ACT_STICKY_TOP_WIFI);
    note(c, "休眠畫面樣式可選擇休眠時鐘、行事曆、相框時鐘或相簿照片。");
}

static void page_keyboard(Column &c)
{
    char kc[16];
    snprintf(kc, sizeof(kc), "%d 個", sticky_settings_kb_cand_count());
    row(c, nullptr, "注音模糊聲調", sticky_settings_kb_fuzzy_tone() ? "開啟" : "關閉", ACT_STICKY_KB_FUZZY);
    row(c, nullptr, "詞頻學習", sticky_settings_kb_learning() ? "開啟" : "關閉", ACT_STICKY_KB_LEARN);
    row(c, nullptr, "候選字數量", kc, ACT_STICKY_KB_CAND);
    const int64_t now_m = esp_timer_get_time();
    const bool mru_armed = (s_clear_mru_arm_us && now_m - s_clear_mru_arm_us < 5000000LL);
    row(c, nullptr, "清除詞頻記憶", mru_armed ? "再點確認" : "執行", ACT_STICKY_CLEAR_MRU);
}

static void page_env_sensors(Column &c)
{
    char t_lbl[16], at_lbl[16], ah_lbl[16], siv_lbl[16];
    snprintf(t_lbl, sizeof(t_lbl), "-%.1f°C", (double)sticky_get_usb_temp_offset_c());
    float at = sticky_settings_alert_temp();
    float ah = sticky_settings_alert_hum();
    if (at > 0.5f) snprintf(at_lbl, sizeof(at_lbl), "%.0f°C", (double)at);
    else snprintf(at_lbl, sizeof(at_lbl), "關閉");
    if (ah > 0.5f) snprintf(ah_lbl, sizeof(ah_lbl), "%.0f%%", (double)ah);
    else snprintf(ah_lbl, sizeof(ah_lbl), "關閉");
    snprintf(siv_lbl, sizeof(siv_lbl), "%d 秒", sticky_settings_sensors_interval_s());
    row(c, nullptr, "USB 溫度補償", t_lbl, ACT_STICKY_USB_TEMP_OFF);
    row(c, nullptr, "高溫警報門檻", at_lbl, ACT_STICKY_ALERT_TEMP);
    row(c, nullptr, "高濕警報門檻", ah_lbl, ACT_STICKY_ALERT_HUM);
    row(c, nullptr, "取樣間隔", siv_lbl, ACT_STICKY_SENSORS_IV);
}
#endif

static void page_wifi(Column &c)
{
    switch_row(c, "Wi-Fi", s_wifi_on, ACT_WIFI_SW);
    note(c, s_wifi_status);
    if (s_saved_n > 0) note(c, "已儲存網路");
    for (int i = 0; i < s_saved_n; i++) {
        row(c, LV_SYMBOL_WIFI, s_saved[i].ssid, s_saved_vals[i], ACT_WIFI_SAVED, (int16_t)i);
        row(c, nullptr, "設定代理伺服器", nullptr, ACT_WIFI_PROXY, (int16_t)i);
    }
    if (s_wifi_on) {
        button(c, s_wifi_scanning ? "掃描中..." : LV_SYMBOL_REFRESH "  掃描 Wi-Fi 網路", ACT_WIFI_SCAN);
        for (int i = 0; i < s_ap_n; i++) row(c, nullptr, s_aps[i].ssid, s_ap_vals[i], ACT_WIFI_AP, (int16_t)i);
        if (s_scan_empty) note(c, "找不到網路");
    }
    row(c, LV_SYMBOL_EDIT, "其他網路...", nullptr, ACT_WIFI_OTHER);
    if (!s_mac[0]) {
        uint8_t m[6];
        if (esp_read_mac(m, ESP_MAC_WIFI_STA) == ESP_OK) {
            snprintf(s_mac, sizeof(s_mac), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
        }
    }
    info_row(c, "MAC 位址", s_mac);
    note(c, "Muse remembers up to 8 networks and joins the strongest one in range. Tap a saved one twice to forget it.");
}

static void page_proxy(Column &c)
{
    note(c, s_proxy_ssid);
    row(c, nullptr, "代理模式", s_proxy_mode, ACT_PROXY_MODE);
    row(c, nullptr, "伺服器", s_proxy_edit.host, ACT_PROXY_FIELD, 0);
    row(c, nullptr, "連接埠", s_proxy_port, ACT_PROXY_FIELD, 1);
    row(c, nullptr, "帳號", s_proxy_edit.username, ACT_PROXY_FIELD, 2);
    row(c, nullptr, "密碼", s_proxy_edit.password[0] ? "********" : "", ACT_PROXY_FIELD, 3);
    button(c, "儲存", ACT_PROXY_SAVE);
    note(c, s_proxy_status);
    note(c, "Cloud connections use this network's proxy. Local traffic stays direct.");
}

static void page_hatch(Column &c)
{
    note(c, s_link_status);
    button(c, s_link_reset_lbl, ACT_HATCH_RESET);
    note(c, s_hatch_status);
    row(c, nullptr, "Server", s_hatch_host, ACT_HATCH_HOST);
    row(c, nullptr, "VM ID", s_hatch_vm, ACT_HATCH_VM);
    row(c, nullptr, "Device token", s_hatch_token, ACT_HATCH_TOKEN);
    row(c, nullptr, "SDK token", s_hatch_sdk, ACT_HATCH_SDK);
    button(c, "測試連線", ACT_HATCH_TEST);
    note(c, "Pair with the Muse app to use your account; a device token here overrides it, and a long one is "
            "easier to send over Bluetooth. The VM ID picks one of your VMs. The SDK token is from "
            "gadgets.muse.ai; one set here replaces the firmware's. "
            "Reset pairing forgets Wi-Fi and the app pairing, then restarts.");
}

static void page_ble(Column &c)
{
    switch_row(c, "手機配對設定", s_ble_on, ACT_BLE_SW);
    note(c, s_ble_status);
    button(c, "清除已配對手機", ACT_BLE_FORGET);
    note(c, "When on, Muse is visible to phones nearby. Set up Wi-Fi and your Muse account in the Muse app, "
            "or open tools/muse/ble_setup.html in Chrome, connect, and enter the code Muse shows to pair.");
}

static void page_sound(Column &c)
{
    char v[16];
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    row(c, nullptr, "蜂鳴器提示音", sticky_settings_buzzer_muted() ? "靜音" : "開啟", ACT_STICKY_BZ_MUTE);
    sticky_dnd_cfg_t d{};
    sticky_dnd_get(&d);
    char dnd_lbl[24], sh[12], eh[12];
    if (d.enabled) snprintf(dnd_lbl, sizeof(dnd_lbl), "%02u:00-%02u:00", d.start_hour, d.end_hour);
    else snprintf(dnd_lbl, sizeof(dnd_lbl), "關閉");
    snprintf(sh, sizeof(sh), "%02u:00", d.start_hour);
    snprintf(eh, sizeof(eh), "%02u:00", d.end_hour);
    row(c, nullptr, "勿擾時段", dnd_lbl, ACT_STICKY_DND_TOGGLE);
    row(c, nullptr, "勿擾開始時間", sh, ACT_STICKY_DND_START);
    row(c, nullptr, "勿擾結束時間", eh, ACT_STICKY_DND_END);
    row(c, nullptr, "緊急推播穿透", d.urgent_bypass ? "開啟" : "關閉", ACT_STICKY_DND_URGENT);
#else
    if (muse_board->audio_init) {
        switch_row(c, "喇叭開關", s_speaker_on, ACT_SPK_SW);
        snprintf(v, sizeof(v), "%d%%", s_volume);
        /* Volume in 5% stops: twenty taps' worth along the bar. */
        slider(c, "喇叭音量", v, 0, 20, s_volume / 5, ACT_VOLUME);
    }
#endif
    snprintf(v, sizeof(v), "%d dB", s_gain_db);
    slider(c, "麥克風增益", v, 0, MUSE_MIC_GAIN_MAX / 3, s_gain_db / 3, ACT_GAIN);
}

static void page_sleep(Column &c)
{
    note(c, "第一階段（淺待機）：無操作後顯示待機畫面");
    bool matched_sleep_choice = false;
    for (int i = 0; i < SLEEP_COUNT; i++) {
        bool cur = SLEEP_CHOICES[i] == s_sleep_cur;
        if (cur) matched_sleep_choice = true;
        row(c, nullptr, SLEEP_NAMES[i], cur ? LV_SYMBOL_OK : "", ACT_SLEEP_CHOICE, (int16_t)i, cur);
    }
    if (!matched_sleep_choice && s_sleep_cur > 0) {
        char custom_lbl[32];
        snprintf(custom_lbl, sizeof(custom_lbl), "自訂 (%d 秒)", s_sleep_cur);
        info_row(c, custom_lbl, LV_SYMBOL_OK);
    }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    note(c, "第二階段（深眠）：僅使用電池時生效；夜間23-07僅整點更新羅馬數字");
    const uint8_t dsm = sticky_get_ds_mode();
    row(c, nullptr, "深眠時機", sticky_ds_mode_label(dsm), ACT_STICKY_DS_MODE);
    if (dsm == 1) {
        info_row(c, "時鐘更新頻率", "僅深眠時生效");
        info_row(c, "深眠定時收推播", "僅深眠時生效");
    } else {
        row(c, nullptr, "時鐘更新頻率", sticky_ds_clock_cadence_label(sticky_get_ds_clock_cadence()), ACT_STICKY_DS_CADENCE);
        const bool sync_on = (sticky_get_ds_sync_mode() == 1);
        int wk_m = sticky_settings_wakeup_interval_min();
        char wk_lbl[32];
        if (sync_on && wk_m > 0) snprintf(wk_lbl, sizeof(wk_lbl), "每 %d 分(白天)", wk_m);
        else snprintf(wk_lbl, sizeof(wk_lbl), "關閉(最省電)");
        row(c, nullptr, "深眠定時收推播", wk_lbl, ACT_STICKY_PUSH_WAKE);
    }
    info_row(c, "目前電源檔位", muse_eink_power_tier_name());
    info_row(c, "深眠條件檢查", sticky_sleep_block_reason());
#endif
    button(c, LV_SYMBOL_EYE_CLOSE "  立即休眠", ACT_SLEEP_NOW);
    note(c, "可用右側上／下鍵捲動；待機時觸控斷電，請按任一側鍵喚醒。");
}

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
static void page_maint(Column &c)
{
    row(c, LV_SYMBOL_BATTERY_FULL, "電池狀態與養護", s_home_battery, ACT_NAV, BATTERY);
    row(c, LV_SYMBOL_EDIT, "時間設定 (RTC)", s_home_clock, ACT_NAV, CLOCK);
    row(c, nullptr, "推圖保存模式", sticky_settings_save_push_images() ? "Flash保存" : "僅存文字卡", ACT_STICKY_SAVE_IMG);
    row(c, nullptr, "備份同步至 SD", "執行", ACT_STICKY_SYNC_SD);
    const int64_t now_m = esp_timer_get_time();
    const bool img_armed = (s_clear_img_arm_us && now_m - s_clear_img_arm_us < 5000000LL);
    const bool hist_armed = (s_clear_maint_hist_arm_us && now_m - s_clear_maint_hist_arm_us < 5000000LL);
    row(c, nullptr, "清除推圖快取", img_armed ? "再點確認" : "執行", ACT_STICKY_CLEAR_IMG);
    row(c, nullptr, "清除歷史紀錄", hist_armed ? "再點確認" : "執行", ACT_STICKY_CLEAR_HIST);
    row(c, nullptr, "區網探索", sticky_settings_lan_discover() ? "開啟" : "關閉", ACT_STICKY_LAN_DISC);
    info_row(c, "股市 API 金鑰", stocks_has_finnhub_key() ? "已設定" : "未設定");
    info_row(c, "家電 HA 權杖", ha_has_token() ? "已設定" : "未設定");
    const esp_app_desc_t *desc = esp_app_get_description();
    if (desc) {
        char vb[64];
        snprintf(vb, sizeof(vb), "%s (%s)", desc->version, desc->date);
        info_row(c, "韌體版本", vb);
    }
    if (muse_board->power_off) row(c, LV_SYMBOL_POWER, "關機", nullptr, ACT_NAV, POWER);
}
#endif

static void page_battery(Column &c)
{
    note(c, s_batt_status);
    info_row(c, "目前電量", s_batt_level);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    info_row(c, "智慧養護狀態", (muse_state_power().battery_pct < 0) ? "電量計讀取中" : muse_eink_battery_care_label());
#endif
    info_row(c, "已消耗", s_batt_drain);
    info_row(c, "推估續航", s_batt_full);
    info_row(c, "待機時長", s_batt_off);
    if (s_batt_slept[0] && strcmp(s_batt_slept, "-") != 0) info_row(c, "深眠時長", s_batt_slept);
    if (s_batt_wakes[0] && strcmp(s_batt_wakes, "-") != 0) info_row(c, "喚醒次數", s_batt_wakes);
    if (s_batt_busy[0] && strcmp(s_batt_busy, "-") != 0) info_row(c, "CPU 忙碌", s_batt_busy);
    note(c, s_batt_awake);
    button(c, LV_SYMBOL_REFRESH "  重新計數", ACT_BATT_RESET);
    note(c, "自拔除 USB 起統計至下次插電。電量計以 1% 為單位跳動，建議觀察數小時；深眠時長為 Light Sleep 時間，CPU 忙碌為核心執行任務時間。");
}

static void page_power(Column &c)
{
    note(c, "確定要完全關閉 Muse？");
    button(c, LV_SYMBOL_POWER "  立即關機", ACT_POWER_OFF);
    button(c, "取消", ACT_BACK);
    char text[128];
    const char *power = muse_board->power_button ? muse_board->power_button : muse_board->talk_button;
    const char *sleep = muse_board->power_button ? muse_board->power_button : muse_board->aux_button;
    if (sleep) {
        snprintf(text, sizeof(text),
                 "Press the %s button to turn it back on. To just turn the screen off, press the %s button.", power,
                 sleep);
    } else {
        snprintf(text, sizeof(text), "Press the %s button to turn it back on.", power);
    }
    note(c, text);
}

/* Text entry, laid out as muse_settings_ui.c's for a screen 2" or more:
 * title over a one-line field, a Show button beside it for a password, and
 * the keyboard below. */
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
static void page_clock(Column &c)
{
    char preview[32], sy[16], sm[16], sd[16], sh[16], smin[16];
    snprintf(preview, sizeof(preview), "%04d/%02d/%02d %02d:%02d", s_clk_yr, s_clk_mon, s_clk_day, s_clk_hr, s_clk_min);
    snprintf(sy, sizeof(sy), "%04d 年", s_clk_yr);
    snprintf(sm, sizeof(sm), "%02d 月", s_clk_mon);
    snprintf(sd, sizeof(sd), "%02d 日", s_clk_day);
    snprintf(sh, sizeof(sh), "%02d 時", s_clk_hr);
    snprintf(smin, sizeof(smin), "%02d 分", s_clk_min);
    info_row(c, "設定時間", preview);
    row(c, nullptr, "年份 +1", sy, ACT_CLK_ADJ, 1);
    row(c, nullptr, "月份 +1", sm, ACT_CLK_ADJ, 2);
    row(c, nullptr, "日期 +1", sd, ACT_CLK_ADJ, 3);
    row(c, nullptr, "小時 +1", sh, ACT_CLK_ADJ, 4);
    row(c, nullptr, "小時 -1", nullptr, ACT_CLK_ADJ, 5);
    row(c, nullptr, "分鐘 +10", smin, ACT_CLK_ADJ, 6);
    row(c, nullptr, "分鐘 +1", nullptr, ACT_CLK_ADJ, 7);
    row(c, nullptr, "分鐘 -1", nullptr, ACT_CLK_ADJ, 8);
    button(c, LV_SYMBOL_OK "  套用並寫入 RTC", ACT_CLK_SAVE);
    if (s_clk_saved_msg[0]) note(c, s_clk_saved_msg);
}
#endif

static void page_text(Screen &screen)
{
    auto &t = screen.target();
    title(screen, "", true);
    const bool land = (g_w > g_h);
    char shown[SHOWN_MAX];
    fit(shown, sizeof(shown), s_text_title, FONT_M20, land ? std::max(150, g_w - 220) : 150);
    draw_text_centered(g_w / 2, BACK.y + (BACK.height - line_height(FONT_M20)) / 2, FONT_M20, shown);

    /* The field under the header, the keyboard at the bottom. */
    const int field_y = LIST_TOP;
    const int w = land ? std::min(560, g_w - 32) : 300;
    const int show_w = 70, gap = 8, h = land ? 42 : 48;
    int fx = g_w / 2 - w / 2, fw = s_text_password ? w - show_w - gap : w;
    Rect field{(int16_t)fx, (int16_t)field_y, (int16_t)fw, (int16_t)h};
    t.stroke(field, Paint::solid(Color::Black), 2, 14);
    const int ty = field_y + (h - line_height(FONT_M20)) / 2;
    if (s_entry.empty()) {
        draw_text(fx + 14, field_y + (h - line_height(FONT_M16)) / 2, FONT_M16, s_text_hint, Color::Black);
    }
    /* The end of the text, if it's longer than the field, then the cursor. */
    char vis[128];
    const char *src_text = s_text ? s_text : "";
    size_t len = strlen(src_text);
    if (s_text_password && !s_text_reveal) {
        /* A star a character, not a byte. */
        size_t n = 0;
        for (const char *p = src_text; *p && n < sizeof(vis) - 1; p++) {
            if (((unsigned char)*p & 0xC0) != 0x80) vis[n++] = '*';
        }
        vis[n] = 0;
    } else {
        const char *tail = len < sizeof(vis) ? src_text : src_text + len - (sizeof(vis) - 1);
        while (((unsigned char)*tail & 0xC0) == 0x80) tail++;   /* whole characters */
        strlcpy(vis, tail, sizeof(vis));
    }
    /* The end of the text, if it's longer than the field, a whole character at a time. */
    const char *start = vis;
    while (*start && text_width(FONT_M20, start) > fw - 28 - 4) {
        do start++; while (((unsigned char)*start & 0xC0) == 0x80);
    }
    draw_text(fx + 14, ty, FONT_M20, start);
    int cx = fx + 14 + text_width(FONT_M20, start);
    t.fill(Rect{(int16_t)cx, (int16_t)(ty + 2), 2, (int16_t)(line_height(FONT_M20) - 4)}, Paint::solid(Color::Black));
    if (s_text_password) {
        Rect b{(int16_t)(fx + w - show_w), (int16_t)field_y, (int16_t)show_w, (int16_t)h};
        bool pressed = screen.frame().stateFor(ACT_TEXT_SHOW, 0) & freeink::ui::StateFocused;
        if (pressed) t.fill(b, Paint::solid(Color::Black), 14);
        else t.stroke(b, Paint::solid(Color::Black), 2, 14);
        draw_text_centered(b.x + show_w / 2, b.y + (h - line_height(FONT_M16)) / 2, FONT_M16,
                           s_text_reveal ? "Hide" : "Show", pressed ? Color::White : Color::Black);
        screen.frame().hit(b, ACT_TEXT_SHOW);
    }

    /* FreeInk's keyboard anchored to the bottom, clamped below the text field in landscape. */
    const int kb_w = g_w - 16;
    const int max_kb_h = std::max(120, g_h - (field_y + h + 10) - 8);
    const int kb_h = std::min(kb_w * 206 / 384, max_kb_h);
    const int kb_y = g_h - kb_h - 8;
    freeink::ui::KeyboardProps kb;
    kb.layout = &keyboard_for_frame();
    kb.langAction = ACT_KB_LANG;
    kb.keyAction = ACT_KB_KEY;
    kb.shiftAction = ACT_KB_SHIFT;
    kb.modeAction = ACT_KB_MODE;
    kb.deleteAction = ACT_KB_DEL;
    kb.okAction = ACT_KB_OK;
    kb.inputMask = freeink::ui::InputTouch | freeink::ui::InputLongPress;
    kb.labelText.font = FONT_M20;
    kb.altText.font = FONT_UNSCII8;
    kb.controlText.font = FONT_M16;
    kb.padding = {2, 2, 2, 2};
    kb.gap = 4;
    kb.rowGap = 4;
    kb.keyRadius = 8;
    kb.bottomHitOverflow = 8;
    freeink::ui::keyboard(screen.frame(), Rect{8, (int16_t)kb_y, (int16_t)kb_w, (int16_t)kb_h}, kb);
}

void settings_screen(Screen &screen)
{
    if (s_page == TEXT) {
        page_text(screen);
        return;
    }
    static const char *const TITLES[PAGE_COUNT] = {
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        "設定", "網路與帳號", "畫面與外觀", "Wi-Fi 網路", "Muse 雲端", "藍牙配對",
        "聲音與勿擾", "睡眠與省電", "鍵盤與輸入", "環境與感測器", "電池與系統",
        "電池狀態", "關機", "時間設定", "代理伺服器", ""
#else
        "SETTINGS", "NETWORK", "DISPLAY", "WI-FI", "MUSE", "BLUETOOTH",
        "SOUND", "AUTO-SLEEP", "KEYBOARD", "SENSORS", "MAINTENANCE",
        "BATTERY", "POWER", "CLOCK", "PROXY", ""
#endif
    };
    title(screen, TITLES[s_page], true);
    Column c{&screen, g_w / 2 - LIST_W / 2, LIST_TOP - s_scroll};
    screen.target().setClipRect(Rect{0, LIST_TOP, (int16_t)g_w, (int16_t)(g_h - LIST_TOP)});
    switch (s_page) {
    case HOME: page_home(c); break;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    case NETWORK: page_network(c); break;
    case DISPLAY_CFG: page_display_cfg(c); break;
    case KEYBOARD: page_keyboard(c); break;
    case ENV_SENSORS: page_env_sensors(c); break;
#endif
    case WIFI: page_wifi(c); break;
    case PROXY: page_proxy(c); break;
    case HATCH: page_hatch(c); break;
    case BLE: page_ble(c); break;
    case SOUND: page_sound(c); break;
    case SLEEP: page_sleep(c); break;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    case MAINT: page_maint(c); break;
#endif
    case BATTERY: page_battery(c); break;
    case POWER: page_power(c); break;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    case CLOCK: page_clock(c); break;
#endif
    default: break;
    }
    screen.target().setClipRect(Rect{0, 0, (int16_t)g_w, (int16_t)g_h});
    s_content_h = c.y + s_scroll - LIST_TOP;
    const int view_h = std::max(1, g_h - LIST_TOP);
    const int total_h = s_content_h + PAD_BOTTOM;
    const int max_sc = std::max(0, total_h - view_h);
    if (s_scroll > max_sc) {
        s_scroll = max_sc;
        request_draw();
    }
    if (max_sc > 0 && view_h > 32) {
        const int track_x = g_w - 10;
        const int track_y = LIST_TOP + 8;
        const int track_h = view_h - 16;
        int thumb_h = std::max(24, (track_h * view_h) / std::max(total_h, view_h));
        if (thumb_h > track_h) thumb_h = track_h;
        int thumb_y = track_y + ((track_h - thumb_h) * s_scroll) / max_sc;
        Paint ink = Paint::solid(Color::Black);
        screen.target().stroke(Rect{(int16_t)track_x, (int16_t)track_y, 5, (int16_t)track_h}, ink, 1, 2);
        screen.target().fill(Rect{(int16_t)track_x, (int16_t)thumb_y, 5, (int16_t)thumb_h}, ink, 2);
    }
}

void settings_setup(App &app)
{
    for (ActionId a = ACT_NAV; a < ACT_LAST; a++) app.on(a, on_action);
    show(HOME);
    settings_tick();
}

}  // namespace muse_eink
