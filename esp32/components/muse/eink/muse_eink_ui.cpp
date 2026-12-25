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
 * Muse's face on e-paper, drawn with FreeInk: the muse_ui.h API for boards
 * with CONFIG_MUSE_UI_FREEINK, in place of muse_ui.c. It shows what the LVGL
 * UI shows, where it shows it and in its fonts, in black on white:
 *
 * - The screen is drawn again when something on it changes, and Muse is
 *   animated a frame per frame_ms, each a fast (1-bit, differential)
 *   refresh. Fast refreshes leave a little ghosting, so every
 *   CLEAN_EVERY-th refresh is a full one, as is the first after a page
 *   change, an image, or sleep.
 * - Touch is read on its own task, so a press isn't missed while the panel
 *   refreshes: the mic, waking and the pairing confirmation act on it at
 *   once; taps and swipes reach the screen on its next pass.
 * - Asleep, the screen keeps its last picture (e-paper holds it with no
 *   power) after one clean refresh, and nothing is drawn until it wakes.
 */

#include <EInkDisplay.h>
#include <atomic>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <cmath>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
#include "driver/gpio.h"
#endif
#include "esp_wifi.h"
#if CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "muse_eink.h"
#include "muse_eink_priv.h"
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
#include "muse_eink_taurus_chat.h"
#include <dirent.h>
#include "esp_random.h"
#include "muse_sticky_push.h"
extern "C" bool muse_eink_taurus_consume_push_open(void);
#include "muse_clock.h"
#include "sticky_env_rtc.h"
#include "muse_eink_games.h"
#include "muse_eink_stocks.h"
#include "muse_eink_ha.h"
#include "muse_eink_tuner.h"
#include "muse_eink_toolbox.h"
#include "muse_eink_weather.h"
#include "muse_eink_notes.h"
#include "muse_eink_pomodoro.h"
#include "muse_eink_calendar.h"
#include "nvs.h"
#include "taurus/sticky_battery_care.h"
#include <time.h>
extern "C" bool muse_eink_taurus_flush_pending(void);
#endif
#include "muse_eink_board.h"

extern "C" {
#include "muse_ble.h"
#include "muse_board.h"
#include "muse_chat.h"
#include "muse_console.h"
#include "muse_input.h"
#include "muse_link.h"
#include "muse_mem.h"
#include "muse_menu.h"
#include "muse_pixel.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "muse_voice.h"
#include "muse_wifi.h"
}

extern "C" void sticky_set_power_tier_idx(int idx);
extern "C" void sticky_set_batt_care_idx(int idx);
extern "C" void sticky_touch_power_suspend(void);
extern "C" void sticky_touch_power_resume(void);

extern "C" bool muse_eink_slideshow_poll(void);

namespace muse_eink {

using freeink::ui::ActionEvent;
using freeink::ui::BitmapFormat;
using freeink::ui::BitmapMode;
using freeink::ui::BitmapRef;
using freeink::ui::InputSnapshot;
using freeink::ui::TextStyle;

const BoardRendering * __attribute__((weak)) board_rendering() { return nullptr; }
static const BoardRendering *s_board_rendering;

static const char *TAG = "muse_eink";

#define CLEAN_EVERY 30          /* fast refreshes between full ones */
#define TOUCH_POLL_MS 15
#define SWIPE_PX 80             /* horizontally, and more than vertically */
#define LONG_PRESS_MS 600
#define METER_SEGS 14
#define METER_SEG_PX 9
#define METER_GAP_PX 4
#define CAPTION_W 256           /* 16 columns of unscii_16, as muse_ui.c */
#define CAPTION_LINE_SPACE 2
#define ART_BLANK_ROWS 3
#define MINI_CELL_PX 2
#define MIC_PX 26
#define MIC_HIT_PAD 12

App *g_app;
int g_w = 480, g_h = 800;
static bool s_landscape = false;
static void layout(void);

static EInkDisplay s_display(0, 0, 0, 0, 0, 0);   /* pins come from FreeInk's board profile */
static freeink::ui::DisplayTarget *s_target;
freeink::ui::DisplayTarget *target(void) { return s_target; }
static TaskHandle_t s_task, s_touch_task;
static std::atomic<bool> s_ready{}, s_paused{}, s_dark{}, s_draw_now{}, s_want_face{};
static std::atomic<bool> s_face_active{true}, s_image_shown{};
static std::atomic<bool> s_pocket_lock{}; /* A72: timer-wake silent fetch touch gate */
static int s_fast_count;
static std::atomic<bool> s_need_clean{true};
static std::atomic<uint32_t> s_navigation_epoch{}, s_presented_epoch{};

/* The layout, worked out as muse_ui.c does for the full layout. */
static int s_canvas_px, s_dy, s_big_y;
struct ReplyBox {
    int px, y;              /* Muse's size and centre, offsets from the screen's centre */
    int cols, lines, w, h, top;
};
static ReplyBox s_read;     /* the read layout: replies on a speakerless board */

/* ─── Touch ─────────────────────────────────────────────────────────────── */

struct TouchEvent {
    int16_t x, y;
    bool down;
    bool is_move;
    int64_t time_us;
    uint32_t epoch;
};
static QueueHandle_t s_touch_q;
static std::atomic<bool> s_mic_visible{};

static bool mic_available(void)
{
    return s_mic_visible && s_face_active && !s_image_shown && !s_dark && !s_paused &&
           s_presented_epoch.load() == s_navigation_epoch.load();
}

struct TouchState {
    bool was_down, mic, swallow;
    int16_t x, y;
    uint32_t epoch;
};
static TouchState s_touch;

static void touch_sample(bool down, int16_t nx, int16_t ny)
{
    TouchState &t = s_touch;
    if (down) {
        t.x = nx;
        t.y = ny;
    }
    if (t.mic && !mic_available()) {
        muse_input_touch_talk(false);
        t.mic = false;
        t.swallow = true;   /* a held mic press must not become a Settings tap */
    }
    if (down && !t.was_down) {
        t.epoch = s_presented_epoch.load();
        bool waking = muse_state_asleep() || s_dark;
        /* As muse_ui.c's on_any_press. The pairing prompt draws no Confirm
         * control here: the whole screen is its Confirm, so on a touch board
         * one tap confirms it (a first setup or a re-setup), never as the
         * talk key's press. The waking touch never does. */
        if (!waking && muse_link_state() == MUSE_LINK_CONFIRM && muse_board->touch) {
            (void)muse_link_confirm_key_press();
        }
        muse_state_poke();
        t.swallow = false;
        t.mic = false;
        if (waking) {
            /* The waking touch only wakes, like the LVGL UI's sleep cover. */
            muse_state_set_asleep(false);
            t.swallow = true;
            if (s_task) xTaskNotifyGive(s_task);
        } else if (mic_available()) {
            int dx = t.x - g_w / 2, dy = t.y - (g_h - 50 - MIC_PX / 2);
            const int r = MIC_PX / 2 + MIC_HIT_PAD;
            if (dx * dx + dy * dy <= r * r) {
                muse_input_touch_talk(true);
                t.mic = true;
            }
        }
    }
    if (!down && t.was_down && t.mic) {
        muse_input_touch_talk(false);
        t.mic = false;
        t.swallow = true;
    }
    /* A mic press keeps ownership until release, even if the finger moves. */
    bool send_ev = (down != t.was_down);
    bool is_move = false;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    static int16_t s_last_mx = 0, s_last_my = 0;
    if (send_ev && down && !t.was_down) {
        s_last_mx = t.x;
        s_last_my = t.y;
    }
    const bool in_ink = taurus_chat_in_handwriting() || notes_in_handwriting();
    const int move_thresh = notes_in_handwriting() ? 4 : 6;
    if (!send_ev && down && t.was_down && in_ink) {
        if (abs(t.x - s_last_mx) >= move_thresh || abs(t.y - s_last_my) >= move_thresh) {
            s_last_mx = t.x;
            s_last_my = t.y;
            send_ev = true;
            is_move = true;
        }
    } else if (!send_ev && down && t.was_down && taurus_chat_want_hold_tick()) {
        static int64_t s_last_hold_us = 0;
        int64_t now_us = esp_timer_get_time();
        if (now_us - s_last_hold_us >= 140000LL) {
            s_last_hold_us = now_us;
            send_ev = true;
            is_move = true;
        }
    }
#endif
    if (!t.swallow && !t.mic && send_ev) {
        TouchEvent e = {t.x, t.y, down, is_move, esp_timer_get_time(), t.epoch};
        if (xQueueSend(s_touch_q, &e, 0) == pdTRUE && s_task) xTaskNotifyGive(s_task);
    }
    t.was_down = down;
}

extern "C" bool muse_eink_is_pocket_locked(void)
{
    return s_pocket_lock.load();
}

extern "C" void muse_eink_set_pocket_lock(bool locked)
{
    bool prev = s_pocket_lock.exchange(locked);
    if (locked && s_touch.mic) {
        muse_input_touch_talk(false);
        s_touch.mic = false;
        s_touch.swallow = true;
    }
    if (prev != locked) {
        if (!locked && s_touch_task) xTaskNotifyGive(s_touch_task);
        if (s_ready && s_task) xTaskNotifyGive(s_task);
    }
}

static void touch_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (s_paused || s_pocket_lock) {
            if (s_touch.mic) {
                muse_input_touch_talk(false);
                s_touch.mic = false;
                s_touch.swallow = true;
            }
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        if (s_dark) {
            if (s_touch.mic) {
                muse_input_touch_talk(false);
                s_touch.mic = false;
                s_touch.swallow = true;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
#endif
        vTaskDelay(pdMS_TO_TICKS(TOUCH_POLL_MS));
        int16_t x = 0, y = 0;
        bool down = muse_board->touch_read(&x, &y);
        if (down && s_landscape) {
            int16_t lx = (int16_t)(s_display.getDisplayHeight() - 1 - y);
            int16_t ly = x;
            x = lx;
            y = ly;
        }
        touch_sample(down, x, y);
    }
}

/* ─── Drawing helpers ───────────────────────────────────────────────────── */

int line_height(FontId font)
{
    return s_target->lineHeight(font);
}

/* The next codepoint's bytes. */
static size_t utf8_len(const char *s)
{
    return utf8_scalar_bytes(s);
}

static int run_width(FontId font, const char *text, size_t len)
{
    char buf[160];
    int w = 0;
    while (len) {
        size_t n = utf8_prefix_bytes(text, len < sizeof(buf) - 1 ? len : sizeof(buf) - 1);
        memcpy(buf, text, n);
        buf[n] = 0;
        sanitize_utf8(buf);
        w += s_target->measureText(font, buf, TextStyle{}).width;
        text += n;
        len -= n;
    }
    return w;
}

int text_width(FontId font, const char *text, int letter_space)
{
    const char *end = strchr(text, '\n');
    size_t len = end ? (size_t)(end - text) : strlen(text);
    int n = 0;
    for (size_t i = 0; i < len; i += utf8_len(text + i)) n++;
    return run_width(font, text, len) + (n > 1 ? (n - 1) * letter_space : 0);
}

static void draw_run(int x, int y, FontId font, const char *text, size_t len, Color color, int letter_space)
{
    TextStyle style;
    style.font = font;
    style.color = color;
    char buf[160];
    while (len) {
        /* A codepoint at a time with letter spacing, else as much as fits. */
        size_t n = letter_space ? utf8_len(text) : utf8_prefix_bytes(text, len < sizeof(buf) - 1 ? len : sizeof(buf) - 1);
        memcpy(buf, text, n);
        buf[n] = 0;
        sanitize_utf8(buf);
        int w = s_target->measureText(font, buf, style).width;
        s_target->text(Rect{(int16_t)x, (int16_t)y, (int16_t)(w + 2), (int16_t)line_height(font)}, buf, style);
        x += w + letter_space;
        text += n;
        len -= n;
    }
}

void draw_text(int x, int y, FontId font, const char *text, Color color, int letter_space)
{
    const char *end = strchr(text, '\n');
    draw_run(x, y, font, text, end ? (size_t)(end - text) : strlen(text), color, letter_space);
}

void draw_text_centered(int cx, int y, FontId font, const char *text, Color color, int letter_space)
{
    draw_text(cx - text_width(font, text, letter_space) / 2, y, font, text, color, letter_space);
}

/* The next line of `text` that fits w px: broken at a space if it can be,
 * else between codepoints (as CJK breaks). Returns its length; *next is
 * where the following line starts. */
static size_t fit_line(FontId font, const char *text, int w, const char **next)
{
    size_t brk = 0, i = 0;
    for (; text[i] && text[i] != '\n'; i += utf8_len(text + i)) {
        if (text[i] == ' ') brk = i;
        size_t end = i + utf8_len(text + i);
        if (run_width(font, text, end) > w && i > 0) {
            size_t n = brk ? brk : i;
            *next = text + n + (text[n] == ' ');
            return n;
        }
    }
    *next = text + i + (text[i] == '\n');
    return i;
}

int wrapped_lines(int w, FontId font, const char *text)
{
    int lines = 0;
    while (*text) {
        fit_line(font, text, w, &text);
        lines++;
    }
    return lines;
}

int draw_wrapped(int x, int y, int w, FontId font, const char *text, int max_lines, int line_space, bool center,
                 Color color)
{
    int lines = 0;
    while (*text && lines < max_lines) {
        const char *next;
        size_t n = fit_line(font, text, w, &next);
        char buf[160];
        n = utf8_prefix_bytes(text, n < sizeof(buf) - 4 ? n : sizeof(buf) - 4);
        memcpy(buf, text, n);
        buf[n] = 0;
        if (lines == max_lines - 1 && *next) {
            /* More than fits: end in dots, as LVGL's LONG_MODE_DOTS. */
            while (n && text_width(font, buf) + text_width(font, "...") > w) {
                do n--; while (n && ((unsigned char)buf[n] & 0xC0) == 0x80);
                buf[n] = 0;
            }
            memcpy(buf + n, "...", 4);
        }
        int lx = center ? x + (w - text_width(font, buf)) / 2 : x;
        draw_text(lx, y + lines * (line_height(font) + line_space), font, buf, color);
        lines++;
        text = next;
    }
    return lines;
}

[[maybe_unused]] static void dot(int cx, int cy, int r, Paint paint)
{
    s_target->fill(Rect{(int16_t)(cx - r), (int16_t)(cy - r), (int16_t)(2 * r), (int16_t)(2 * r)}, paint, (uint8_t)r);
}

/* ─── Muse ──────────────────────────────────────────────────────────────── */

/* Muse's pixel art in his own colours, dithered to ink on paper: the LVGL
 * UI's black background (C_BG, the art's only pure black) is the paper, and
 * every other colour gets ink by how dark it is, in a 4x4 ordered dither,
 * which a fast refresh shows as well as a full one. */
static uint8_t *s_art;          /* 1 bit per pixel, s_art_px square */
static int s_art_px;
static uint16_t *s_art_rows;    /* muse_pixel_scale's RGB565, ART_STRIP rows at a time */
#define ART_STRIP 16

static void render_art(int px)
{
    static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    if (px != s_art_px) {
        muse_pixel_set_size(px);
        s_art_px = px;
    }
    int stride = (px + 7) / 8;
    memset(s_art, 0, (size_t)stride * px);
    for (int y0 = 0; y0 < px; y0 += ART_STRIP) {
        int y1 = y0 + ART_STRIP - 1 < px - 1 ? y0 + ART_STRIP - 1 : px - 1;
        muse_pixel_scale(s_art_rows, px, 0, px - 1, y0, y1);
        for (int y = y0; y <= y1; y++) {
            const uint16_t *row = s_art_rows + (size_t)(y - y0) * px;
            uint8_t *dst = s_art + (size_t)y * stride;
            for (int x = 0; x < px; x++) {
                uint16_t p = row[x];
                if (!p) continue;   /* the background */
                int r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
                int luma = (77 * (r * 255 / 31) + 150 * (g * 255 / 63) + 29 * (b * 255 / 31)) >> 8;
                if ((255 - luma) * 17 / 256 > BAYER[y & 3][x & 3]) dst[x >> 3] |= 0x80 >> (x & 7);
            }
        }
    }
}

static char s_muse_bubble[64] = "";
static int64_t s_muse_bubble_until_us = 0;
static uint8_t s_muse_bubble_idx = 0;

struct QuickPromptItem {
    char label[20];
    char prompt[128];
};
static constexpr int kQuickPromptCount = 4;
static constexpr const char *kQuickPromptNvsNs = "muse_qp";
static QuickPromptItem s_quick_prompts[kQuickPromptCount] = {
    { "翻譯", "請翻譯以下我說的內容：" },
    { "摘要", "請幫我條列摘要以下我說的內容：" },
    { "紀錄", "請幫我整理並紀錄以下我說的內容：" },
    { "待辦", "請從以下內容萃取出待辦事項與時間：" },
};
static bool s_quick_prompts_loaded = false;
static char s_pending_qp_label[24] = "";
static char s_pending_qp_text[160] = "";

static void quick_prompts_load(void)
{
    if (s_quick_prompts_loaded) return;
    s_quick_prompts_loaded = true;
    nvs_handle_t nh = 0;
    if (nvs_open(kQuickPromptNvsNs, NVS_READONLY, &nh) != ESP_OK) return;
    for (int i = 0; i < kQuickPromptCount; ++i) {
        char lk[8], pk[8];
        snprintf(lk, sizeof(lk), "l%d", i);
        snprintf(pk, sizeof(pk), "p%d", i);
        size_t llen = sizeof(s_quick_prompts[i].label);
        size_t plen = sizeof(s_quick_prompts[i].prompt);
        char lbuf[20] = {}, pbuf[128] = {};
        if (nvs_get_str(nh, lk, lbuf, &llen) == ESP_OK && lbuf[0]) {
            strlcpy(s_quick_prompts[i].label, lbuf, sizeof(s_quick_prompts[i].label));
        }
        if (nvs_get_str(nh, pk, pbuf, &plen) == ESP_OK && pbuf[0]) {
            strlcpy(s_quick_prompts[i].prompt, pbuf, sizeof(s_quick_prompts[i].prompt));
        }
    }
    nvs_close(nh);
}

extern "C" bool muse_ui_set_quick_prompt(int idx, const char *label, const char *prompt)
{
    if (idx < 0 || idx >= kQuickPromptCount || !label || !label[0] || !prompt || !prompt[0]) return false;
    quick_prompts_load();
    strlcpy(s_quick_prompts[idx].label, label, sizeof(s_quick_prompts[idx].label));
    strlcpy(s_quick_prompts[idx].prompt, prompt, sizeof(s_quick_prompts[idx].prompt));
    nvs_handle_t nh = 0;
    if (nvs_open(kQuickPromptNvsNs, NVS_READWRITE, &nh) == ESP_OK) {
        char lk[8], pk[8];
        snprintf(lk, sizeof(lk), "l%d", idx);
        snprintf(pk, sizeof(pk), "p%d", idx);
        nvs_set_str(nh, lk, s_quick_prompts[idx].label);
        nvs_set_str(nh, pk, s_quick_prompts[idx].prompt);
        nvs_commit(nh);
        nvs_close(nh);
    }
    request_draw();
    return true;
}

extern "C" void muse_ui_reset_quick_prompts(void)
{
    static const QuickPromptItem kDefaults[kQuickPromptCount] = {
        { "翻譯", "請翻譯以下我說的內容：" },
        { "摘要", "請幫我條列摘要以下我說的內容：" },
        { "紀錄", "請幫我整理並紀錄以下我說的內容：" },
        { "待辦", "請從以下內容萃取出待辦事項與時間：" },
    };
    memcpy(s_quick_prompts, kDefaults, sizeof(s_quick_prompts));
    s_quick_prompts_loaded = true;
    nvs_handle_t nh = 0;
    if (nvs_open(kQuickPromptNvsNs, NVS_READWRITE, &nh) == ESP_OK) {
        nvs_erase_all(nh);
        nvs_commit(nh);
        nvs_close(nh);
    }
    request_draw();
}

static void start_quick_prompt_recording(const char *label, const char *prompt)
{
    s_muse_bubble_until_us = 0;
    strlcpy(s_pending_qp_label, label ? label : "", sizeof(s_pending_qp_label));
    strlcpy(s_pending_qp_text, prompt ? prompt : "", sizeof(s_pending_qp_text));
    muse_input_touch_talk(true);
    s_draw_now = true;
    request_draw();
}

static void draw_art(int cx, int cy)
{
    BitmapRef ref;
    ref.data = s_art;
    ref.width = (uint16_t)s_art_px;
    ref.height = (uint16_t)s_art_px;
    ref.format = BitmapFormat::BW1;
    ref.progmem = false;
    s_target->bitmap(Rect{(int16_t)(cx - s_art_px / 2), (int16_t)(cy - s_art_px / 2), (int16_t)s_art_px,
                          (int16_t)s_art_px},
                     ref, BitmapMode::Center);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (s_dark) {
        /* Sleeping Zzz bubble above-right of Muse */
        int zx = cx + 62;
        int zy = cy - 78;
        s_target->fill(Rect{(int16_t)(zx - 4), (int16_t)(zy - 4), 56, 26}, Paint::solid(Color::White));
        s_target->stroke(Rect{(int16_t)(zx - 4), (int16_t)(zy - 4), 56, 26}, Paint::solid(Color::Black), 1, 8);
        draw_text_centered(zx + 24, zy + 1, FONT_M16, "Zzz", Color::Black);
    }
#endif
}

/* ─── The face's state, as last drawn ───────────────────────────────────── */

static const char *const MODE_NAMES[MUSE_MODE_COUNT] = {
    "WAKING UP", "READY", "LISTENING", "THINKING", "SPEAKING", "ERROR", "GOODBYE",
};

struct Face {
    muse_mode_t mode;
    const char *state;
    char name[32];
    char power[32];
    bool wifi, ble, ble_connected;
    muse_wifi_state_t wifi_state;
    bool mic;
    int ring;               /* progress, 0..1000 */
    int bar_x;              /* where the thinking segment is */
    int lit;                /* meter segments */
    bool answering;
    char caption[MUSE_CAPTION_MAX];
    char pair_title[24], pair_code[24], pair_hint[40];
    bool confirm;           /* the card is Link's setup prompt */
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    sticky_clock_snap_t clock_snap;
    bool ds_sleeping_banner;
#endif
    bool operator==(const Face &o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
};
static Face s_face, s_drawn;
static unsigned s_prompt_presents;   /* presents since the frame that first showed Link's setup prompt */
static uint32_t s_caption_version;
static float s_level;

static const char *idle_name(muse_wifi_state_t wifi)
{
    static bool joined;
    switch (wifi) {
    case MUSE_WIFI_CONNECTED: joined = true; return MODE_NAMES[MUSE_MODE_IDLE];
    case MUSE_WIFI_OFF: return "WI-FI OFF";
    case MUSE_WIFI_NO_NETWORK: return "SET UP WI-FI";
    case MUSE_WIFI_NOT_NEARBY: return "NO WI-FI";
    default: return joined ? "RECONNECTING" : "CONNECTING";
    }
}

/* Reads everything the face shows, as muse_ui.c's frame_tick does. */
static void read_face(float now)
{
    Face &f = s_face;
    /* Everything is read again but the caption, which muse_state_caption()
     * hands over only when it changes. */
    static char caption[MUSE_CAPTION_MAX];
    memcpy(caption, f.caption, sizeof(caption));
    memset(&f, 0, sizeof(f));
    memcpy(f.caption, caption, sizeof(caption));
    float mode_t;
    f.mode = muse_state_mode(&mode_t);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    {
        struct tm ltm{};
        bool has_tm = muse_clock_local(&ltm);
        float tc = 0.0f, rh = 0.0f;
        bool has_env = sticky_sht40_get_cached(&tc, &rh, false);
        muse_power_t pwr_c = muse_state_power();
        f.clock_snap.valid = has_tm ? 1 : 0;
        if (has_tm) {
            f.clock_snap.hour = (uint8_t)ltm.tm_hour;
            f.clock_snap.min = (uint8_t)ltm.tm_min;
            f.clock_snap.month = (uint8_t)(ltm.tm_mon + 1);
            f.clock_snap.mday = (uint8_t)ltm.tm_mday;
            f.clock_snap.wday = (uint8_t)ltm.tm_wday;
        }
        f.clock_snap.is_24h = muse_clock_24h() ? 1 : 0;
        f.clock_snap.temp_x10 = has_env ? (int16_t)(tc * 10.0f + (tc >= 0.0f ? 0.5f : -0.5f)) : INT16_MIN;
        f.clock_snap.rh_x10 = has_env ? (int16_t)(rh * 10.0f + 0.5f) : INT16_MIN;
        f.clock_snap.batt_pct = (pwr_c.battery_pct >= 0 && pwr_c.battery_pct <= 100) ? (int8_t)pwr_c.battery_pct : -1;
    }
#endif

    muse_wifi_status_t w;
    muse_wifi_status(&w);
    f.wifi = w.state == MUSE_WIFI_CONNECTED || w.state == MUSE_WIFI_CONNECTING || w.state == MUSE_WIFI_FAILED;
    f.wifi_state = w.state;
    f.state = f.mode == MUSE_MODE_IDLE ? idle_name(w.state) : MODE_NAMES[f.mode];
    muse_ble_status_t b;
    muse_ble_status(&b);
    f.ble = b.state != MUSE_BLE_OFF;
    f.ble_connected = b.state == MUSE_BLE_CONNECTED;

    muse_hatch_status_t h;
    muse_hatch_status(&h);
    bool paired = h.state != MUSE_HATCH_NOT_SET;
    if (!paired) {
        const char *shown = b.name;
        if ((int)strlen(shown) * text_width(FONT_UNSCII16, "M") > g_w) {
            const char *tail = strrchr(shown, '-');
            if (tail && tail[1]) shown = tail + 1;
        }
        strlcpy(f.name, shown, sizeof(f.name));
    }
    f.mic = paired && (muse_board->audio_init || muse_board->mic_init);

    bool confirm = !b.passkey && muse_link_state() == MUSE_LINK_CONFIRM;
    if (!confirm && muse_link_state() == MUSE_LINK_CONFIRM) {
        muse_link_prompt_hidden();  /* the passkey replaced it on the card: disarmed */
    }
    f.confirm = confirm;   /* it arms once a presented frame shows it (ui_task) */
    if (confirm) {
        strlcpy(f.pair_title, "Pair with Muse app", sizeof(f.pair_title));
        if (muse_board->touch_talk || !muse_board->audio_init) {
            strlcpy(f.pair_code, "Tap screen", sizeof(f.pair_code));
            strlcpy(f.pair_hint, "Tap to confirm pairing", sizeof(f.pair_hint));
        } else {
            strlcpy(f.pair_code, "Press button", sizeof(f.pair_code));
            snprintf(f.pair_hint, sizeof(f.pair_hint), "Press the %s button", muse_board->talk_button);
        }
    } else if (b.passkey) {
        strlcpy(f.pair_title, "Pairing code", sizeof(f.pair_title));
        snprintf(f.pair_code, sizeof(f.pair_code), "%06lu", (unsigned long)b.passkey);
        strlcpy(f.pair_hint, "Enter it on your phone", sizeof(f.pair_hint));
    }

    muse_power_t p = muse_state_power();
    if (p.battery_pct < 0) strlcpy(f.power, p.usb ? "USB POWER" : "BATTERY --%", sizeof(f.power));
    else snprintf(f.power, sizeof(f.power), p.charging ? "CHARGING %d%%" : "BATTERY %d%%", p.battery_pct);

    if (f.mode == MUSE_MODE_LISTENING || f.mode == MUSE_MODE_SPEAKING) {
        f.ring = (int)(muse_state_progress() * 1000);
    } else if (f.mode == MUSE_MODE_THINKING) {
        f.ring = 1000 / 6;
        f.bar_x = (int)(now * g_w) % g_w;
    }
    float level = muse_state_level();
    s_level += (level - s_level) * (level > s_level ? 0.6f : 0.2f);
    if (f.mode == MUSE_MODE_LISTENING) f.lit = (int)lroundf(s_level * METER_SEGS);

    /* No speaker: a reply is read, so it always gets the read layout. */
    f.answering = f.mode == MUSE_MODE_THINKING || f.mode == MUSE_MODE_SPEAKING;
    muse_state_caption(f.caption, sizeof(f.caption), &s_caption_version);
}

/* ─── The face ──────────────────────────────────────────────────────────── */

enum : freeink::ui::ActionId { ACTION_MUSE = 1, ACTION_IMAGE, ACTION_CHAT, ACTION_TOOLBOX, ACTION_CANCEL_REC, ACTION_SEND_REC, ACTION_QP_0, ACTION_QP_1, ACTION_QP_2, ACTION_QP_3, ACTION_QP_CUSTOM };

static void draw_mic(int cx, int top, int size)
{
    /* muse_ui.c's make_mic: a capsule, its cradle, stem and base. */
    int stroke = size / 10 > 1 ? size / 10 : 1;
    Paint ink = Paint::solid(Color::Black);
    int hw = size * 3 / 8, hh = size * 9 / 16;
    s_target->fill(Rect{(int16_t)(cx - hw / 2), (int16_t)top, (int16_t)hw, (int16_t)hh}, ink, (uint8_t)(hw / 2));
    int cd = size * 5 / 8 + stroke, cr = cd / 2;
    for (int a = 0; a <= 180; a += 3) {
        float t = (float)a * (float)M_PI / 180.0f;
        int x = cx + (int)lroundf((cr - stroke / 2) * cosf(t)), y = top + cr + (int)lroundf((cr - stroke / 2) * sinf(t));
        s_target->fill(Rect{(int16_t)(x - stroke / 2), (int16_t)(y - stroke / 2), (int16_t)stroke, (int16_t)stroke}, ink);
    }
    s_target->fill(Rect{(int16_t)(cx - stroke / 2), (int16_t)(top + size * 5 / 8), (int16_t)stroke,
                        (int16_t)(size * 7 / 8 - size * 5 / 8)}, ink);
    s_target->fill(Rect{(int16_t)(cx - hw / 2), (int16_t)(top + size * 7 / 8), (int16_t)hw, (int16_t)stroke}, ink);
}

static void draw_status_line(const Face &f, int y, int cx_override = -1)
{
    /* Wi-Fi and Bluetooth icons in montserrat_14, then the power label, in a
     * centred row 8 px apart. */
    const char *tok = muse_link_sdk_token();
    const bool no_token = (!tok || !tok[0]);
    const char *tok_lbl = no_token ? "[NoToken]" : "";
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    /* Sticky renders low-battery alert in top-right header; omit tiny redundant BATTERY% here */
    const bool show_power = false;
#else
    const bool show_power = (f.power[0] != '\0');
#endif
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    const int wifi_r = f.answering ? 12 : 22;
    const int wifi_w = wifi_r * 2 + 2;
    const WifiBadgeState wb_st = (f.wifi_state == MUSE_WIFI_CONNECTED) ? WifiBadgeState::Connected
                               : (f.wifi_state == MUSE_WIFI_CONNECTING) ? WifiBadgeState::Connecting
                                                                        : WifiBadgeState::Disconnected;
#else
    const int wifi_w = f.wifi ? text_width(FONT_M14, LV_SYMBOL_WIFI) : 0;
#endif
    int widths[4] = {wifi_w,
                     f.ble ? text_width(FONT_M14, LV_SYMBOL_BLUETOOTH) : 0,
                     show_power ? text_width(FONT_UNSCII8, f.power) : 0,
                     no_token ? text_width(FONT_UNSCII8, tok_lbl) : 0};
    int total = 0, n = 0;
    for (int w : widths) {
        if (w) {
            total += w;
            n++;
        }
    }
    total += n > 1 ? (n - 1) * 10 : 0;
    const int cx_pos = (cx_override > 0) ? cx_override : (g_w / 2);
    int x = cx_pos - total / 2;
    int lh = line_height(FONT_M14);
    if (widths[0]) {
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        draw_wifi_badge(x + wifi_r + 1, y + (f.answering ? 9 : 14), wifi_r, wb_st, Color::Black);
#else
        draw_text(x, y, FONT_M14, LV_SYMBOL_WIFI);
#endif
        x += widths[0] + 10;
    }
    if (widths[1]) {
        draw_text(x, y, FONT_M14, LV_SYMBOL_BLUETOOTH, f.ble_connected ? Color::Black : Color::DarkGray);
        x += widths[1] + 8;
    }
    if (widths[2]) {
        draw_text(x, y + (lh - line_height(FONT_UNSCII8)) / 2, FONT_UNSCII8, f.power);
        x += widths[2] + 8;
    }
    if (widths[3]) draw_text(x, y + (lh - line_height(FONT_UNSCII8)) / 2, FONT_UNSCII8, tok_lbl);
}

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
void draw_icon_temp(int x, int y, Color color)
{
    Paint ink = Paint::solid(color);
    /* Thermometer stem (4x11) + rounded bulb (8x7) inside 12x18 box */
    s_target->stroke(Rect{(int16_t)(x + 4), (int16_t)y, 4, 11}, ink, 1, 2);
    s_target->fill(Rect{(int16_t)(x + 5), (int16_t)(y + 4), 2, 7}, ink);
    s_target->fill(Rect{(int16_t)(x + 2), (int16_t)(y + 10), 8, 7}, ink, 3);
}

void draw_icon_hum(int x, int y, Color color)
{
    Paint ink = Paint::solid(color);
    /* Water droplet silhouette inside 12x18 box */
    s_target->fill(Rect{(int16_t)(x + 5), (int16_t)(y + 1), 2, 3}, ink);
    s_target->fill(Rect{(int16_t)(x + 4), (int16_t)(y + 4), 4, 3}, ink);
    s_target->fill(Rect{(int16_t)(x + 2), (int16_t)(y + 7), 8, 4}, ink, 2);
    s_target->fill(Rect{(int16_t)(x + 1), (int16_t)(y + 10), 10, 6}, ink, 4);
}

void draw_icon_batt(int x, int y, int pct, Color color)
{
    Paint ink = Paint::solid(color);
    /* 22x12 battery body + 2x6 positive nub */
    s_target->stroke(Rect{(int16_t)x, (int16_t)y, 20, 12}, ink, 1, 2);
    s_target->fill(Rect{(int16_t)(x + 20), (int16_t)(y + 3), 2, 6}, ink);
    int clamped = (pct < 0) ? 0 : (pct > 100 ? 100 : pct);
    int fw = (14 * clamped + 50) / 100;
    if (fw > 0) {
        s_target->fill(Rect{(int16_t)(x + 3), (int16_t)(y + 3), (int16_t)fw, 6}, ink);
    }
}

static void draw_roman_diag_span(int x0, int y0, int x1, int y1, int w, Paint ink)
{
    int dy = y1 - y0;
    if (dy <= 0) return;
    int hw = w / 2;
    for (int y = y0; y <= y1; ++y) {
        int x = x0 + (x1 - x0) * (y - y0) / dy;
        s_target->fill(Rect{(int16_t)(x - hw), (int16_t)y, (int16_t)w, 1}, ink);
    }
}

static int roman_glyph_width(char ch)
{
    switch (ch) {
    case 'I': return 21;
    case 'V': return 44;
    case 'X': return 44;
    default:  return 20;
    }
}

static void draw_roman_hour_serif(int cx, int top_y, int hour_12)
{
    static const char *const kRomanHours[12] = {
        "XII", "I", "II", "III", "IV", "V", "VI", "VII", "VIII", "IX", "X", "XI"
    };
    const char *s = kRomanHours[hour_12 % 12];
    const int H = 66;
    const int gap = 7;
    const int sh = 4;
    Paint ink = Paint::solid(Color::Black);

    int total_w = 0;
    int len = (int)strlen(s);
    for (int i = 0; i < len; ++i) {
        total_w += roman_glyph_width(s[i]);
        if (i + 1 < len) total_w += gap;
    }
    int x = cx - total_w / 2;
    for (int i = 0; i < len; ++i) {
        char ch = s[i];
        int gw = roman_glyph_width(ch);
        if (ch == 'I') {
            int gx = x + gw / 2;
            s_target->fill(Rect{(int16_t)x, (int16_t)top_y, (int16_t)gw, (int16_t)sh}, ink);
            s_target->fill(Rect{(int16_t)(gx - 3), (int16_t)top_y, 7, (int16_t)H}, ink);
            s_target->fill(Rect{(int16_t)x, (int16_t)(top_y + H - sh), (int16_t)gw, (int16_t)sh}, ink);
        } else if (ch == 'V') {
            int lx = x + 8;
            int rx = x + gw - 8;
            int mx = x + gw / 2;
            s_target->fill(Rect{(int16_t)x, (int16_t)top_y, 16, (int16_t)sh}, ink);
            s_target->fill(Rect{(int16_t)(x + gw - 14), (int16_t)top_y, 14, (int16_t)sh}, ink);
            draw_roman_diag_span(lx, top_y, mx - 1, top_y + H - 1, 7, ink);
            draw_roman_diag_span(rx, top_y, mx + 1, top_y + H - 1, 5, ink);
        } else if (ch == 'X') {
            int lx = x + 8;
            int rx = x + gw - 8;
            s_target->fill(Rect{(int16_t)x, (int16_t)top_y, 16, (int16_t)sh}, ink);
            s_target->fill(Rect{(int16_t)(x + gw - 14), (int16_t)top_y, 14, (int16_t)sh}, ink);
            s_target->fill(Rect{(int16_t)x, (int16_t)(top_y + H - sh), 14, (int16_t)sh}, ink);
            s_target->fill(Rect{(int16_t)(x + gw - 16), (int16_t)(top_y + H - sh), 16, (int16_t)sh}, ink);
            draw_roman_diag_span(lx, top_y, rx, top_y + H - 1, 7, ink);
            draw_roman_diag_span(rx, top_y, lx, top_y + H - 1, 5, ink);
        }
        x += gw + gap;
    }
}

void draw_icon_lock(int x, int y, Color color)
{
    Paint ink = Paint::solid(color);
    Paint bg = Paint::solid(Color::White);
    /* 14x16 crisp 1-bit vector padlock: rounded shackle + solid body + keyhole */
    s_target->fill(Rect{(int16_t)(x + 3), (int16_t)y, 8, 2}, ink);
    s_target->fill(Rect{(int16_t)(x + 2), (int16_t)(y + 1), 2, 6}, ink);
    s_target->fill(Rect{(int16_t)(x + 10), (int16_t)(y + 1), 2, 6}, ink);
    s_target->fill(Rect{(int16_t)x, (int16_t)(y + 6), 14, 10}, ink, 2);
    /* Clear center keyhole for high-contrast E-Ink readability */
    s_target->fill(Rect{(int16_t)(x + 5), (int16_t)(y + 9), 4, 3}, bg);
    s_target->fill(Rect{(int16_t)(x + 6), (int16_t)(y + 12), 2, 2}, bg);
}

static void draw_sticky_clock_header(const sticky_clock_snap_t &snap, bool deep_sleep_mode)
{
    static const char *const kWdayZh[7] = {"日", "一", "二", "三", "四", "五", "六"};
    const bool land = (g_w > g_h) && !deep_sleep_mode;
    const int cx = land ? (g_w / 4) : (g_w / 2);
    const int band_w = land ? (g_w / 2 - 4) : g_w;

    /* Clear top clock band y = 0 .. 176 */
    s_target->fill(Rect{0, 0, (int16_t)band_w, 176}, Paint::solid(Color::White));

    /* Top-right status slot: low-battery alert (<= 20%) takes priority; Pocket Lock
     * padlock replaces it when > 20% or sits cleanly to its left when both are active. */
    int right_x = g_w - 20;
    if (snap.batt_pct >= 0 && snap.batt_pct <= 20) {
        char bstr[12];
        snprintf(bstr, sizeof(bstr), "%d%%", (int)snap.batt_pct);
        int bw = text_width(FONT_M14, bstr);
        int bx = right_x - bw;
        int batt_x = bx - 26;
        draw_icon_batt(batt_x, 12, (int)snap.batt_pct, Color::Black);
        draw_text(bx, 10, FONT_M14, bstr, Color::Black);
        right_x = batt_x - 8;
    }
    if (s_pocket_lock.load()) {
        draw_icon_lock(right_x - 14, 10, Color::Black);
    }

    /* Row 1: Giant clock (active HH:MM, or vector serifed Roman numeral I..XII in deep sleep) */
    if (deep_sleep_mode) {
        if (snap.valid) {
            draw_roman_hour_serif(cx, 20, snap.hour % 12);
        } else {
            draw_text_centered(cx, 12, FONT_M84, "--", Color::Black, 2);
        }
    } else {
        char tbuf[16];
        if (snap.valid) {
            int disp_h = snap.hour;
            if (!snap.is_24h) {
                disp_h = disp_h % 12;
                if (disp_h == 0) disp_h = 12;
            }
            snprintf(tbuf, sizeof(tbuf), "%02d:%02d", disp_h, (int)snap.min);
        } else {
            snprintf(tbuf, sizeof(tbuf), "--:--");
        }
        draw_text_centered(cx, 12, FONT_M84, tbuf, Color::Black, 2);
    }

    /* Row 2: Minimalist date "12/15 二" with day number larger than month (no temp/hum here) */
    if (snap.valid && snap.month >= 1 && snap.month <= 12) {
        int wd = (snap.wday < 7) ? snap.wday : 0;
        char mbuf[8], dbuf[8], wbuf[12];
        snprintf(mbuf, sizeof(mbuf), "%d/", (int)snap.month);
        snprintf(dbuf, sizeof(dbuf), "%d", (int)snap.mday);
        snprintf(wbuf, sizeof(wbuf), " 週%s", kWdayZh[wd]);
        int wm = text_width(FONT_M20, mbuf);
        int wd_px = text_width(FONT_M36, dbuf);
        int ww = text_width(FONT_M20, wbuf);
        int total_w = wm + 2 + wd_px + 4 + ww;
        int x0 = cx - total_w / 2;
        draw_text(x0, 124, FONT_M20, mbuf, Color::Black);
        draw_text(x0 + wm + 2, 110, FONT_M36, dbuf, Color::Black);
        draw_text(x0 + wm + 2 + wd_px + 4, 124, FONT_M20, wbuf, Color::Black);
    }

    /* Crisp bottom hairline divider */
    if (land) {
        s_target->fill(Rect{24, 170, (int16_t)(band_w - 48), 1}, Paint::solid(Color::Black));
        s_target->fill(Rect{(int16_t)(g_w / 2), 20, 1, (int16_t)(g_h - 116)}, Paint::solid(Color::Black));
    } else {
        s_target->fill(Rect{28, 170, (int16_t)(g_w - 56), 1}, Paint::solid(Color::Black));
    }
}
#endif

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
static void draw_sticky_sun_moon_arc(Screen &screen, const Face &f)
{
    auto &frame = screen.frame();
    const bool land = (g_w > g_h);
    const int cx = land ? (g_w / 4) : (g_w / 2);
    const int arc_y = land ? 296 : 622;
    const int rx = land ? 104 : 112;
    const int ry = land ? 34 : 36;
    Paint ink = Paint::solid(Color::Black);

    /* Horizon baseline */
    s_target->fill(Rect{(int16_t)(cx - rx - 14), (int16_t)arc_y, (int16_t)(2 * (rx + 14)), 1}, ink);

    /* Dotted semicircle arc */
    for (int i = 0; i <= 36; ++i) {
        if (i % 2 == 1) continue;
        float theta = 3.1415926f * (float)i / 36.0f; /* 0 = right, pi = left */
        int px = cx - (int)lroundf((float)rx * cosf(theta));
        int py = arc_y - (int)lroundf((float)ry * sinf(theta));
        s_target->fill(Rect{(int16_t)px, (int16_t)py, 2, 2}, ink);
    }

    int hr = f.clock_snap.valid ? (int)f.clock_snap.hour : 12;
    int mn = f.clock_snap.valid ? (int)f.clock_snap.min : 0;
    int sr_min = 6 * 60;
    int ss_min = 18 * 60;
    if (f.clock_snap.valid) {
        struct tm ltm{};
        if (muse_clock_local(&ltm)) {
            int64_t ums = 0;
            int16_t off_min = 480;
            uint8_t fl = 0;
            muse_clock_get(&ums, &off_min, &fl);
            double lat = 25.0120, lon = 121.4657;
            weather_get_coords(&lat, &lon);
            /* NOAA solar sunrise/sunset approximation (zenith 90.833 deg) */
            const double pi = 3.14159265358979323846;
            double gamma = 2.0 * pi / 365.0 * ((double)ltm.tm_yday + 0.5);
            double eqtime = 229.18 * (0.000075 + 0.001868 * cos(gamma) - 0.032077 * sin(gamma)
                                      - 0.014615 * cos(2.0 * gamma) - 0.040849 * sin(2.0 * gamma));
            double decl = 0.006918 - 0.399912 * cos(gamma) + 0.070257 * sin(gamma)
                          - 0.006758 * cos(2.0 * gamma) + 0.000907 * sin(2.0 * gamma)
                          - 0.002697 * cos(3.0 * gamma) + 0.00148 * sin(3.0 * gamma);
            double lat_r = lat * pi / 180.0;
            double cos_ha = (cos(90.833 * pi / 180.0) / (cos(lat_r) * cos(decl))) - tan(lat_r) * tan(decl);
            if (cos_ha > -1.0 && cos_ha < 1.0) {
                double ha_deg = acos(cos_ha) * 180.0 / pi;
                int sr = (int)lround(720.0 - 4.0 * (lon + ha_deg) - eqtime + (double)off_min);
                int ss = (int)lround(720.0 - 4.0 * (lon - ha_deg) - eqtime + (double)off_min);
                sr = ((sr % 1440) + 1440) % 1440;
                ss = ((ss % 1440) + 1440) % 1440;
                if (ss > sr + 60 && ss < 1440) {
                    sr_min = sr;
                    ss_min = ss;
                }
            }
        }
    }
    int now_min = hr * 60 + mn;
    bool is_day = (now_min >= sr_min && now_min < ss_min);
    int day_dur = (ss_min > sr_min) ? (ss_min - sr_min) : 720;
    int night_dur = 1440 - day_dur;
    if (night_dur <= 0) night_dur = 720;
    float frac = is_day
        ? (float)(now_min - sr_min) / (float)day_dur
        : (float)((now_min >= ss_min) ? (now_min - ss_min) : (now_min + 1440 - ss_min)) / (float)night_dur;
    if (frac < 0.04f) frac = 0.04f;
    if (frac > 0.96f) frac = 0.96f;

    float theta = 3.1415926f * frac;
    int ix = cx - (int)lroundf((float)rx * cosf(theta));
    int iy = arc_y - (int)lroundf((float)ry * sinf(theta));

    /* Clear small halo behind celestial icon */
    s_target->fill(Rect{(int16_t)(ix - 12), (int16_t)(iy - 12), 24, 24}, Paint::solid(Color::White));
    if (is_day) {
        /* Vector Sun: circle + 8 rays */
        for (int a = 0; a < 16; ++a) {
            float ang = (float)a * 6.2831853f / 16.0f;
            int px = ix + (int)lroundf(6.0f * cosf(ang));
            int py = iy + (int)lroundf(6.0f * sinf(ang));
            s_target->fill(Rect{(int16_t)px, (int16_t)py, 2, 2}, ink);
        }
        s_target->fill(Rect{(int16_t)(ix - 3), (int16_t)(iy - 3), 7, 7}, ink);
        for (int r = 0; r < 8; ++r) {
            float ang = (float)r * 6.2831853f / 8.0f;
            int x1 = ix + (int)lroundf(8.5f * cosf(ang));
            int y1 = iy + (int)lroundf(8.5f * sinf(ang));
            int x2 = ix + (int)lroundf(11.0f * cosf(ang));
            int y2 = iy + (int)lroundf(11.0f * sinf(ang));
            s_target->line(freeink::ui::Point{(int16_t)x1, (int16_t)y1},
                           freeink::ui::Point{(int16_t)x2, (int16_t)y2}, 2, ink);
        }
    } else {
        /* Vector Crescent Moon + two stars */
        for (int dy = -6; dy <= 6; ++dy) {
            for (int dx = -6; dx <= 6; ++dx) {
                int d1 = dx * dx + dy * dy;
                int d2 = (dx - 3) * (dx - 3) + (dy + 2) * (dy + 2);
                if (d1 <= 36 && d2 >= 25) {
                    s_target->fill(Rect{(int16_t)(ix + dx), (int16_t)(iy + dy), 1, 1}, ink);
                }
            }
        }
        s_target->fill(Rect{(int16_t)(cx - 72), (int16_t)(arc_y - 22), 2, 2}, ink);
        s_target->fill(Rect{(int16_t)(cx + 68), (int16_t)(arc_y - 26), 2, 2}, ink);
    }

    char sr_str[8], ss_str[8];
    snprintf(sr_str, sizeof(sr_str), "%02d:%02d", sr_min / 60, sr_min % 60);
    snprintf(ss_str, sizeof(ss_str), "%02d:%02d", ss_min / 60, ss_min % 60);
    draw_text(cx - rx - 20, arc_y - 20, FONT_M16, is_day ? sr_str : ss_str, Color::Black);
    draw_text(cx + rx - 26, arc_y - 20, FONT_M16, is_day ? ss_str : sr_str, Color::Black);

    /* Compact Icon-first Weather or Unread External Message Notification Strip */
    int unread = taurus_chat_unread_count();
    if (unread > 0) {
        char nbuf[48];
        snprintf(nbuf, sizeof(nbuf), "新訊息 %d 則  點此查看", unread);
        Rect pill{(int16_t)(cx - 118), (int16_t)(arc_y + 10), 236, 30};
        s_target->fill(pill, ink, 8);
        draw_text_centered(cx, pill.y + (pill.height - line_height(FONT_M16)) / 2, FONT_M16, nbuf, Color::White);
        frame.hit(pill, ACTION_CHAT);
    } else {
        char wbuf[72] = {};
        bool has_wx = weather_get_summary(wbuf, sizeof(wbuf));
        int wy = arc_y + 10;
        if (has_wx) {
            /* Parse "<city> · <cond> <temp>°C · 降雨 <pop>%" into icon-first single baseline */
            char tpart[16] = {}, ppart[12] = {};
            const char *deg = strstr(wbuf, "°C");
            if (deg) {
                const char *sp = deg;
                while (sp > wbuf && (isdigit((unsigned char)sp[-1]) || sp[-1] == '-' || sp[-1] == '.')) sp--;
                size_t tl = (size_t)(deg + strlen("°C") - sp);
                if (tl < sizeof(tpart)) { memcpy(tpart, sp, tl); tpart[tl] = '\0'; }
            }
            const char *pop_s = strstr(wbuf, "降雨 ");
            if (pop_s) {
                pop_s += strlen("降雨 ");
                size_t pl = 0;
                while (pop_s[pl] && pop_s[pl] != ' ' && pl + 1 < sizeof(ppart)) { ppart[pl] = pop_s[pl]; pl++; }
                ppart[pl] = '\0';
            }
            if (tpart[0]) {
                int iw = 32;
                int tw = text_width(FONT_M20, tpart);
                int rw = ppart[0] ? (22 + text_width(FONT_M20, ppart)) : 0;
                int gap = rw ? 22 : 0;
                int wx_x = cx - (iw + 8 + tw + gap + rw) / 2;
                draw_weather_icon(wx_x + 14, wy + 12, 14, wbuf, Color::Black);
                draw_text(wx_x + iw + 8, wy, FONT_M20, tpart, Color::Black);
                if (rw) {
                    int rx_x = wx_x + iw + 8 + tw + gap;
                    draw_icon_hum(rx_x + 3, wy + 2, Color::Black);
                    draw_text(rx_x + 22, wy, FONT_M20, ppart, Color::Black);
                }
            } else {
                int tw = text_width(FONT_M16, wbuf);
                int wx_x = std::max(8, cx - (32 + tw) / 2);
                draw_weather_icon(wx_x + 12, wy + 10, 12, wbuf, Color::Black);
                draw_text(wx_x + 32, wy + 2, FONT_M16, wbuf, Color::Black);
            }
        } else {
            draw_weather_icon(cx, wy + 12, 14, nullptr, Color::Black);
        }
        /* Group device-detected indoor temperature & humidity with clear spacing above dock */
        const auto &snap = f.clock_snap;
        if (snap.temp_x10 != INT16_MIN || snap.rh_x10 != INT16_MIN) {
            char tstr[20] = {}, hstr[16] = {};
            if (snap.temp_x10 != INT16_MIN) {
                int t_abs = snap.temp_x10 < 0 ? -snap.temp_x10 : snap.temp_x10;
                const char *sign = snap.temp_x10 < 0 ? "-" : "";
                snprintf(tstr, sizeof(tstr), "%s%d.%d°C", sign, t_abs / 10, t_abs % 10);
            }
            if (snap.rh_x10 != INT16_MIN) {
                snprintf(hstr, sizeof(hstr), "%d%%", (int)(snap.rh_x10 / 10));
            }
            int tw = tstr[0] ? (18 + text_width(FONT_M20, tstr)) : 0;
            int hw = hstr[0] ? (18 + text_width(FONT_M20, hstr)) : 0;
            int gap = (tw && hw) ? 24 : 0;
            int ex = cx - (tw + gap + hw) / 2;
            int ey = arc_y + 44;
            if (tw) {
                draw_icon_temp(ex, ey + 2, Color::Black);
                draw_text(ex + 18, ey, FONT_M20, tstr, Color::Black);
                ex += tw + gap;
            }
            if (hw) {
                draw_icon_hum(ex, ey + 2, Color::Black);
                draw_text(ex + 18, ey, FONT_M20, hstr, Color::Black);
            }
        }
    }
}
#endif

static void face_screen(Screen &screen, const Face &f)
{
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (f.ds_sleeping_banner) {
        draw_sticky_clock_header(f.clock_snap, true);
        struct tm ltm{};
        int cy = 0, cm = (int)f.clock_snap.month, cd = (int)f.clock_snap.mday, cwd = (int)f.clock_snap.wday;
        if (muse_clock_local(&ltm)) {
            cy = ltm.tm_year + 1900;
            cm = ltm.tm_mon + 1;
            cd = ltm.tm_mday;
            cwd = ltm.tm_wday;
        }
        calendar_draw_sleep_body(cy, cm, cd, cwd, f.clock_snap.batt_pct, f.clock_snap.temp_x10, f.clock_snap.rh_x10);
        return;
    }
#endif
    auto &frame = screen.frame();
    const int cx = g_w / 2, cy = g_h / 2;
    const int muse_px = f.answering ? s_read.px : s_canvas_px;
    const int muse_y = cy + (f.answering ? s_read.y : s_big_y);

    /* Progress as muse_ui.c shows it on a rectangle (no_ring): a 6 px bar
     * along the bottom edge, and a sliding segment while thinking. */
    int bar = f.ring * g_w / 1000;
    int bar_x = f.mode == MUSE_MODE_THINKING ? f.bar_x : 0;
    if (bar > 0) s_target->fill(Rect{(int16_t)bar_x, (int16_t)(g_h - 6), (int16_t)bar, 6}, Paint::solid(Color::Black));
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (f.answering) {
        /* Collapse top giant clock & mascot while displaying reply: compact 36px top bar + expanded reading area */
        s_target->fill(Rect{0, 0, (int16_t)g_w, 36}, Paint::solid(Color::White));
        if (f.clock_snap.valid) {
            int disp_h = f.clock_snap.hour;
            if (!f.clock_snap.is_24h) { disp_h %= 12; if (disp_h == 0) disp_h = 12; }
            char tmini[16];
            snprintf(tmini, sizeof(tmini), "%02d:%02d", disp_h, (int)f.clock_snap.min);
            draw_text(16, 8, FONT_M16, tmini, Color::Black);
        }
        draw_status_line(f, 10);
        s_target->fill(Rect{20, 35, (int16_t)(g_w - 40), 1}, Paint::solid(Color::Black));
    } else {
        const bool land = (g_w > g_h);
        const int face_cx = land ? (g_w * 3 / 4) : cx;
        const int face_y = land ? 206 : muse_y;
        draw_art(face_cx, face_y);
        frame.hit(Rect{(int16_t)(face_cx - muse_px / 2), (int16_t)(face_y - muse_px / 2), (int16_t)muse_px, (int16_t)muse_px},
                  ACTION_MUSE);
        draw_sticky_clock_header(f.clock_snap, f.ds_sleeping_banner);
        draw_status_line(f, land ? 12 : (14 + s_dy), land ? face_cx : -1);
        if (f.mode != MUSE_MODE_IDLE && f.state && strcmp(f.state, "GOODBYE") != 0) {
            draw_text_centered(face_cx, land ? 42 : (50 + s_dy), FONT_M16, f.state, Color::Black, 2);
        }
        if (f.name[0]) draw_text_centered(face_cx, land ? 58 : (68 + s_dy), FONT_M16, f.name, Color::Black);
    }
#else
    draw_art(cx, muse_y);
    frame.hit(Rect{(int16_t)(cx - muse_px / 2), (int16_t)(muse_y - muse_px / 2), (int16_t)muse_px, (int16_t)muse_px},
              ACTION_MUSE);
    draw_status_line(f, 20 + s_dy);
    if (!f.answering) {
        draw_text_centered(cx, 40 + s_dy, FONT_M16, f.state, Color::Black, 2);
        if (f.name[0]) draw_text_centered(cx, 62 + s_dy, FONT_M16, f.name, Color::Black);
    }
#endif

    /* Bottom up, as the LVGL layout: two caption lines, the meter, then Muse. */
    const int cap_h = 2 * line_height(FONT_UNSCII16) + CAPTION_LINE_SPACE;
    const int cap_top = 179 - cap_h;
    if (f.answering) {
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        const int rw = g_w - 32;
        const int rtop = 44;
        const int footer_y = g_h - 62;
        const int rh = footer_y - rtop - 6;
        const int rlh = line_height(FONT_M20) + 6;
        const int rlines = (rh > rlh) ? (rh / rlh) : 10;
        draw_wrapped(16, rtop, rw, FONT_M20, f.caption, rlines, 6, false);
        /* Footer hint bar: Page indicator + [點此看全文 >] */
        s_target->fill(Rect{20, (int16_t)footer_y, (int16_t)(g_w - 40), 1}, Paint::solid(Color::Black));
        const char *pg_lbl = (f.mode == MUSE_MODE_THINKING) ? "Muse 思考中..." : "Muse 回覆  第 1 頁";
        draw_text(20, footer_y + 8, FONT_M16, pg_lbl, Color::Black);
        draw_text(g_w - 134, footer_y + 8, FONT_M16, "點此看全文 >", Color::Black);
        frame.hit(Rect{12, (int16_t)rtop, (int16_t)(g_w - 24), (int16_t)(g_h - rtop - 24)}, ACTION_CHAT);
#else
        draw_wrapped(cx - s_read.w / 2, cy + s_read.top, s_read.w, FONT_UNSCII16, f.caption, s_read.lines,
                     CAPTION_LINE_SPACE, false);
#endif
    } else {
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        const bool land = (g_w > g_h);
        const int face_cx = land ? (g_w * 3 / 4) : cx;
        const int cap_y = land ? 330 : (cy + cap_top);
        const bool bubble_open = (s_muse_bubble[0] && esp_timer_get_time() < s_muse_bubble_until_us);
        const int bubble_y = land ? 186 : 498;
#else
        const int face_cx = cx;
        const int cap_y = cy + cap_top;
#endif
        draw_wrapped(face_cx - CAPTION_W / 2, cap_y, CAPTION_W, FONT_M16, f.caption, 2, CAPTION_LINE_SPACE,
                     true);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        if (f.caption[0]) {
            frame.hit(Rect{(int16_t)(face_cx - CAPTION_W / 2), (int16_t)(cap_y - 4), CAPTION_W, (int16_t)(cap_h + 8)},
                      ACTION_CHAT);
        }
        if (bubble_open) {
            quick_prompts_load();
            /* Maximize Muse overlay by covering the bottom sun/moon arc, weather, and indoor temp/humidity */
            const int hgap = land ? 12 : 16;
            const int vgap = 10;
            const int pw = land ? 176 : 208;
            const int ph = 52;
            const int cw = 2 * pw + hgap;
            const int bh = land ? 44 : 46;
            const int ch = 36;
            const int px0 = face_cx - cw / 2;
            const int py0 = bubble_y + bh + (land ? 10 : 12);
            const int cy0 = py0 + 2 * (ph + vgap);

            /* Clean white backing so lower home widgets never bleed through */
            const int bg_pad = 10;
            const int bg_x = px0 - bg_pad;
            const int bg_y = bubble_y - bg_pad;
            const int bg_w = cw + 2 * bg_pad;
            const int bg_h = (cy0 + ch + 4) - bg_y;
            s_target->fill(Rect{(int16_t)bg_x, (int16_t)bg_y, (int16_t)bg_w, (int16_t)bg_h},
                           Paint::solid(Color::White));

            /* Reply bubble with crisp centered HD text */
            Rect bb{(int16_t)px0, (int16_t)bubble_y, (int16_t)cw, (int16_t)bh};
            s_target->fill(bb, Paint::solid(Color::White), 12);
            s_target->stroke(bb, Paint::solid(Color::Black), 1, 12);
            FontId bfont = (text_width(FONT_M20, s_muse_bubble) <= cw - 24) ? FONT_M20 : FONT_M16;
            int by_text = bubble_y + (bh - line_height(bfont)) / 2;
            draw_text_centered(face_cx, by_text, bfont, s_muse_bubble, Color::Black);

            /* Large 2x2 customizable voice quick-prompt buttons (NVS-backed for Muse updates) */
            const freeink::ui::ActionId pacts[4] = { ACTION_QP_0, ACTION_QP_1, ACTION_QP_2, ACTION_QP_3 };
            for (int pi = 0; pi < kQuickPromptCount; ++pi) {
                int col = pi % 2;
                int row = pi / 2;
                Rect pr{(int16_t)(px0 + col * (pw + hgap)), (int16_t)(py0 + row * (ph + vgap)),
                        (int16_t)pw, (int16_t)ph};
                s_target->fill(pr, Paint::solid(Color::White), 12);
                s_target->stroke(pr, Paint::solid(Color::Black), 2, 12);
                const char *lbl = s_quick_prompts[pi].label;
                FontId pfont = (text_width(FONT_M28, lbl) <= pw - 20) ? FONT_M28 : FONT_M20;
                int py_text = pr.y + (ph - line_height(pfont)) / 2;
                draw_text_centered(pr.x + pw / 2, py_text, pfont, lbl, Color::Black);
                frame.hit(pr, pacts[pi]);
            }

            /* 5th full-width button: tell Muse by voice to customize/replace the 4 quick buttons */
            Rect cr{(int16_t)px0, (int16_t)cy0, (int16_t)cw, (int16_t)ch};
            s_target->fill(cr, Paint::solid(Color::White), 10);
            s_target->stroke(cr, Paint::solid(Color::Black), 1, 10);
            int cy_text = cy0 + (ch - line_height(FONT_M20)) / 2;
            draw_text_centered(face_cx, cy_text, FONT_M20, "自訂快捷選項", Color::Black);
            frame.hit(cr, ACTION_QP_CUSTOM);
        } else {
            draw_sticky_sun_moon_arc(screen, f);
        }
#endif
    }
    if (f.mode == MUSE_MODE_LISTENING) {
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        const bool land = (g_w > g_h);
        const int meter_cx = land ? (g_w * 3 / 4) : cx;
        int meter_y = land ? 314 : (cy + cap_top - 6 - METER_SEG_PX / 2);
#else
        const int meter_cx = cx;
        int meter_y = cy + cap_top - 6 - METER_SEG_PX / 2;
#endif
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        if (s_pending_qp_label[0]) {
            char mbuf[48];
            snprintf(mbuf, sizeof(mbuf), "引導：%s", s_pending_qp_label);
            int mw = text_width(FONT_M16, mbuf) + 24;
            Rect mr{(int16_t)(meter_cx - mw / 2), (int16_t)(meter_y - 44), (int16_t)mw, 28};
            s_target->fill(mr, Paint::solid(Color::Black), 10);
            draw_text_centered(meter_cx, mr.y + (mr.height - line_height(FONT_M16)) / 2, FONT_M16, mbuf, Color::White);
        }
#endif
        int span = METER_SEGS * (METER_SEG_PX + METER_GAP_PX) - METER_GAP_PX;
        for (int i = 0; i < METER_SEGS; i++) {
            int rank = abs(2 * i - (METER_SEGS - 1)) / 2;
            bool on = rank < (f.lit + 1) / 2;
            int x = meter_cx - span / 2 + i * (METER_SEG_PX + METER_GAP_PX);
            Rect seg{(int16_t)x, (int16_t)(meter_y - METER_SEG_PX / 2), METER_SEG_PX, METER_SEG_PX};
            if (on) s_target->fill(seg, Paint::solid(Color::Black));
            else s_target->stroke(seg, Paint::solid(Color::Black), 1);
        }
    }

    /* The mic, bottom centre 50 px up; the touch task acts on presses there. */
    /* It stays while a reply is up, as in muse_ui.c, unless the reply's page
     * would cover it. */
    const int mic_top = g_h - 24 - MIC_PX;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    const bool covered = f.answering;
#else
    const bool covered = f.answering && cy + s_read.top + s_read.h > mic_top;
#endif
    if (f.mic && !covered) {
        int top = mic_top;
        draw_mic(cx, top, MIC_PX);
        s_mic_visible = true;
    } else {
        s_mic_visible = false;
    }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (!covered) {
        const int btn_sz = 58;
        const int btn_y = mic_top + (MIC_PX - btn_sz) / 2;
        /* Left icon button: Toolbox (Games / Stocks / CrossPlay E-Book Hub) */
        /* Frameless minimalist bottom dock with hairline dividers */
        s_target->fill(Rect{28, (int16_t)(btn_y - 12), (int16_t)(g_w - 56), 1}, Paint::solid(Color::Black));
        s_target->fill(Rect{(int16_t)(cx - 72), (int16_t)(btn_y + 4), 1, (int16_t)(btn_sz - 8)}, Paint::solid(Color::Black));
        s_target->fill(Rect{(int16_t)(cx + 72), (int16_t)(btn_y + 4), 1, (int16_t)(btn_sz - 8)}, Paint::solid(Color::Black));
        if (f.mode == MUSE_MODE_LISTENING) {
            /* Intuitive cancel / send recording dock buttons to prevent accidental sends */
            const int rw = 104;
            Rect cancel_btn{(int16_t)(cx - 72 - 12 - rw), (int16_t)btn_y, (int16_t)rw, (int16_t)btn_sz};
            s_target->stroke(cancel_btn, Paint::solid(Color::Black), 2, 8);
            draw_text_centered(cancel_btn.x + rw / 2, cancel_btn.y + (btn_sz - line_height(FONT_M20)) / 2, FONT_M20, "取消", Color::Black);
            frame.hit(Rect{(int16_t)(cancel_btn.x - 6), (int16_t)(cancel_btn.y - 6),
                           (int16_t)(rw + 12), (int16_t)(btn_sz + 12)}, ACTION_CANCEL_REC);

            Rect send_btn{(int16_t)(cx + 72 + 12), (int16_t)btn_y, (int16_t)rw, (int16_t)btn_sz};
            s_target->fill(send_btn, Paint::solid(Color::Black));
            draw_text_centered(send_btn.x + rw / 2, send_btn.y + (btn_sz - line_height(FONT_M20)) / 2, FONT_M20, "送出", Color::White);
            frame.hit(Rect{(int16_t)(send_btn.x - 6), (int16_t)(send_btn.y - 6),
                           (int16_t)(rw + 12), (int16_t)(btn_sz + 12)}, ACTION_SEND_REC);
        } else {
        Rect tb_btn{(int16_t)(cx - 154), (int16_t)btn_y, btn_sz, btn_sz};
        {
            const int tx = tb_btn.x + btn_sz / 2;
            const int ty = tb_btn.y + btn_sz / 2;
            /* Top handle */
            s_target->stroke(Rect{(int16_t)(tx - 8), (int16_t)(ty - 17), 16, 8}, Paint::solid(Color::Black), 2, 2);
            /* Toolbox body */
            s_target->stroke(Rect{(int16_t)(tx - 18), (int16_t)(ty - 10), 36, 26}, Paint::solid(Color::Black), 3, 5);
            /* Lid divider line + center clasp */
            s_target->fill(Rect{(int16_t)(tx - 17), (int16_t)(ty - 1), 34, 2}, Paint::solid(Color::Black));
            s_target->fill(Rect{(int16_t)(tx - 4),  (int16_t)(ty - 4), 8,  8}, Paint::solid(Color::Black));
        }
        frame.hit(Rect{(int16_t)(tb_btn.x - 6), (int16_t)(tb_btn.y - 6), (int16_t)(btn_sz + 12), (int16_t)(btn_sz + 12)}, ACTION_TOOLBOX);

        /* Right icon button: Chat Bubble with text lines (Type/Handwriting Chat) */
        Rect kb_btn{(int16_t)(cx + 96), (int16_t)btn_y, btn_sz, btn_sz};
        {
            const int kx = kb_btn.x + btn_sz / 2;
            const int ky = kb_btn.y + btn_sz / 2;
            /* Speech bubble outline */
            s_target->stroke(Rect{(int16_t)(kx - 18), (int16_t)(ky - 15), 36, 26}, Paint::solid(Color::Black), 3, 7);
            /* Bubble tail */
            s_target->fill(Rect{(int16_t)(kx - 10), (int16_t)(ky + 10), 5, 5}, Paint::solid(Color::Black));
            s_target->fill(Rect{(int16_t)(kx - 12), (int16_t)(ky + 14), 5, 3}, Paint::solid(Color::Black));
            /* Crisp text lines inside bubble */
            s_target->fill(Rect{(int16_t)(kx - 11), (int16_t)(ky - 7), 22, 3}, Paint::solid(Color::Black));
            s_target->fill(Rect{(int16_t)(kx - 11), (int16_t)(ky - 1), 16, 3}, Paint::solid(Color::Black));
        }
        frame.hit(Rect{(int16_t)(kb_btn.x - 6), (int16_t)(kb_btn.y - 6), (int16_t)(btn_sz + 12), (int16_t)(btn_sz + 12)}, ACTION_CHAT);
        }
    }
#endif
}


static void draw_pairing(const Face &f)
{
    if (!f.pair_code[0]) return;
    Rect card{(int16_t)(g_w / 2 - 150), (int16_t)(g_h / 2 - 75), 300, 150};
    s_target->fill(card, Paint::solid(Color::White), 24);
    s_target->stroke(card, Paint::solid(Color::Black), 2, 24);
    int y = card.y + 18;
    draw_text_centered(g_w / 2, y, FONT_M20, f.pair_title);
    y += line_height(FONT_M20) + 10;
    draw_text_centered(g_w / 2, y, FONT_M28, f.pair_code, Color::Black, 6);
    y += line_height(FONT_M28) + 10;
    draw_wrapped(card.x + 16, y, card.width - 32, FONT_M14, f.pair_hint, 2, 0, true);
}

/* ─── Images (display.draw_url) ─────────────────────────────────────────── */

static SemaphoreHandle_t s_image_mutex;
static uint16_t *s_image_buf;       /* RGB565, the screen's size */
/* Dithered to four grays, once complete, as two 1-bit masks in screen
 * coordinates: ink in the LSB and the MSB plane of FreeInk's absolute
 * grayscale (black 00, dark 10, light 01, white 11, as LSB MSB). */
static uint8_t *s_image_bits;       /* the LSB mask, then the MSB mask */
static std::atomic<bool> s_image_new{};

static void image_hide(void)
{
    xSemaphoreTake(s_image_mutex, portMAX_DELAY);
    if (s_image_buf) {
        heap_caps_free(s_image_buf);
        s_image_buf = nullptr;
    }
    if (s_image_bits) {
        heap_caps_free(s_image_bits);
        s_image_bits = nullptr;
    }
    bool shown = s_image_shown;
    s_image_shown = false;
    s_image_new = false;
    xSemaphoreGive(s_image_mutex);
    if (shown) {
        navigation_changed();
        s_need_clean = true;
        request_draw();
    }
}

/* Floyd-Steinberg to four grays, as muse_ui.c's dither_gray4_565: each pixel
 * black, 85, 170 or white, the panel's four tones. */
static void dither_image(void)
{
    int stride = (g_w + 7) / 8;
    size_t plane = (size_t)stride * g_h;
    uint8_t *bits = (uint8_t *)heap_caps_calloc(2 * plane, 1, MALLOC_CAP_SPIRAM);
    int16_t *err = (int16_t *)calloc(2 * (size_t)(g_w + 2), sizeof(int16_t));
    if (!bits || !err) {
        heap_caps_free(bits);
        free(err);
        return;
    }
    int16_t *cur = err, *next = err + g_w + 2;
    for (int y = 0; y < g_h; y++) {
        memset(next, 0, (size_t)(g_w + 2) * sizeof(*next));
        for (int x = 0; x < g_w; x++) {
            uint16_t p = s_image_buf[(size_t)y * g_w + x];
            int r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
            int v = ((77 * (r * 255 / 31) + 150 * (g * 255 / 63) + 29 * (b * 255 / 31)) >> 8) + cur[x + 1];
            int level = (v * 3 + 127) / 255;
            level = level < 0 ? 0 : level > 3 ? 3 : level;
            int e = v - level * 85;
            uint8_t bit = 0x80 >> (x & 7);
            size_t at = (size_t)y * stride + (x >> 3);
            if (level == 0 || level == 2) bits[at] |= bit;           /* LSB 0: black, light */
            if (level == 0 || level == 1) bits[plane + at] |= bit;   /* MSB 0: black, dark */
            cur[x + 2] += (int16_t)(e * 7 / 16);
            next[x] += (int16_t)(e * 3 / 16);
            next[x + 1] += (int16_t)(e * 5 / 16);
            next[x + 2] += (int16_t)(e / 16);
        }
        int16_t *t = cur;
        cur = next;
        next = t;
    }
    free(err);
    heap_caps_free(s_image_bits);
    s_image_bits = bits;
}

/* An image in four grays: each plane drawn through the target (which turns
 * it to the panel's orientation) and shown with one absolute grayscale
 * refresh. A panel without one gets the darker half as black. */
static bool present_image(void)
{
    /* The command/fetch tasks can hide or replace either plane. Keep their
     * lifetime locked through presentation, not just while loading a pointer. */
    xSemaphoreTake(s_image_mutex, portMAX_DELAY);
    if (!s_image_shown || !s_image_bits) {
        xSemaphoreGive(s_image_mutex);
        return false;
    }
    if (s_board_rendering && s_board_rendering->invalidate) s_board_rendering->invalidate();
    uint8_t *fb = s_display.getFrameBuffer();
    size_t fb_len = (size_t)s_display.getDisplayWidthBytes() * s_display.getDisplayHeight();
    static uint8_t *planes;
    if (!planes) planes = (uint8_t *)heap_caps_malloc(2 * fb_len, MALLOC_CAP_SPIRAM);
    size_t plane = (size_t)((g_w + 7) / 8) * g_h;
    for (int i = 0; i < 2; i++) {
        memset(fb, 0xFF, fb_len);
        BitmapRef ref;
        ref.data = s_image_bits + i * plane;
        ref.width = (uint16_t)g_w;
        ref.height = (uint16_t)g_h;
        ref.format = BitmapFormat::BW1;
        ref.progmem = false;
        s_target->bitmap(Rect{0, 0, (int16_t)g_w, (int16_t)g_h}, ref, BitmapMode::Center);
        draw_pairing(s_face);
        if (planes) memcpy(planes + i * fb_len, fb, fb_len);
    }
    /* The framebuffer keeps the MSB plane: the black-and-dark half, for a
     * panel without four tones. */
    if (planes && s_display.displayGrayscaleBase(freeink::GrayscaleMode::Absolute)) {
        s_display.copyGrayscaleBuffers(planes, planes + fb_len);
        s_display.displayGrayBuffer();
    } else {
        s_display.displayBuffer(EInkDisplay::FULL_REFRESH);
    }
    s_need_clean = true;   /* back to black and white with a full refresh */
    s_fast_count = 0;
    xSemaphoreGive(s_image_mutex);
    return true;
}

/* ─── The loop ──────────────────────────────────────────────────────────── */

static bool s_settings;             /* the Settings page is showing */
static bool s_render_image;         /* the image hit region in the current frame */

void navigation_changed(void)
{
    s_navigation_epoch.fetch_add(1);
}

void request_draw(void)
{
    s_draw_now = true;
    if (s_task) xTaskNotifyGive(s_task);
}

void request_clean_refresh(void)
{
    s_need_clean = true;
    s_draw_now = true;
    if (s_task) xTaskNotifyGive(s_task);
}

void request_face(void)
{
    s_want_face = true;
    request_draw();
}

static void root_screen(Screen &screen, void *)
{
    s_render_image = s_image_shown;
    if (s_render_image) {
        s_mic_visible = false;
        /* Drawn by present_image(); a tap anywhere puts it away. */
        screen.frame().hit(Rect{0, 0, (int16_t)g_w, (int16_t)g_h}, ACTION_IMAGE);
        return;
    }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (toolbox_is_open()) {
        s_mic_visible = false;
        toolbox_screen(screen);
    } else if (games_is_open()) {
        s_mic_visible = false;
        games_screen(screen);
    } else if (stocks_is_open()) {
        s_mic_visible = false;
        stocks_screen(screen);
    } else if (ha_is_open()) {
        s_mic_visible = false;
        ha_screen(screen);
    } else if (tuner_is_open()) {
        s_mic_visible = false;
        tuner_screen(screen);
    } else if (weather_is_open()) {
        s_mic_visible = false;
        weather_screen(screen);
    } else if (notes_is_open()) {
        s_mic_visible = false;
        notes_screen(screen);
    } else if (pomodoro_is_open()) {
        s_mic_visible = false;
        pomodoro_screen(screen);
    } else if (calendar_is_open()) {
        s_mic_visible = false;
        calendar_screen(screen);
    } else if (taurus_chat_is_open()) {
        s_mic_visible = false;
        taurus_chat_screen(screen, s_face.state, s_face.caption, s_face.mode == MUSE_MODE_THINKING);
    } else
#endif
    if (s_settings) {
        s_mic_visible = false;
        settings_screen(screen);
    } else {
        face_screen(screen, s_face);
    }
    draw_pairing(s_face);
}

static void on_muse(const ActionEvent &, void *)
{
    muse_state_make_happy();
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    s_muse_bubble_idx = (s_muse_bubble_idx + 1) % 4;
    int unread = taurus_chat_unread_count();
    if (unread > 0) {
        snprintf(s_muse_bubble, sizeof(s_muse_bubble), "有 %d 則新訊息，點下方查看！", unread);
    } else if (s_muse_bubble_idx == 0) {
        int hr = s_face.clock_snap.valid ? (int)s_face.clock_snap.hour : 12;
        if (hr >= 5 && hr < 11) snprintf(s_muse_bubble, sizeof(s_muse_bubble), "早安！今天也一起加油吧");
        else if (hr >= 11 && hr < 18) snprintf(s_muse_bubble, sizeof(s_muse_bubble), "午安，需要我幫什麼忙嗎？");
        else if (hr >= 18 && hr < 23) snprintf(s_muse_bubble, sizeof(s_muse_bubble), "晚上好，今天過得如何？");
        else snprintf(s_muse_bubble, sizeof(s_muse_bubble), "夜深了，早點休息喔");
    } else if (s_muse_bubble_idx == 1 && s_face.clock_snap.temp_x10 != INT16_MIN) {
        int t = s_face.clock_snap.temp_x10;
        snprintf(s_muse_bubble, sizeof(s_muse_bubble), "室內 %d.%d°C  濕度 %d%%",
                 t / 10, abs(t % 10), (int)(s_face.clock_snap.rh_x10 / 10));
    } else if (s_muse_bubble_idx == 2 && s_face.clock_snap.batt_pct >= 0) {
        snprintf(s_muse_bubble, sizeof(s_muse_bubble), "目前電量 %d%%，運作正常", (int)s_face.clock_snap.batt_pct);
    } else {
        snprintf(s_muse_bubble, sizeof(s_muse_bubble), "選一個引導詞，直接開始錄音");
    }
    s_muse_bubble_until_us = esp_timer_get_time() + 15000000LL;
    s_draw_now = true;
    request_draw();
#endif
}

static void on_image(const ActionEvent &, void *)
{
    image_hide();
}

static void present(void)
{
    if (s_board_rendering && s_board_rendering->present) {
        bool clean = s_need_clean.exchange(false);
        const bool in_ink_active = taurus_chat_in_handwriting() || notes_in_handwriting();
        if (!clean && !in_ink_active && ++s_fast_count >= CLEAN_EVERY) {
            clean = true;
        }
        if (clean) s_fast_count = 0;
        return s_board_rendering->present(clean);
    }
    bool clean = s_need_clean.exchange(false) || ++s_fast_count >= CLEAN_EVERY;
    int64_t t = esp_timer_get_time();
    s_display.displayBuffer(clean ? EInkDisplay::FULL_REFRESH : EInkDisplay::FAST_REFRESH);
    ESP_LOGI(TAG, "redraw: %s refresh %d ms (img=%d dark=%d)",
             clean ? "full" : "fast", (int)((esp_timer_get_time() - t) / 1000),
             (int)s_image_shown.load(), (int)s_dark.load());
    if (clean) s_fast_count = 0;
}

static bool s_pull_menu = false;
static bool s_pull_sleep_sub = false;
static int s_sleep_override = -1;  /* -1=Settings default, 0=Clock, 1=Calendar, 2=PhotoFrame, 3=Photo */

static bool load_saved_landscape(void)
{
    uint8_t v = 0;
    nvs_handle_t nh = 0;
    if (nvs_open("sticky_ui", NVS_READONLY, &nh) == ESP_OK) {
        nvs_get_u8(nh, "land", &v);
        nvs_close(nh);
    }
    return v != 0;
}

static void save_landscape(bool land)
{
    nvs_handle_t nh = 0;
    if (nvs_open("sticky_ui", NVS_READWRITE, &nh) == ESP_OK) {
        nvs_set_u8(nh, "land", land ? 1 : 0);
        nvs_commit(nh);
        nvs_close(nh);
    }
}

static void apply_orientation(bool landscape, bool persist)
{
    s_landscape = landscape;
    if (persist) save_landscape(landscape);
    if (s_target) {
        s_target->setOrientation(landscape ? freeink::ui::Orientation::Portrait
                                           : freeink::ui::Orientation::LandscapeCounterClockwise);
        g_w = s_target->logicalWidth();
        g_h = s_target->logicalHeight();
        if (g_app) g_app->setDevice(s_target->deviceContext());
    }
    layout();
    s_need_clean = true;
}

/* CrossPlay-style compact 5-column icon pull-down bar */
static Rect pull_menu_rect(bool sleep_sub)
{
    if (g_w > g_h) {
        const int pw = std::min(g_w - 48, 680);
        const int px = (g_w - pw) / 2;
        const int ph = sleep_sub ? 172 : 154;
        return Rect{(int16_t)px, 12, (int16_t)pw, (int16_t)ph};
    }
    return Rect{16, 16, (int16_t)(g_w - 32), (int16_t)(sleep_sub ? 186 : 164)};
}

static Rect pull_menu_item_rect(const Rect &box, int idx, bool sleep_sub)
{
    if (!sleep_sub) {
        /* 5-column horizontal icon strip */
        const int pad_x = 12;
        const int inner_w = box.width - pad_x * 2;
        const int col_w = inner_w / 5;
        const int x0 = box.x + pad_x + idx * col_w;
        const int w = (idx == 4) ? (box.x + box.width - pad_x - x0) : col_w;
        return Rect{(int16_t)x0, (int16_t)(box.y + 46), (int16_t)w, (int16_t)(box.height - 66)};
    }
    /* Compact 2x2 sleep sub-menu grid */
    const int gap_x = 12;
    const int gap_y = 10;
    const int pad_x = 16;
    const int col_w = (box.width - pad_x * 2 - gap_x) / 2;
    const int row_h = (box.height - 70 - gap_y) / 2;
    const int col = idx % 2;
    const int row = idx / 2;
    return Rect{(int16_t)(box.x + pad_x + col * (col_w + gap_x)),
                (int16_t)(box.y + 48 + row * (row_h + gap_y)),
                (int16_t)col_w, (int16_t)row_h};
}

static void draw_pull_icon_refresh(int cx, int cy, Color ink)
{
    /* Square refresh loop with arrowheads */
    Paint p = Paint::solid(ink);
    s_target->fill(Rect{(int16_t)(cx - 12), (int16_t)(cy - 12), 20, 3}, p);
    s_target->fill(Rect{(int16_t)(cx + 9), (int16_t)(cy - 12), 3, 20}, p);
    s_target->fill(Rect{(int16_t)(cx - 8), (int16_t)(cy + 9), 20, 3}, p);
    s_target->fill(Rect{(int16_t)(cx - 12), (int16_t)(cy - 8), 3, 20}, p);
    /* Top-right arrow */
    s_target->line(freeink::ui::Point{(int16_t)(cx + 5), (int16_t)(cy - 15)},
                   freeink::ui::Point{(int16_t)(cx + 10), (int16_t)(cy - 11)}, 2, Paint::solid(ink));
    s_target->line(freeink::ui::Point{(int16_t)(cx + 5), (int16_t)(cy - 7)},
                   freeink::ui::Point{(int16_t)(cx + 10), (int16_t)(cy - 11)}, 2, Paint::solid(ink));
    /* Bottom-left arrow */
    s_target->line(freeink::ui::Point{(int16_t)(cx - 5), (int16_t)(cy + 7)},
                   freeink::ui::Point{(int16_t)(cx - 10), (int16_t)(cy + 11)}, 2, Paint::solid(ink));
    s_target->line(freeink::ui::Point{(int16_t)(cx - 5), (int16_t)(cy + 15)},
                   freeink::ui::Point{(int16_t)(cx - 10), (int16_t)(cy + 11)}, 2, Paint::solid(ink));
}

static void draw_pull_icon_rotate(int cx, int cy, Color ink)
{
    /* Screen frame + small overlapping corner + rotation arrow */
    s_target->stroke(Rect{(int16_t)(cx - 12), (int16_t)(cy - 6), 17, 19}, Paint::solid(ink), 2, 3);
    s_target->fill(Rect{(int16_t)(cx - 3), (int16_t)(cy - 12), 14, 10}, Paint::solid(ink == Color::Black ? Color::White : Color::Black));
    s_target->stroke(Rect{(int16_t)(cx - 1), (int16_t)(cy - 11), 13, 9}, Paint::solid(ink), 2, 2);
    s_target->line(freeink::ui::Point{(int16_t)(cx + 11), (int16_t)(cy + 1)},
                   freeink::ui::Point{(int16_t)(cx + 11), (int16_t)(cy + 7)}, 2, Paint::solid(ink));
    s_target->line(freeink::ui::Point{(int16_t)(cx + 8), (int16_t)(cy + 4)},
                   freeink::ui::Point{(int16_t)(cx + 11), (int16_t)(cy + 7)}, 2, Paint::solid(ink));
    s_target->line(freeink::ui::Point{(int16_t)(cx + 14), (int16_t)(cy + 4)},
                   freeink::ui::Point{(int16_t)(cx + 11), (int16_t)(cy + 7)}, 2, Paint::solid(ink));
}

static void draw_pull_icon_speaker(int cx, int cy, bool muted, Color ink)
{
    Paint p = Paint::solid(ink);
    s_target->fill(Rect{(int16_t)(cx - 13), (int16_t)(cy - 5), 6, 10}, p);
    s_target->line(freeink::ui::Point{(int16_t)(cx - 7), (int16_t)(cy - 5)},
                   freeink::ui::Point{(int16_t)(cx + 1), (int16_t)(cy - 12)}, 2, p);
    s_target->line(freeink::ui::Point{(int16_t)(cx - 7), (int16_t)(cy + 5)},
                   freeink::ui::Point{(int16_t)(cx + 1), (int16_t)(cy + 12)}, 2, p);
    s_target->fill(Rect{(int16_t)(cx - 1), (int16_t)(cy - 11), 3, 22}, p);
    s_target->fill(Rect{(int16_t)(cx - 7), (int16_t)(cy - 5), 7, 10}, p);
    if (!muted) {
        s_target->fill(Rect{(int16_t)(cx + 5), (int16_t)(cy - 5), 3, 10}, p);
        s_target->fill(Rect{(int16_t)(cx + 10), (int16_t)(cy - 9), 3, 18}, p);
    } else {
        s_target->line(freeink::ui::Point{(int16_t)(cx + 5), (int16_t)(cy - 5)},
                       freeink::ui::Point{(int16_t)(cx + 13), (int16_t)(cy + 5)}, 2, p);
        s_target->line(freeink::ui::Point{(int16_t)(cx + 13), (int16_t)(cy - 5)},
                       freeink::ui::Point{(int16_t)(cx + 5), (int16_t)(cy + 5)}, 2, p);
    }
}

static void draw_pull_icon_chat(int cx, int cy, bool unread, Color ink)
{
    Paint p = Paint::solid(ink);
    s_target->stroke(Rect{(int16_t)(cx - 13), (int16_t)(cy - 10), 26, 17}, p, 2, 5);
    s_target->fill(Rect{(int16_t)(cx - 7), (int16_t)(cy - 4), 14, 2}, p);
    s_target->fill(Rect{(int16_t)(cx - 7), (int16_t)(cy + 0), 9, 2}, p);
    s_target->line(freeink::ui::Point{(int16_t)(cx - 5), (int16_t)(cy + 6)},
                   freeink::ui::Point{(int16_t)(cx - 9), (int16_t)(cy + 12)}, 2, p);
    s_target->line(freeink::ui::Point{(int16_t)(cx + 1), (int16_t)(cy + 6)},
                   freeink::ui::Point{(int16_t)(cx - 9), (int16_t)(cy + 12)}, 2, p);
    if (unread) {
        s_target->fill(Rect{(int16_t)(cx + 8), (int16_t)(cy - 14), 8, 8}, p, 4);
    }
}

static void draw_pull_icon_sd(int x, int y, bool present, Color ink)
{
    Paint p = Paint::solid(ink);
    s_target->stroke(Rect{(int16_t)x, (int16_t)y, 13, 15}, p, 1, 2);
    s_target->fill(Rect{(int16_t)(x + 3), (int16_t)(y + 3), 2, 3}, p);
    s_target->fill(Rect{(int16_t)(x + 6), (int16_t)(y + 3), 2, 3}, p);
    s_target->fill(Rect{(int16_t)(x + 9), (int16_t)(y + 3), 2, 3}, p);
    if (!present) {
        s_target->line(freeink::ui::Point{(int16_t)(x - 1), (int16_t)(y + 14)},
                       freeink::ui::Point{(int16_t)(x + 14), (int16_t)(y + 1)}, 2, p);
    }
}

static void draw_pull_menu(void)
{
    const Rect box = pull_menu_rect(s_pull_sleep_sub);
    s_target->fill(box, Paint::solid(Color::White), 12);
    s_target->stroke(box, Paint::solid(Color::Black), 2, 12);

    /* Minimal icon-first status bar: Wi-Fi + IP | Battery | SD */
    char ip_s[24] = "0.0.0.0";
    sticky_get_ip_str(ip_s, sizeof(ip_s));
    sticky_storage_info_t st{};
    sticky_storage_get_info(&st);
    const int sy = box.y + 13;
    const WifiBadgeState wst = (s_face.wifi_state == MUSE_WIFI_CONNECTED)
        ? WifiBadgeState::Connected
        : ((s_face.wifi_state == MUSE_WIFI_CONNECTING) ? WifiBadgeState::Connecting : WifiBadgeState::Disconnected);
    draw_wifi_badge(box.x + 26, sy + 9, 9, wst, Color::Black);
    draw_text(box.x + 42, sy + 1, FONT_M14, ip_s);

    char bstr[12];
    const int bp = (int)s_face.clock_snap.batt_pct;
    if (bp >= 0 && bp <= 100) snprintf(bstr, sizeof(bstr), "%d%%", bp);
    else strlcpy(bstr, "--%", sizeof(bstr));
    const int bw = text_width(FONT_M14, bstr);
    const int bx = box.x + box.width - 78 - bw;
    draw_icon_batt(bx - 28, sy + 3, bp, Color::Black);
    draw_text(bx, sy + 1, FONT_M14, bstr);

    draw_pull_icon_sd(box.x + box.width - 54, sy + 1, st.sd_present, Color::Black);
    draw_text(box.x + box.width - 36, sy + 1, FONT_M14, st.sd_present ? "OK" : "無");

    s_target->fill(Rect{(int16_t)(box.x + 12), (int16_t)(box.y + 42), (int16_t)(box.width - 24), 1}, Paint::solid(Color::Black));

    if (!s_pull_sleep_sub) {
        const char *labels[5] = { "全刷", "翻轉", "聲音", "推播", "休眠" };
        const bool muted = sticky_settings_buzzer_muted();
        const bool unread = taurus_chat_unread_count() > 0;
        for (int i = 0; i < 5; ++i) {
            const Rect ir = pull_menu_item_rect(box, i, false);
            const bool active = (i == 1 && s_landscape) || (i == 2 && !muted);
            if (active) {
                s_target->fill(Rect{(int16_t)(ir.x + 4), (int16_t)(ir.y + 2), (int16_t)(ir.width - 8), (int16_t)(ir.height - 4)},
                               Paint::solid(Color::Black), 8);
            }
            const Color fg = active ? Color::White : Color::Black;
            const int cx = ir.x + ir.width / 2;
            const int icy = ir.y + 34;
            if (i == 0) draw_pull_icon_refresh(cx, icy, fg);
            else if (i == 1) draw_pull_icon_rotate(cx, icy, fg);
            else if (i == 2) draw_pull_icon_speaker(cx, icy, muted, fg);
            else if (i == 3) draw_pull_icon_chat(cx, icy, unread, fg);
            else draw_icon_lock(cx - 7, icy - 8, fg);
            draw_text_centered(cx, ir.y + ir.height - 28, FONT_M14, labels[i], fg);
            if (i < 4) {
                s_target->fill(Rect{(int16_t)(ir.x + ir.width), (int16_t)(ir.y + 12), 1, (int16_t)(ir.height - 24)},
                               Paint::solid(Color::Black));
            }
        }
    } else {
        const char *slabels[4] = { "Zzz 休眠", "行事曆", "圖檔模式", "返回" };
        for (int i = 0; i < 4; ++i) {
            const Rect ir = pull_menu_item_rect(box, i, true);
            s_target->stroke(ir, Paint::solid(Color::Black), 1, 8);
            const int cy = ir.y + ir.height / 2;
            if (i == 2) {
                draw_frame_icon(s_target, ir.x + 28, cy, 10);
                draw_text(ir.x + 50, cy - 9, FONT_M16, slabels[i]);
            } else {
                draw_text_centered(ir.x + ir.width / 2, cy - 9, FONT_M16, slabels[i]);
            }
        }
    }

    /* Bottom centered thin pull handle pill */
    const int hw = 64;
    s_target->fill(Rect{(int16_t)(box.x + (box.width - hw) / 2), (int16_t)(box.y + box.height - 10), (int16_t)hw, 4},
                   Paint::solid(Color::Black), 2);
}

static void draw(const InputSnapshot &input)
{
    /* Paper first: FreeInk's fill plots pixel by pixel, a memset doesn't. */
    memset(s_display.getFrameBuffer(), 0xFF, (size_t)s_display.getDisplayWidthBytes() * s_display.getDisplayHeight());
    uint32_t epoch = s_navigation_epoch.load();
    g_app->render(input);
    if (!present_image()) {
        if (s_render_image) {
            /* A hide raced rendering: rebuild the face/Settings and its hit
             * regions before presenting, rather than showing a blank frame. */
            memset(s_display.getFrameBuffer(), 0xFF,
                   (size_t)s_display.getDisplayWidthBytes() * s_display.getDisplayHeight());
            epoch = s_navigation_epoch.load();
            g_app->render(input);
        }
        if (s_pull_menu && !s_settings && !s_image_shown) {
            draw_pull_menu();
        }
        present();
    }
    /* Input sampled during a page refresh still belongs to the old page. */
    if (epoch == s_navigation_epoch.load()) s_presented_epoch = epoch;
}

static void set_page(bool settings)
{
    if (settings == s_settings) return;
    navigation_changed();
    s_settings = settings;
    s_mic_visible = false;   /* re-enable only after the face is drawn */
    s_face_active = !settings;
    if (!settings) settings_home();
}

/* Touch events since the last pass, as FreeInkUI input: a press, then on its
 * release a tap, a long press or a swipe. */
static void handle_touch(void)
{
    static int16_t down_x, down_y;
    static int64_t down_us;
    static bool down;
    TouchEvent e;
    while (xQueueReceive(s_touch_q, &e, 0) == pdTRUE) {
        if (e.epoch != s_navigation_epoch.load()) {
            down = false;
            continue;
        }
        if (s_pocket_lock) {
            down = false;
            continue;
        }
        if (s_image_shown) {
            if (e.down && !down) {
                down = true; down_x = e.x; down_y = e.y; down_us = e.time_us;
            } else if (!e.down && down) {
                down = false;
                s_pull_menu = false;
                s_pull_sleep_sub = false;
                image_hide();
                request_draw();
            }
            continue;
        }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        if (toolbox_is_open()) {
            toolbox_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (games_is_open()) {
            games_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (stocks_is_open()) {
            stocks_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (ha_is_open()) {
            ha_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (tuner_is_open()) {
            tuner_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (weather_is_open()) {
            weather_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (notes_is_open()) {
            notes_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (pomodoro_is_open()) {
            pomodoro_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (calendar_is_open()) {
            calendar_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
        if (taurus_chat_is_open()) {
            taurus_chat_touch(e.x, e.y, e.down, e.is_move, e.time_us);
            continue;
        }
#endif
        InputSnapshot in;
        in.touchX = e.x;
        in.touchY = e.y;
        if (e.down && !down) {
            down = true;
            down_x = e.x;
            down_y = e.y;
            down_us = e.time_us;
            continue;
        }
        if (e.down) continue;
        if (!down) continue;   /* an orphan release cannot become a tap */
        down = false;
        int dx = e.x - down_x, dy = e.y - down_y;
        if (s_pull_menu && !s_settings && !s_image_shown) {
            if (dy <= -SWIPE_PX && abs(dy) > abs(dx)) {
                s_pull_menu = false; s_pull_sleep_sub = false;
                request_draw();
                break;
            }
            const Rect box = pull_menu_rect(s_pull_sleep_sub);
            if (down_x < box.x || down_x > box.x + box.width || down_y < box.y || down_y > box.y + box.height) {
                s_pull_menu = false; s_pull_sleep_sub = false;
                request_draw();
                break;
            }
            if (abs(dx) >= SWIPE_PX || abs(dy) >= SWIPE_PX) {
                break;
            }
            if (down_y >= box.y + box.height - 20) {
                s_pull_menu = false; s_pull_sleep_sub = false;
                request_draw();
                break;
            }
            if (!s_pull_sleep_sub) {
                for (int i = 0; i < 5; ++i) {
                    const Rect ir = pull_menu_item_rect(box, i, false);
                    if (down_x >= ir.x && down_x <= ir.x + ir.width && down_y >= ir.y && down_y <= ir.y + ir.height) {
                        if (i == 0) { s_pull_menu = false; s_need_clean = true; }
                        else if (i == 1) { s_pull_menu = false; apply_orientation(!s_landscape, true); }
                        else if (i == 2) { sticky_settings_set_buzzer_muted(!sticky_settings_buzzer_muted()); }
                        else if (i == 3) { s_pull_menu = false; taurus_chat_open_reader(); }
                        else { s_pull_sleep_sub = true; }
                        request_draw();
                        break;
                    }
                }
            } else {
                for (int i = 0; i < 4; ++i) {
                    const Rect ir = pull_menu_item_rect(box, i, true);
                    if (down_x >= ir.x && down_x <= ir.x + ir.width && down_y >= ir.y && down_y <= ir.y + ir.height) {
                        if (i == 0) {
                            /* Zzz 休眠: always enter pure sleep using Settings default style */
                            s_pull_menu = false; s_pull_sleep_sub = false;
                            s_sleep_override = -1;
                            muse_state_set_asleep(true);
                        } else if (i == 1) {
                            /* 行事曆: deep-sleep desk calendar, NOT the Toolbox interactive calendar */
                            s_pull_menu = false; s_pull_sleep_sub = false;
                            s_sleep_override = 1;
                            muse_state_set_asleep(true);
                        } else if (i == 2) {
                            /* 圖檔模式: enter sleep with saved photo / frame clock if available */
                            s_pull_menu = false; s_pull_sleep_sub = false;
                            if (sticky_push_has_wallpaper()) {
                                s_sleep_override = 2;
                                muse_state_set_asleep(true);
                            } else {
                                ESP_LOGI(TAG, "sleep photo mode requested but no sleep_art.g4 saved");
                            }
                        } else {
                            s_pull_sleep_sub = false;
                        }
                        request_draw();
                        break;
                    }
                }
            }
            break;
        }
        if (abs(dy) >= SWIPE_PX && abs(dy) > abs(dx)) {
            if (s_settings && !settings_typing()) {
                settings_scroll(dy);
                request_draw();
                break;
            }
            if (!s_settings && !s_image_shown) {
                if (down_y < 180 && dy >= 80) {
                    s_pull_menu = true; s_pull_sleep_sub = false;
                    request_draw();
                    break;
                }
                if (dy <= -SWIPE_PX) {
                    muse_input_touch_talk(true);
                    vTaskDelay(pdMS_TO_TICKS(120));
                    muse_input_touch_talk(false);
                    break;
                }
            }
            continue;
        }
        if (abs(dx) >= SWIPE_PX && abs(dx) > abs(dy)) {
            if (s_image_shown) continue;
            if (!s_settings) {
                if (dx > 0) { toolbox_open(); }
                else if (dx < 0) { taurus_chat_open(); }
            } else if (dx > 0 && !settings_typing() && !settings_back()) {
                muse_ui_close_settings();
                break;
            }
            request_draw();
            break;
        }
        in.touchX = down_x;
        in.touchY = down_y;
        in.touchReleased = true;
        in.longPress = e.time_us - down_us >= LONG_PRESS_MS * 1000;
        uint32_t epoch = s_navigation_epoch.load();
        if (g_app->route(in)) {
            request_draw();
            if (epoch != s_navigation_epoch.load() || settings_keyboard_changed()) break;
        }
    }
}

static void ui_task(void *arg)
{
    (void)arg;
    [[maybe_unused]] const TickType_t frame = pdMS_TO_TICKS(muse_board->frame_ms > 0 ? muse_board->frame_ms : 1000);
    TickType_t next_frame = xTaskGetTickCount();
    float next_settings_tick = 0;
    for (;;) {
        TickType_t now_ticks = xTaskGetTickCount();
        TickType_t wait = (TickType_t)(next_frame - now_ticks) < portMAX_DELAY / 2 ? next_frame - now_ticks : 0;
        /* Asleep, a button wakes Muse without telling this task: look again
         * every 200 ms (or 1000 ms in battery low-power standby on Sticky so the clock keeps ticking). */
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        TickType_t sleep_ticks = s_dark ? pdMS_TO_TICKS(s_paused ? 1000 : 200)
                                        : (s_paused ? portMAX_DELAY : wait);
        ulTaskNotifyTake(pdTRUE, sleep_ticks);
        if (s_paused && !s_dark) continue;
#else
        ulTaskNotifyTake(pdTRUE, s_paused ? portMAX_DELAY : s_dark ? pdMS_TO_TICKS(200) : wait);
        if (s_paused) continue;
#endif
        float now = (float)esp_timer_get_time() / 1e6f;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        taurus_chat_init_ext_sync();
        if (!s_dark && muse_wifi_connected()) {
            muse_hatch_passive_sync(true);
            muse_hatch_passive_poll();
        }
#endif

        /* Hybrid Standby (Sticky):
         * Stage 1 (Daytime / USB / newly idle): keep Wi-Fi & BLE alive, partial-refresh clock & SHT40 every minute.
         * Stage 2 (On battery: Night 23:00-07:00 after 10 min, or Day after 2 hr): enter ESP32 Deep Sleep Clock. */
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        static int64_t s_standby_since_us = 0;
        static int s_standby_last_min = -1;
        static uint16_t s_standby_ticks = 0;
        static bool s_pause_charge_for_ds = false;
#endif
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        const bool sticky_app_open = toolbox_is_open() || games_is_open() || stocks_is_open() || ha_is_open() || tuner_is_open() ||
                                     weather_is_open() || notes_is_open() || pomodoro_is_open() || calendar_is_open() ||
                                     taurus_chat_is_open();
        if (pomodoro_is_open() && pomodoro_is_running()) {
            muse_state_poke();
            if (muse_state_asleep()) muse_state_set_asleep(false);
        }
#endif
        bool asleep = muse_state_asleep();
        if (asleep && !s_dark) {
            s_dark = true;
            muse_hatch_passive_sync(false);
            muse_link_prompt_hidden();   /* a setup prompt on a sleeping screen isn't on show: it arms again once awake */
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
            sticky_touch_power_suspend(); /* Shared GT911 power-down (INT/RST low before rail off) */
            s_standby_since_us = esp_timer_get_time();
            s_standby_ticks = 0;
            { float tc = 0.0f, rh = 0.0f; if (sticky_sht40_get_cached(&tc, &rh, true)) sticky_sensors_record(tc, rh); }
            read_face(now);
            s_standby_last_min = s_face.clock_snap.valid ? (int)s_face.clock_snap.min : -1;
            s_drawn = s_face;
            const int eff_ds_style = (s_sleep_override >= 0) ? s_sleep_override : (int)sticky_get_ds_style();
            if ((eff_ds_style == 2 || eff_ds_style == 3) && sticky_push_has_wallpaper()) {
                muse_eink_show_saved_g4("/storage/sleep_art/sleep_art.g4");
                continue;
            }
            if (s_image_shown || taurus_chat_has_active_push()) {
                ESP_LOGI(TAG, "redraw: suppressed on sleep entry (img=%d push=%d)",
                         (int)s_image_shown.load(), (int)taurus_chat_has_active_push());
                continue;
            }
#endif
            ESP_LOGI(TAG, "redraw: reason=sleep_entry");
            s_need_clean = true;
            draw(InputSnapshot{});
            continue;
        }
        if (!asleep && s_dark) {
            s_dark = false;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
            sticky_touch_power_resume(); /* Shared GT911 rail-on + INT/RST reset + 250ms settle + I2C probe */
            s_face.ds_sleeping_banner = false;
            s_standby_since_us = 0;
            s_sleep_override = -1;
            if (s_image_shown || taurus_chat_has_active_push()) {
                ESP_LOGI(TAG, "redraw: suppressed on wake (img=%d push=%d)",
                         (int)s_image_shown.load(), (int)taurus_chat_has_active_push());
            } else {
                ESP_LOGI(TAG, "redraw: reason=wake");
                sticky_diag_log("I", "redraw: wake");
                if (muse_eink_push_unread_count() > 0) {
                    taurus_chat_open_reader();
                } else {
                    s_need_clean = true;
                    s_draw_now = true;
                }
            }
#else
            s_need_clean = true;
            s_draw_now = true;
#endif
        }
        if (s_dark) {
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
            struct tm ltm{};
            if (muse_clock_local(&ltm) && ltm.tm_min != s_standby_last_min) {
                s_standby_last_min = ltm.tm_min;
                s_standby_ticks++;
                sticky_sht40_get_cached(NULL, NULL, true);
                muse_power_t pw_ds = muse_state_power();
                int64_t idle_sec = (esp_timer_get_time() - s_standby_since_us) / 1000000LL;
                uint8_t ds_mode = sticky_get_ds_mode();
                bool is_night = (ltm.tm_hour >= 23 || ltm.tm_hour < 7);
                int64_t ds_thresh_sec = (ds_mode == 2) ? 180LL : (is_night ? 300LL : 600LL);
                const bool hold_static = sticky_app_open || s_image_shown || taurus_chat_has_active_push();
                const bool push_idle_ds = taurus_chat_has_active_push() && (idle_sec >= ds_thresh_sec * 2);
                const bool subapp_idle_ds = sticky_app_open && (idle_sec >= ds_thresh_sec * 2);
                bool allow_ds = (ds_mode != 1) && !pw_ds.usb && (!sticky_app_open || subapp_idle_ds) && (!taurus_chat_has_active_push() || push_idle_ds);

                if (allow_ds && idle_sec >= ds_thresh_sec) {
                    sticky_ds_clock_set_hold_image(s_image_shown.load());
                    if (s_image_shown) {
                        /* Keep pushed image untouched on bistable e-paper and enter low-power sleep */
                        ESP_LOGI(TAG, "standby: keeping pushed image into deep sleep (zero refresh)");
                        s_display.deepSleep();
                    } else {
                        /* Transition to Stage 2: Deep Sleep Clock */
                        ESP_LOGI(TAG, "redraw: reason=deep_sleep_clock");
                        read_face(now);
                        s_face.ds_sleeping_banner = true;
                        s_drawn = s_face;
                        if (s_board_rendering && s_board_rendering->set_interactive) {
                            s_board_rendering->set_interactive(true);
                        }
                        s_need_clean = true;
                        draw(InputSnapshot{});
                        s_display.deepSleep();
                    }
                    int64_t ums = 0;
                    int16_t off_min = 480;
                    uint8_t cflags = 1;
                    muse_clock_get(&ums, &off_min, &cflags);
                    sticky_enter_deep_sleep_clock(off_min, (cflags & 1) != 0, s_pause_charge_for_ds,
                                                  &s_face.clock_snap, 0, ltm.tm_sec);
                } else if (!hold_static) {
                    /* Stage 1: Light Standby per-minute fast partial refresh (skipped while holding pushed image / push card / App) */
                    ESP_LOGI(TAG, "redraw: reason=standby_min_tick");
                    read_face(now);
                    s_face.ds_sleeping_banner = false;
                    s_drawn = s_face;
                    if (s_board_rendering && s_board_rendering->set_interactive) {
                        s_board_rendering->set_interactive(true);
                    }
                    s_need_clean = (ltm.tm_min == 0 || s_standby_ticks >= 15);
                    if (s_need_clean) s_standby_ticks = 0;
                    draw(InputSnapshot{});
                }
                if (pw_ds.usb || ltm.tm_min == 0) {
                    sticky_push_sync_to_sd(false);
                }
            }
#endif
            continue;
        }

        if (s_want_face) {
            s_want_face = false;
            set_page(false);
            s_draw_now = true;
        }
        xSemaphoreTake(s_image_mutex, portMAX_DELAY);
        if (s_image_new && s_image_bits) {
            s_image_new = false;
            s_mic_visible = false;
            if (!s_image_shown) navigation_changed();
            s_image_shown = true;
            s_need_clean = true;
            s_draw_now = true;
        }
        xSemaphoreGive(s_image_mutex);

        handle_touch();

        muse_mode_t was = s_face.mode;
        read_face(now);
        if (s_face.mode != was && s_face.mode == MUSE_MODE_LISTENING) {
            image_hide();
            set_page(false);
        }
        if (s_settings && now >= next_settings_tick) {
            next_settings_tick = now + (muse_board->frame_ms > 0 ? muse_board->frame_ms : 1000) / 1000.0f;
            if (settings_tick()) s_draw_now = true;
        }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        {
            static sticky_battery_care::State s_batt_care{};
            static int64_t s_last_care_us = 0;
            int64_t now_us = esp_timer_get_time();
            if (s_last_care_us == 0 || (now_us - s_last_care_us) >= 10000000LL) {
                s_last_care_us = now_us;
                muse_power_t pw = muse_state_power();
                {
                    static int s_last_usb_pm = -1;
                    static int s_last_tier = -1; /* 0=Batt-Eco, 1=Batt-Active, 2=USB-Idle, 3=USB-Burst */
#if CONFIG_PM_ENABLE
                    static esp_pm_lock_handle_t s_cpu_max_lock = nullptr;
                    static esp_pm_lock_handle_t s_no_ls_lock = nullptr;
                    static bool s_cpu_lock_held = false;
                    static bool s_no_ls_held = false;
                    if (!s_cpu_max_lock) esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "usb_burst", &s_cpu_max_lock);
                    if (!s_no_ls_lock) esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "ui_active", &s_no_ls_lock);
#endif
                    int cur_usb = pw.usb ? 1 : 0;
                    float idle_s = muse_state_idle_secs();
                    bool ui_active = !s_dark && ((idle_s < 60.0f) || taurus_chat_is_open() || games_is_open());
                    int tier = pw.usb ? (ui_active ? 3 : 2) : (ui_active ? 1 : 0);

                    if (cur_usb != s_last_usb_pm) {
                        s_last_usb_pm = cur_usb;
#if CONFIG_PM_ENABLE
                        esp_pm_config_t pm_cfg = {};
                        pm_cfg.max_freq_mhz = pw.usb ? 240 : 160;
                        pm_cfg.min_freq_mhz = pw.usb ? 80 : 40;
                        pm_cfg.light_sleep_enable = !pw.usb;
                        esp_pm_configure(&pm_cfg);
#endif
                    }
                    if (tier != s_last_tier) {
                        s_last_tier = tier;
#if CONFIG_PM_ENABLE
                        bool want_cpu_max = (tier == 3);
                        bool want_no_ls = (tier >= 1);
                        if (want_cpu_max && !s_cpu_lock_held && s_cpu_max_lock) {
                            esp_pm_lock_acquire(s_cpu_max_lock);
                            s_cpu_lock_held = true;
                        } else if (!want_cpu_max && s_cpu_lock_held && s_cpu_max_lock) {
                            esp_pm_lock_release(s_cpu_max_lock);
                            s_cpu_lock_held = false;
                        }
                        if (want_no_ls && !s_no_ls_held && s_no_ls_lock) {
                            esp_pm_lock_acquire(s_no_ls_lock);
                            s_no_ls_held = true;
                        } else if (!want_no_ls && s_no_ls_held && s_no_ls_lock) {
                            esp_pm_lock_release(s_no_ls_lock);
                            s_no_ls_held = false;
                        }
#endif
                        if (!games_is_open()) {
                            esp_wifi_set_ps(tier == 3 ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
                        }
                        ::sticky_set_power_tier_idx(tier);
                        ESP_LOGI(TAG, "power tier -> %s (WiFi PS=%s)",
                                 muse_eink_power_tier_name(), tier == 3 ? "NONE" : "MIN_MODEM");
                    }
                }
                bool has_pct = (pw.battery_pct >= 0);
                uint16_t pct = has_pct ? (uint16_t)pw.battery_pct : 0u;
                float temp_c = pw.has_temp ? (float)pw.temp_c : NAN;
                time_t ep = time(NULL);
                sticky_battery_care::update(s_batt_care, pw.usb, has_pct, pct, temp_c,
                                            ep > 1700000000 ? (uint32_t)ep : 0u, pw.charge_done);
                s_pause_charge_for_ds = (s_batt_care.chgPausedByCare || s_batt_care.thermalPaused);
                {
                    int bc_idx = 0;
                    if (pw.usb) {
                        if (s_batt_care.thermalPaused) bc_idx = 1;
                        else if (s_batt_care.chgPausedByCare) bc_idx = 2;
                        else if (s_batt_care.chgBoost100Once) bc_idx = 3;
                        else bc_idx = 4;
                    }
                    ::sticky_set_batt_care_idx(bc_idx);
                }
                { float tc = 0.0f, rh = 0.0f; if (sticky_sht40_get_cached(&tc, &rh, true)) sticky_sensors_record(tc, rh); }
            }
        }
        if (muse_eink_taurus_consume_push_open()) {
            if (s_image_shown) image_hide();
            if (s_settings) set_page(false);
            if (!taurus_chat_is_open()) taurus_chat_open_reader();
            s_draw_now = true;
        }
        if (muse_eink_taurus_flush_pending() &&
            !s_settings && !s_image_shown && !taurus_chat_is_open() &&
            !toolbox_is_open() && !games_is_open() && !stocks_is_open() && !ha_is_open() && !tuner_is_open() &&
            !weather_is_open() && !notes_is_open() && !pomodoro_is_open() &&
            !calendar_is_open()) {
            taurus_chat_open_reader();
        }
        {
            muse_power_t pw_sync = muse_state_power();
            if (pw_sync.usb && !s_image_shown) {
                sticky_push_sync_to_sd(false);
            }
        }
        if (toolbox_is_open() && toolbox_tick()) s_draw_now = true;
        if (games_is_open() && games_tick()) s_draw_now = true;
        if (stocks_is_open() && stocks_tick()) s_draw_now = true;
        if (ha_is_open() && ha_tick()) s_draw_now = true;
        if (tuner_is_open() && tuner_tick()) s_draw_now = true;
        if (weather_is_open() && weather_tick()) s_draw_now = true;
        if (notes_is_open() && notes_tick()) s_draw_now = true;
        if (pomodoro_is_open() && pomodoro_tick()) s_draw_now = true;
        if (calendar_is_open() && calendar_tick()) s_draw_now = true;
        if (taurus_chat_is_open() && taurus_chat_tick()) s_draw_now = true;
        muse_eink_slideshow_poll();
#endif

        /* Muse moves a frame per frame_ms while the face shows. */
        bool frame_due = (TickType_t)(xTaskGetTickCount() - next_frame) < portMAX_DELAY / 2;
        bool draw_requested = s_draw_now.exchange(false);
        bool redraw = draw_requested || !(s_face == s_drawn) || g_app->invalidated();
        if (s_image_shown) {
            /* An image stays as it is, unless the pairing card comes or goes over it. */
            redraw = draw_requested || strcmp(s_face.pair_code, s_drawn.pair_code) != 0;
        } else if (sticky_app_open) {
            /* Full-screen Sticky apps (Toolbox, Games, Weather, etc.) do not render s_face;
             * ignore background clock/SHT40/battery changes so they never cause spurious refreshes. */
            redraw = draw_requested || g_app->invalidated() || (strcmp(s_face.pair_code, s_drawn.pair_code) != 0);
        }
        if (frame_due) {
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
            const TickType_t dyn_frame = pdMS_TO_TICKS(s_face.mode == MUSE_MODE_IDLE ? 15000 : 450);
            next_frame = xTaskGetTickCount() + dyn_frame;
#else
            next_frame = xTaskGetTickCount() + frame;
#endif
            if (!s_settings && !s_image_shown
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
                && !taurus_chat_is_open() && !toolbox_is_open() && !games_is_open() && !stocks_is_open() && !ha_is_open() && !tuner_is_open() && !weather_is_open() && !notes_is_open() && !pomodoro_is_open() && !calendar_is_open()
#endif
               ) {
                float mode_t;
                muse_state_mode(&mode_t);
                muse_pose_t pose = {.mode = s_face.mode, .t = now, .mode_t = mode_t,
                                    .level = s_level, .happy = muse_state_happiness(), .working = 0};
                if (pose.mode == MUSE_MODE_SPEAKING && muse_voice_reply_waiting()) pose.mode = MUSE_MODE_IDLE;
                muse_pixel_render(&pose);
                render_art(s_face.answering ? s_read.px : s_canvas_px);
                redraw = true;
            }
        }
        bool presented = redraw;
        if (s_board_rendering && s_board_rendering->set_interactive) {
            bool interactive = s_settings;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
            /* Always use single-pass fast differential window refresh on Sticky for snappy UI & touch */
            interactive = true;
#endif
            s_board_rendering->set_interactive(interactive);
        }
        if (redraw) {
            s_drawn = s_face;
            draw(InputSnapshot{});
        } else if (!s_image_shown && s_board_rendering && s_board_rendering->present &&
                   s_board_rendering->pending && s_board_rendering->pending()) {
            s_board_rendering->present(false);
            presented = true;
        }
        /* Link's setup prompt is on show once the panel refreshes that draw it are done: it arms here, after
         * draw(), so a touch or key that went down before then never confirms it. A board that settles changed
         * pixels over several presents has drawn it once nothing is pending or after that many presents. */
        if (s_drawn.confirm && s_face.confirm) {
            if (presented) s_prompt_presents++;
            if (!s_board_rendering || !s_board_rendering->pending || !s_board_rendering->pending() ||
                s_prompt_presents >= s_board_rendering->settle_presents)
                muse_link_prompt_shown();
        } else {
            s_prompt_presents = 0;
        }
    }
}

/* The read layout's page, as muse_ui.c's build_answer works it out for a
 * rectangle: Muse small under the status line and the most text that fits
 * under it, above the page dots. */
static void layout(void)
{
    s_canvas_px = MUSE_PX_W * 5;
    if (s_canvas_px > g_w) s_canvas_px = g_w / MUSE_PX_W * MUSE_PX_W;
    s_dy = (g_h - 466) / 2;
    const int cap_h = 2 * line_height(FONT_UNSCII16) + CAPTION_LINE_SPACE;
    const int meter_y = 179 - cap_h - 6 - METER_SEG_PX / 2;
    const int art_bottom = meter_y - METER_SEG_PX / 2 - 4;
    s_big_y = art_bottom - (s_canvas_px / 2 - ART_BLANK_ROWS * (s_canvas_px / MUSE_PX_W));

    const int cw = text_width(FONT_UNSCII16, "M");
    const int pitch = line_height(FONT_UNSCII16) + CAPTION_LINE_SPACE;
    ReplyBox &l = s_read;
    int status_bottom = 20 + s_dy + 16 - g_h / 2;
    l.px = MUSE_PX_W * MINI_CELL_PX;
    l.y = status_bottom + 2 + l.px / 2;
    int art_mini = l.y + l.px / 2 - ART_BLANK_ROWS * MINI_CELL_PX;
    l.top = art_mini + 8;
    l.cols = 16;
    l.lines = 2;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    l.top = 44 - g_h / 2;
    int bottom = g_h / 2 - 68;
#else
    int bottom = g_h / 2 - 28;
#endif
    const int max_cols = (g_w > g_h) ? 44 : 24;
    for (int c = 12; c <= max_cols && c * cw <= g_w - 16; c++) {
        int n = (bottom - l.top + CAPTION_LINE_SPACE) / pitch;
        while ((c + 1) * n > MUSE_CAPTION_MAX * 2 / 3) n--;
        if (c * n > l.cols * l.lines) {
            l.cols = c;
            l.lines = n;
        }
    }
    l.w = l.cols * cw;
    l.h = l.lines * pitch - CAPTION_LINE_SPACE;
    muse_state_set_page(l.cols, l.lines);
    ESP_LOGI(TAG, "reply pages: %d x %d read", l.cols, l.lines);
}

static bool s_settings_from_toolbox = false;
void muse_ui_open_settings(void) { s_pull_menu = false; s_settings_from_toolbox = false; set_page(true); request_draw(); }
void muse_ui_open_settings_from_toolbox(void) { s_pull_menu = false; s_settings_from_toolbox = true; set_page(true); request_draw(); }
void muse_ui_close_settings(void) {
    set_page(false);
    if (s_settings_from_toolbox) {
        s_settings_from_toolbox = false;
        toolbox_open();
    }
    request_draw();
}

static void draw_line_b(int x0, int y0, int x1, int y1, Paint ink)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        s_target->fill(Rect{(int16_t)x0, (int16_t)y0, 2, 2}, ink);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void draw_cloud_shape(int cx, int cy, int w, int h, Paint ink)
{
    int bx = cx - w / 2;
    int by = cy + h / 2 - 4;
    s_target->fill(Rect{(int16_t)(bx + 2), (int16_t)(by - 5), (int16_t)(w - 4), 7}, Paint::solid(Color::White));
    s_target->stroke(Rect{(int16_t)bx, (int16_t)(by - 7), (int16_t)w, 9}, ink, 2, 4);
    s_target->fill(Rect{(int16_t)(cx - w / 4 - 4), (int16_t)(cy - h / 2 + 2), (int16_t)(w / 2 + 2), (int16_t)(h / 2 + 2)},
                   Paint::solid(Color::White));
    s_target->stroke(Rect{(int16_t)(cx - w / 4 - 4), (int16_t)(cy - h / 2 + 2), (int16_t)(w / 2 + 2), (int16_t)(h / 2 + 2)},
                     ink, 2, 6);
    s_target->fill(Rect{(int16_t)(bx + 3), (int16_t)(by - 5), (int16_t)(w - 6), 5}, Paint::solid(Color::White));
}

void draw_wifi_badge(int cx, int cy, int r, WifiBadgeState st, Color color)
{
    if (!s_target) return;
    Paint ink = Paint::solid(color);
    Paint bg = Paint::solid(Color::White);
    int d = (r < 6) ? 6 : r;
    const int dot_r = (d >= 16) ? 3 : 1;
    const int thick = (d >= 16) ? 3 : 1;
    const int half = thick / 2;
    const int ox = cx;
    const int oy = cy + d / 2 - dot_r / 2;

    auto draw_arc = [&](float rad) {
        int steps = (int)(rad * 2.4f);
        if (steps < 24) steps = 24;
        for (int i = 0; i <= steps; ++i) {
            float deg = -138.0f + (96.0f * (float)i) / (float)steps;
            float th = deg * 0.0174532925f;
            int ax = ox + (int)roundf(rad * cosf(th));
            int ay = oy + (int)roundf(rad * sinf(th));
            s_target->fill(Rect{(int16_t)(ax - half), (int16_t)(ay - half), (int16_t)thick, (int16_t)thick}, ink);
        }
    };

    /* Bottom-center origin dot */
    s_target->fill(Rect{(int16_t)(ox - dot_r), (int16_t)(oy - dot_r), (int16_t)(dot_r * 2 + (d >= 16 ? 0 : 1)), (int16_t)(dot_r * 2 + (d >= 16 ? 0 : 1))}, ink);
    /* Concentric curved signal arcs (-138 deg to -42 deg) */
    draw_arc((float)d * 0.42f);
    draw_arc((float)d * 0.72f);
    if (st != WifiBadgeState::Connecting) {
        draw_arc((float)d * 1.02f);
    }
    if (st == WifiBadgeState::Disconnected) {
        int s = (d * 3) / 4;
        draw_line_b(ox - s - 1, oy - d - 1, ox + s + 1, oy + 1, bg);
        draw_line_b(ox - s, oy - d, ox + s, oy, ink);
        draw_line_b(ox - s, oy - d + 1, ox + s, oy + 1, ink);
    }
}

void draw_weather_icon(int cx, int cy, int r, const char *summary, Color color)
{
    if (!s_target) return;
    Paint ink = Paint::solid(color);
    const char *raw = summary ? summary : "";
    /* Extract only the condition token from "<city> · <cond> <temp>°C · 降雨 <pop>%"
     * so city names (e.g. 霧峰) and the trailing "降雨" label never false-trigger icons. */
    char cond[32] = {};
    const char *sep = strstr(raw, "\xc2\xb7 ");
    const char *cstart = sep ? (sep + 3) : raw;
    const char *cend = strstr(cstart, "\xc2\xb7");
    if (!cend) cend = cstart + strlen(cstart);
    const char *rain_lbl = strstr(cstart, "降雨");
    if (rain_lbl && rain_lbl < cend) cend = rain_lbl;
    size_t clen = (cend > cstart) ? (size_t)(cend - cstart) : 0;
    if (clen >= sizeof(cond)) clen = sizeof(cond) - 1;
    memcpy(cond, cstart, clen);
    cond[clen] = '\0';
    const char *s = cond;
    const int w = r * 2;
    const int h = (r * 3) / 2;

    if (strstr(s, "雷")) {
        /* Thunderstorm: cloud + zigzag lightning bolt */
        draw_cloud_shape(cx, cy - 4, w, h - 4, ink);
        draw_line_b(cx + 1, cy + 2, cx - 3, cy + 8, ink);
        draw_line_b(cx - 3, cy + 8, cx + 2, cy + 8, ink);
        draw_line_b(cx + 2, cy + 8, cx - 2, cy + r, ink);
    } else if (strstr(s, "大雨") || strstr(s, "豪雨")) {
        /* Heavy rain: cloud + 4 thick slanted streaks */
        draw_cloud_shape(cx, cy - 4, w, h - 4, ink);
        for (int i = -1; i <= 2; ++i) {
            int rx = cx + i * 6 - 3;
            draw_line_b(rx, cy + 3, rx - 3, cy + r, ink);
        }
    } else if (strstr(s, "毛毛雨") || strstr(s, "小雨")) {
        /* Drizzle: cloud + 3 light dots */
        draw_cloud_shape(cx, cy - 4, w, h - 4, ink);
        for (int i = -1; i <= 1; ++i) {
            int rx = cx + i * 6;
            s_target->fill(Rect{(int16_t)(rx - 1), (int16_t)(cy + 6), 2, 3}, ink);
            s_target->fill(Rect{(int16_t)(rx - 3), (int16_t)(cy + 11), 2, 2}, ink);
        }
    } else if (strstr(s, "雨")) {
        /* Rain / shower: cloud + 3 medium slanted drops */
        draw_cloud_shape(cx, cy - 4, w, h - 4, ink);
        for (int i = -1; i <= 1; ++i) {
            int rx = cx + i * 7;
            draw_line_b(rx, cy + 4, rx - 2, cy + r - 2, ink);
        }
    } else if (strstr(s, "雪")) {
        /* Snow: cloud + 3 cross flakes */
        draw_cloud_shape(cx, cy - 4, w, h - 4, ink);
        for (int i = -1; i <= 1; ++i) {
            int rx = cx + i * 7;
            int ry = cy + 9;
            s_target->fill(Rect{(int16_t)(rx - 2), (int16_t)ry, 5, 1}, ink);
            s_target->fill(Rect{(int16_t)rx, (int16_t)(ry - 2), 1, 5}, ink);
        }
    } else if (strstr(s, "霧")) {
        /* Fog: 3 crisp horizontal bars */
        for (int i = -1; i <= 1; ++i) {
            int y = cy + i * 5;
            int lw = (i == 0) ? w : (w - 6);
            s_target->fill(Rect{(int16_t)(cx - lw / 2), (int16_t)y, (int16_t)lw, 2}, ink);
        }
    } else if (strstr(s, "多雲") || strstr(s, "時晴")) {
        /* Partly cloudy: peeking sun disk + foreground cloud */
        int sx = cx + r / 2 - 2, sy = cy - r / 2 + 2;
        s_target->stroke(Rect{(int16_t)(sx - 5), (int16_t)(sy - 5), 10, 10}, ink, 2, 5);
        s_target->fill(Rect{(int16_t)sx, (int16_t)(sy - 8), 2, 3}, ink);
        s_target->fill(Rect{(int16_t)(sx + 6), (int16_t)sy, 3, 2}, ink);
        draw_cloud_shape(cx - 2, cy + 2, w - 2, h - 4, ink);
    } else if (strstr(s, "陰")) {
        /* Overcast: double stacked cloud */
        draw_cloud_shape(cx + 3, cy - 3, w - 6, h - 6, ink);
        draw_cloud_shape(cx - 2, cy + 3, w - 2, h - 6, ink);
    } else if (strstr(s, "晴")) {
        /* Sunny: crisp sun + 8 rays */
        int sr = std::max(4, r / 2);
        s_target->stroke(Rect{(int16_t)(cx - sr), (int16_t)(cy - sr), (int16_t)(sr * 2), (int16_t)(sr * 2)}, ink, 2, sr);
        s_target->fill(Rect{(int16_t)(cx - 1), (int16_t)(cy - r), 2, 4}, ink);
        s_target->fill(Rect{(int16_t)(cx - 1), (int16_t)(cy + r - 3), 2, 4}, ink);
        s_target->fill(Rect{(int16_t)(cx - r), (int16_t)(cy - 1), 4, 2}, ink);
        s_target->fill(Rect{(int16_t)(cx + r - 3), (int16_t)(cy - 1), 4, 2}, ink);
        int d = (r * 7) / 10;
        draw_line_b(cx - d, cy - d, cx - d + 2, cy - d + 2, ink);
        draw_line_b(cx + d, cy - d, cx + d - 2, cy - d + 2, ink);
        draw_line_b(cx - d, cy + d, cx - d + 2, cy + d - 2, ink);
        draw_line_b(cx + d, cy + d, cx + d - 2, cy + d - 2, ink);
    } else {
        /* Default / offline: simple cloud outline */
        draw_cloud_shape(cx, cy, w - 2, h - 4, ink);
    }
}

void draw_cjk_scaled_centered(int cx, int cy, int target_px, const char *utf8, Color color, int gap)
{
    if (!utf8 || !utf8[0]) return;
    FontId font = (target_px >= 24) ? FONT_M28 : (target_px >= 19 ? FONT_M20 : FONT_M16);
    if (gap < 0) gap = 0;
    /* Split UTF-8 glyphs so 2-char HA card labels (e.g. 相框, 客廳) honor gap spacing. */
    char gbuf[4][8];
    int gw[4] = {};
    int ng = 0, total_w = 0;
    size_t pos = 0;
    while (utf8[pos] && ng < 4) {
        size_t len = utf8_len(utf8 + pos);
        if (len == 0 || len >= sizeof(gbuf[0])) break;
        memcpy(gbuf[ng], utf8 + pos, len);
        gbuf[ng][len] = '\0';
        gw[ng] = text_width(font, gbuf[ng]);
        total_w += gw[ng] + (ng > 0 ? gap : 0);
        pos += len;
        ng++;
    }
    if (ng == 0 || utf8[pos] != '\0') {
        draw_text_centered(cx, cy - line_height(font) / 2, font, utf8, color);
        return;
    }
    int x = cx - total_w / 2;
    int y = cy - line_height(font) / 2;
    for (int i = 0; i < ng; ++i) {
        draw_text(x, y, font, gbuf[i], color);
        x += gw[i] + gap;
    }
}

void ha_short_label_2chars(const char *src, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!src) return;
    size_t pos = 0, copied = 0;
    int chars = 0;
    while (src[pos] && chars < 2) {
        size_t len = utf8_len(src + pos);
        if (len == 0 || copied + len >= cap) break;
        memcpy(out + copied, src + pos, len);
        copied += len;
        pos += len;
        chars++;
    }
    out[copied] = '\0';
}

}  // namespace muse_eink

using namespace muse_eink;

/* ─── muse_ui.h ─────────────────────────────────────────────────────────── */

extern "C" esp_err_t muse_ui_start(void)
{
    muse_link_set_prompt_ui();   /* the pairing card draws Link's prompt: each one arms once a frame shows it */
    if (!muse_board->touch_read) {
        ESP_LOGE(TAG, "a FreeInk board needs touch_read");
        return ESP_ERR_NOT_SUPPORTED;
    }
    s_display.begin();
    if (!s_display.getFrameBuffer()) {
        ESP_LOGE(TAG, "display init failed");
        return ESP_FAIL;
    }
    static freeink::ui::DisplayTarget target(s_display.getFrameBuffer(), s_display.getDisplayWidth(),
                                             s_display.getDisplayHeight(), s_display.getDisplayWidthBytes());
    s_target = &target;
    s_landscape = load_saved_landscape();
    if (s_landscape) {
        target.setOrientation(freeink::ui::Orientation::Portrait);
    }
    g_w = target.logicalWidth();
    g_h = target.logicalHeight();
    if (g_w != muse_board->width || g_h != muse_board->height) {
        ESP_LOGW(TAG, "panel is %dx%d, board says %dx%d", g_w, g_h, muse_board->width, muse_board->height);
    }
    if (!fonts_init(target)) return ESP_ERR_NOT_FOUND;

    s_art = (uint8_t *)heap_caps_malloc((size_t)(MUSE_PX_W * 5 + 7) / 8 * MUSE_PX_W * 5, MALLOC_CAP_SPIRAM);
    s_art_rows = (uint16_t *)heap_caps_malloc((size_t)MUSE_PX_W * 5 * ART_STRIP * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    s_image_mutex = xSemaphoreCreateMutex();
    s_touch_q = xQueueCreate(32, sizeof(TouchEvent));
    if (!s_art || !s_art_rows || !s_image_mutex || !s_touch_q) {
        ESP_LOGE(TAG, "ui alloc failed (art=%p rows=%p mtx=%p q=%p int=%u psram=%u)",
                 s_art, s_art_rows, s_image_mutex, s_touch_q,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return ESP_ERR_NO_MEM;
    }

    s_board_rendering = board_rendering();
    if (s_board_rendering && s_board_rendering->begin) s_board_rendering->begin(&s_display);

    layout();
    static App app(target, target.deviceContext());
    g_app = &app;
    app.setScreen(root_screen, nullptr);
    app.on(ACTION_MUSE, on_muse);
    app.on(ACTION_IMAGE, on_image);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    app.on(ACTION_CHAT, [](const ActionEvent &, void *) { taurus_chat_open(); });
    app.on(ACTION_TOOLBOX, [](const ActionEvent &, void *) { toolbox_open(); });
    app.on(ACTION_CANCEL_REC, [](const ActionEvent &, void *) {
        s_pending_qp_label[0] = '\0';
        s_pending_qp_text[0] = '\0';
        muse_voice_cancel_note();
    });
    app.on(ACTION_SEND_REC, [](const ActionEvent &, void *) {
        if (s_pending_qp_text[0]) {
            char *dup = strdup(s_pending_qp_text);
            s_pending_qp_label[0] = '\0';
            s_pending_qp_text[0] = '\0';
            if (dup) muse_chat_ui_text_turn(dup);
        }
        muse_input_touch_talk(false);
        muse_voice_talk_pressed();
    });
    app.on(ACTION_QP_0, [](const ActionEvent &, void *) { quick_prompts_load(); start_quick_prompt_recording(s_quick_prompts[0].label, s_quick_prompts[0].prompt); });
    app.on(ACTION_QP_1, [](const ActionEvent &, void *) { quick_prompts_load(); start_quick_prompt_recording(s_quick_prompts[1].label, s_quick_prompts[1].prompt); });
    app.on(ACTION_QP_2, [](const ActionEvent &, void *) { quick_prompts_load(); start_quick_prompt_recording(s_quick_prompts[2].label, s_quick_prompts[2].prompt); });
    app.on(ACTION_QP_3, [](const ActionEvent &, void *) { quick_prompts_load(); start_quick_prompt_recording(s_quick_prompts[3].label, s_quick_prompts[3].prompt); });
    app.on(ACTION_QP_CUSTOM, [](const ActionEvent &, void *) {
        start_quick_prompt_recording("自訂捷徑", "請幫我更新 Muse 快捷語音按鈕（最多 4 組，包含按鈕名稱與對應引導詞），我想調整的是：");
    });
    toolbox_check_pending_launch();
#endif
    settings_setup(app);

    /* Internal RAM: Settings' handlers write NVS, which turns the cache off. */
    BaseType_t ui_ok = xTaskCreatePinnedToCoreWithCaps(ui_task, "muse_eink", 12288, NULL, MUSE_UI_PRIORITY, &s_task,
                                                       MUSE_UI_CORE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    BaseType_t tp_ok = (ui_ok == pdPASS)
        ? xTaskCreatePinnedToCore(touch_task, "muse_touch", 3072, NULL, MUSE_UI_PRIORITY + 1, &s_touch_task,
                                  MUSE_UI_CORE)
        : pdFAIL;
    if (ui_ok != pdPASS || tp_ok != pdPASS) {
        ESP_LOGE(TAG, "ui/touch task create failed (ui=%d tp=%d int_free=%u int_largest=%u)",
                 (int)ui_ok, (int)tp_ok,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return ESP_ERR_NO_MEM;
    }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    sticky_push_cfg_init();
    sticky_buzzer_init();
#endif
    s_ready = true;
    ESP_LOGI(TAG, "UI up: %dx%d e-paper, %d px Muse, %d ms frames", g_w, g_h, s_canvas_px, muse_board->frame_ms);
    return ESP_OK;
}

extern "C" void muse_eink_display_pause(bool pause)
{
    s_paused = pause;
    if (!pause) {
        if (s_touch_task) xTaskNotifyGive(s_touch_task);
        request_draw();
    }
}

extern "C" bool muse_ui_dark(void)
{
    return s_dark;
}

/* The LVGL UI's v1.0 home and its bench hooks (muse_ui.h): this UI has no
 * screen hold region, no pages to go to by name, and nothing for a bench
 * press to run on (muse_input.c's tap= / page= / ui.redraw= answer that). */
extern "C" bool muse_ui_has_hold_region(void)
{
    return false;
}

extern "C" void muse_ui_goto(const char *page)
{
    (void)page;
}

extern "C" bool muse_ui_run_in_lvgl(void (*fn)(const char *arg), const char *arg)
{
    (void)fn;
    (void)arg;
    return false;
}

extern "C" void muse_ui_redraw_cost(int n, uint32_t *min_us, uint32_t *avg_us, uint32_t *max_us)
{
    (void)n;
    *min_us = *avg_us = *max_us = 0;
}

extern "C" bool muse_ui_face_active(void)
{
    return s_face_active && !s_image_shown;
}

extern "C" void muse_ui_show_face(void)
{
    request_face();
}

extern "C" void muse_ui_set_swipe_enabled(bool enabled)
{
    (void)enabled;   /* swipes are Settings' own business here (settings_typing) */
}

extern "C" void muse_ui_preview_brightness(int pct)
{
    (void)pct;   /* no backlight */
}

extern "C" bool muse_ui_image_size(int *w, int *h)
{
    if (!w || !h || !heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) return false;
    *w = g_w;
    *h = g_h;
    return true;
}

extern "C" int muse_ui_image_bits(void)
{
    return 2;   /* four grays */
}

extern "C" bool muse_ui_image_draw(int x, int y, int w, int h, const uint16_t *pixels)
{
    if (!s_ready || x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > g_w || y + h > g_h) return false;
    xSemaphoreTake(s_image_mutex, portMAX_DELAY);
    if (!s_image_buf) {
        /* The first rectangle of an image: paper to draw onto. */
        s_image_buf = (uint16_t *)heap_caps_malloc((size_t)g_w * g_h * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (!s_image_buf) {
            xSemaphoreGive(s_image_mutex);
            return false;
        }
        for (size_t i = 0; i < (size_t)g_w * g_h; i++) s_image_buf[i] = 0xFFFF;
        muse_state_set_asleep(false);
    }
    const uint8_t *src = (const uint8_t *)pixels;
    for (int row = 0; row < h; row++) {
        uint16_t *dst = s_image_buf + (size_t)(y + row) * g_w + x;
        for (int i = 0; i < w; i++, src += 2) dst[i] = (uint16_t)(src[0] << 8 | src[1]);
    }
    xSemaphoreGive(s_image_mutex);
    return true;
}

extern "C" void muse_ui_image_done(void)
{
    /* E-paper shows the image whole, once it's all here. */
    if (!s_ready) return;
    char saved_path[96] = "";
    xSemaphoreTake(s_image_mutex, portMAX_DELAY);
    if (s_image_buf) {
        dither_image();
        s_image_new = s_image_bits != nullptr;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        if (s_image_bits && sticky_settings_save_push_images()) {
            sticky_push_save_image_bits(s_image_bits, g_w, g_h, (int64_t)time(NULL),
                                        saved_path, sizeof(saved_path));
        }
#endif
    }
    xSemaphoreGive(s_image_mutex);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    muse_eink_record_push_image(saved_path, (int64_t)time(NULL));
#endif
    request_draw();
}

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
extern "C" bool muse_eink_show_saved_g4(const char *path)
{
    if (!s_ready || !path || !path[0]) return false;
    uint8_t *bits = nullptr;
    int w = 0, h = 0;
    if (!sticky_push_load_image_bits(path, &bits, &w, &h) || w != g_w || h != g_h) {
        if (bits) heap_caps_free(bits);
        return false;
    }
    xSemaphoreTake(s_image_mutex, portMAX_DELAY);
    heap_caps_free(s_image_bits);
    s_image_bits = bits;
    s_image_new = true;
    xSemaphoreGive(s_image_mutex);
    muse_state_set_asleep(false);
    request_draw();
    return true;
}
#endif

extern "C" void muse_ui_image_hide(void)
{
    if (s_ready) image_hide();
}

extern "C" void muse_ui_camera_hint(bool visible)
{
    (void)visible;   /* the Watcher's camera only */
}

extern "C" void muse_ui_request_snapshot(void)
{
    muse_console_write("\nSNAP OFF\n", 10);   /* so snap.py can say why */
}

/* The button menu is for boards without touch; FreeInk boards have Settings. */
namespace muse_eink {
const char *sticky_sleep_block_reason(void)
{
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    muse_power_t pw = muse_state_power();
    if (pw.usb) return "USB 已連接";
    if (muse_settings_sleep_s() == 0) return "待機設為永不";
    if (sticky_get_ds_mode() == 1) return "深眠模式已停用";
    if (taurus_chat_has_active_push()) return "推播卡開啟中";
    if (s_settings || toolbox_is_open() || games_is_open() || stocks_is_open() || ha_is_open() || tuner_is_open() ||
        weather_is_open() || notes_is_open() || pomodoro_is_open() || calendar_is_open() ||
        taurus_chat_is_open()) {
        return "工具頁開啟中";
    }
    return "允許進深眠";
#else
    return "";
#endif
}
}

extern "C" void muse_menu_key(muse_menu_key_t key)
{
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (s_pocket_lock) {
        muse_eink_set_pocket_lock(false);
        return;
    }
    if (s_settings) {
        if (key == MUSE_MENU_UP) settings_handle_key(true);
        else if (key == MUSE_MENU_DOWN) settings_handle_key(false);
        return;
    }
    if (toolbox_is_open()) {
        if (key == MUSE_MENU_UP) toolbox_handle_key(true);
        else if (key == MUSE_MENU_DOWN) toolbox_handle_key(false);
        return;
    }
    if (s_image_shown) {
        if (key == MUSE_MENU_UP) {
            xSemaphoreTake(s_image_mutex, portMAX_DELAY);
            bool pinned = s_image_bits && sticky_push_pin_wallpaper_bits(s_image_bits, g_w, g_h, (int64_t)time(NULL));
            xSemaphoreGive(s_image_mutex);
            if (pinned) sticky_buzzer_beep_async(60);
            image_hide();
            request_draw();
        } else if (key == MUSE_MENU_DOWN) {
            image_hide();
            request_draw();
        }
        return;
    }
    if (taurus_chat_is_open()) {
        if (key == MUSE_MENU_UP) taurus_chat_handle_key(true);
        else if (key == MUSE_MENU_DOWN) taurus_chat_handle_key(false);
        return;
    }
    if (key == MUSE_MENU_UP) {
        taurus_chat_open_reader();
    } else if (key == MUSE_MENU_DOWN && sticky_push_has_wallpaper()) {
        muse_eink_show_saved_g4("/storage/sleep_art/sleep_art.g4");
    }
#else
    (void)key;
#endif
}

extern "C" bool muse_menu_is_open(void)
{
    return false;
}


#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
RTC_DATA_ATTR static uint32_t s_ds_push_elapsed_min = 0;
RTC_DATA_ATTR static uint32_t s_ds_refresh_fail_count = 0;

extern "C" bool muse_eink_sticky_ds_clock_boot_check(void)
{
    if (!sticky_ds_clock_is_timer_wake()) {
        s_ds_push_elapsed_min = 0;
        sticky_ds_clock_clear();
        return false;
    }

    int16_t off_min = 480;
    bool is_24h = true;
    uint16_t ticks = 0;
    sticky_clock_snap_t prev{};
    sticky_ds_clock_get_state(&off_min, &is_24h, &ticks, &prev);

    /* Read PCF8563 UTC + SHT40 temp/humidity + BQ27220 battery % on I2C1 */
    sticky_sensor_bus_ensure();
    time_t utc = 0;
    bool has_utc = sticky_rtc_read_utc(&utc);
    if (!has_utc) {
        utc = time(NULL);
        has_utc = (utc >= 1704067200LL);
    }
    float tc = 0.0f, rh = 0.0f;
    bool has_env = sticky_sht40_read_now(&tc, &rh);
    int wk_min = sticky_settings_wakeup_interval_min();
    if (wk_min > 0 && has_utc) {
        struct tm wk_tm{};
        time_t wk_loc = utc + (time_t)off_min * 60;
        gmtime_r(&wk_loc, &wk_tm);
        bool late_night = (wk_tm.tm_hour >= 23) || (wk_tm.tm_hour < 7);
        uint32_t step_min = late_night ? 15u : ((sticky_get_ds_clock_cadence() == 1) ? 1u : 5u);
        s_ds_push_elapsed_min += step_min;
        if (s_ds_push_elapsed_min >= (uint32_t)wk_min) {
            s_ds_push_elapsed_min = 0;
            if (sticky_get_ds_sync_mode() == 1) {
                ESP_LOGI(TAG, "ds_clock: legacy full-boot push wake-up (%d min), booting Muse", wk_min);
                sticky_ds_clock_clear();
                return false;
            }
            /* Headless silent mode (default): keep touch/BLE/audio OFF and stay on sleep calendar */
            ESP_LOGI(TAG, "ds_clock: silent headless sync interval reached (%d min); touch/BLE stay OFF", wk_min);
        }
    }
    if (sticky_ds_clock_is_holding_image()) {
        /* Preserve pushed image on bistable e-paper across RTC timer wakeups without refreshing */
        sticky_enter_deep_sleep_clock(off_min, is_24h, false, &prev, ticks, 0);
    }

    int batt_pct = -1;
    sticky_bq27220_read_pct(&batt_pct);

    sticky_clock_snap_t curr{};
    int cur_sec = 0;
    int cal_y = 0, cal_m = 0, cal_d = 0, cal_wd = 0;
    if (has_utc) {
        time_t local_t = utc + (time_t)off_min * 60;
        struct tm ltm{};
        gmtime_r(&local_t, &ltm);
        curr.valid = 1;
        curr.hour = (uint8_t)ltm.tm_hour;
        curr.min = (uint8_t)ltm.tm_min;
        curr.month = (uint8_t)(ltm.tm_mon + 1);
        curr.mday = (uint8_t)ltm.tm_mday;
        curr.wday = (uint8_t)ltm.tm_wday;
        cur_sec = ltm.tm_sec;
        cal_y = ltm.tm_year + 1900;
        cal_m = ltm.tm_mon + 1;
        cal_d = ltm.tm_mday;
        cal_wd = ltm.tm_wday;
    }
    curr.is_24h = is_24h ? 1 : 0;
    curr.temp_x10 = has_env ? (int16_t)(tc * 10.0f + (tc >= 0.0f ? 0.5f : -0.5f)) : INT16_MIN;
    curr.rh_x10 = has_env ? (int16_t)(rh * 10.0f + 0.5f) : INT16_MIN;
    curr.batt_pct = (batt_pct >= 0 && batt_pct <= 100)
                        ? (int8_t)batt_pct
                        : ((prev.batt_pct >= 0 && prev.batt_pct <= 100) ? prev.batt_pct : (int8_t)-1);

    /* Respect user cadence: 0=hourly Roman numerals (max battery), 1=daytime per-minute HH:MM */
    bool per_min = (sticky_get_ds_clock_cadence() == 1);
    bool is_night = (curr.valid && (curr.hour >= 23 || curr.hour < 7));
    bool time_changed = !prev.valid || !curr.valid ||
                        (curr.hour != prev.hour || curr.mday != prev.mday || (!is_night && per_min && curr.min != prev.min));
    bool temp_changed = (!is_night && curr.temp_x10 != INT16_MIN && prev.temp_x10 != INT16_MIN)
                            ? (abs((int)curr.temp_x10 - (int)prev.temp_x10) >= 10) : false;
    bool batt_changed = (!is_night && curr.batt_pct >= 0 && prev.batt_pct >= 0)
                            ? (abs((int)curr.batt_pct - (int)prev.batt_pct) >= 5) : false;
    if (prev.valid && !time_changed && !temp_changed && !batt_changed) {
        sticky_enter_deep_sleep_clock(off_min, is_24h, false, &prev, ticks, cur_sec);
    }

    /* Initialize display + fonts minimally (no Wi-Fi, no BLE, no audio).
     * Allow 20 ms for E-ink power rail settle after releasing deep-sleep holds. */
    vTaskDelay(pdMS_TO_TICKS(20));
    s_display.begin();
    uint8_t *fb = s_display.getFrameBuffer();
    if (!fb) {
        s_ds_refresh_fail_count++;
        ESP_LOGW(TAG, "ds_clock: getFrameBuffer NULL (fail=%lu); keeping prev snapshot to retry",
                 (unsigned long)s_ds_refresh_fail_count);
        sticky_enter_deep_sleep_clock(off_min, is_24h, false, &prev, ticks, cur_sec);
    }
    static freeink::ui::DisplayTarget ds_target(fb, s_display.getDisplayWidth(),
                                                s_display.getDisplayHeight(), s_display.getDisplayWidthBytes());
    s_target = &ds_target;
    g_w = ds_target.logicalWidth();
    g_h = ds_target.logicalHeight();
    if (!fonts_init(ds_target)) {
        s_ds_refresh_fail_count++;
        ESP_LOGW(TAG, "ds_clock: fonts_init failed (fail=%lu); keeping prev snapshot to retry",
                 (unsigned long)s_ds_refresh_fail_count);
        s_display.deepSleep();
        sticky_enter_deep_sleep_clock(off_min, is_24h, false, &prev, ticks, cur_sec);
    }

    /* Render Roman numerals (hourly mode) or HH:MM (per-minute desk clock mode) */
    bool use_partial = per_min && prev.valid && curr.valid && (curr.hour == prev.hour) && (ticks < 15);
    s_target->fill(Rect{0, 0, (int16_t)g_w, (int16_t)g_h}, Paint::solid(Color::White));
    draw_sticky_clock_header(curr, !per_min || is_night);
    calendar_draw_sleep_body(cal_y, cal_m, cal_d, cal_wd, curr.batt_pct, curr.temp_x10, curr.rh_x10);
    s_display.setCustomLUT(use_partial);
    s_display.displayBuffer(use_partial ? EInkDisplay::FAST_REFRESH : EInkDisplay::FULL_REFRESH, true);
    s_ds_refresh_fail_count = 0;
    ticks = use_partial ? (uint16_t)(ticks + 1) : 0;

    s_display.deepSleep();
    sticky_enter_deep_sleep_clock(off_min, is_24h, false, &curr, ticks, cur_sec);
    return true;
}
#endif

#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
static esp_timer_handle_t s_slideshow_timer = nullptr;
static std::atomic<bool> s_ss_pending{false};
static char s_ss_dir[128] = "/sdcard/muse/images";
static int s_ss_idx = 0;
static bool s_ss_shuffle = false;

static void slideshow_timer_cb(void *)
{
    s_ss_pending.store(true);
}

static void slideshow_run_step(void);
extern "C" bool muse_eink_slideshow_poll(void)
{
    if (!s_ss_pending.exchange(false)) return false;
    slideshow_run_step();
    return true;
}

static void slideshow_run_step(void)
{
    DIR *dp = opendir(s_ss_dir);
    if (!dp) return;
    char files[16][64];
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dp)) != nullptr && count < 16) {
        size_t len = strlen(ent->d_name);
        if (len > 3 && strcasecmp(ent->d_name + len - 3, ".g4") == 0) {
            snprintf(files[count++], sizeof(files[0]), "%.63s", ent->d_name);
        }
    }
    closedir(dp);
    if (count == 0) return;
    int pick = s_ss_shuffle ? (int)(esp_random() % (uint32_t)count) : (s_ss_idx++ % count);
    char full[196];
    snprintf(full, sizeof(full), "%.127s/%.63s", s_ss_dir, files[pick]);
    muse_eink_show_saved_g4(full);
}

extern "C" void muse_eink_force_refresh(bool full)
{
    sticky_diag_log("I", full ? "force_refresh: full" : "force_refresh: fast");
    s_need_clean = full;
    s_draw_now = true;
}

extern "C" bool muse_eink_show_local_file(const char *path, int *out_ms)
{
    int64_t t0 = esp_timer_get_time();
    char norm[192];
    if (!sticky_normalize_muse_path(path, norm, sizeof(norm), false)) return false;
    bool ok = muse_eink_show_saved_g4(norm);
    if (ok) {
        sticky_diag_log("I", "show_local_file ok");
        if (out_ms) *out_ms = (int)((esp_timer_get_time() - t0) / 1000LL);
    }
    return ok;
}

extern "C" int muse_eink_slideshow_ctrl(const char *action, const char *dir, int interval_s, bool shuffle)
{
    if (action && strcmp(action, "stop") == 0) {
        if (s_slideshow_timer) esp_timer_stop(s_slideshow_timer);
        return 0;
    }
    if (dir && dir[0]) {
        sticky_normalize_muse_path(dir, s_ss_dir, sizeof(s_ss_dir), false);
    } else {
        snprintf(s_ss_dir, sizeof(s_ss_dir), "/sdcard/muse/images");
    }
    s_ss_shuffle = shuffle;
    s_ss_idx = 0;
    if (interval_s < 10) interval_s = 60;

    DIR *dp = opendir(s_ss_dir);
    int count = 0;
    if (dp) {
        struct dirent *ent;
        while ((ent = readdir(dp)) != nullptr) {
            size_t len = strlen(ent->d_name);
            if (len > 3 && strcasecmp(ent->d_name + len - 3, ".g4") == 0) count++;
        }
        closedir(dp);
    }
    if (count == 0) return 0;

    if (!s_slideshow_timer) {
        esp_timer_create_args_t ta{};
        ta.callback = slideshow_timer_cb;
        ta.name = "sticky_ss";
        esp_timer_create(&ta, &s_slideshow_timer);
    }
    if (s_slideshow_timer) {
        esp_timer_stop(s_slideshow_timer);
        s_ss_pending.store(true);
        esp_timer_start_periodic(s_slideshow_timer, (uint64_t)interval_s * 1000000ULL);
    }
    return count;
}

extern "C" void muse_eink_clear_to_home(void)
{
    if (s_slideshow_timer) esp_timer_stop(s_slideshow_timer);
    if (s_image_shown) image_hide();
    s_pull_menu = false;
    s_pull_sleep_sub = false;
    if (s_settings) set_page(false);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (taurus_chat_is_open()) taurus_chat_close();
    if (toolbox_is_open()) toolbox_close();
    if (games_is_open()) games_close();
    if (stocks_is_open()) stocks_close();
    if (ha_is_open()) ha_close();
    if (tuner_is_open()) tuner_close();
    if (weather_is_open()) weather_close();
    if (notes_is_open()) notes_close();
    if (pomodoro_is_open()) pomodoro_close();
    if (calendar_is_open()) calendar_close();
#endif
    s_need_clean = true;
    s_draw_now = true;
}

static std::atomic<int> s_power_tier_idx{0};
extern "C" void sticky_set_power_tier_idx(int idx)
{
    if (idx >= 0 && idx < 4) s_power_tier_idx.store(idx, std::memory_order_relaxed);
}
extern "C" const char *muse_eink_power_tier_name(void)
{
    static const char *kTierNames[4] = {"Battery-Eco", "Battery-Active", "USB-CoolIdle", "USB-Burst240"};
    int idx = s_power_tier_idx.load(std::memory_order_relaxed);
    return (idx >= 0 && idx < 4) ? kTierNames[idx] : "Battery-Eco";
}

static std::atomic<int> s_batt_care_idx{0};
extern "C" void sticky_set_batt_care_idx(int idx)
{
    if (idx >= 0 && idx < 5) s_batt_care_idx.store(idx, std::memory_order_relaxed);
}
extern "C" const char *muse_eink_battery_care_label(void)
{
    static const char *kCareLabels[5] = {
        "電池供電中",
        "溫控暫停 (>=40°C)",
        "90% 養護暫停充電",
        "100% 校準充電中",
        "USB 充電中",
    };
    int idx = s_batt_care_idx.load(std::memory_order_relaxed);
    return (idx >= 0 && idx < 5) ? kCareLabels[idx] : kCareLabels[0];
}

extern "C" void muse_eink_device_find(int seconds)
{
    if (seconds <= 0 || seconds > 30) seconds = 10;
    sticky_diag_log("I", "device.find triggered");
    muse_state_set_asleep(false);
    muse_state_poke();
    int pat[] = {250, 150, 250, 150, 250, 150, 250, 150, 250};
    sticky_buzzer_play_pattern(pat, 9, 100, true);
    s_need_clean = true;
    s_draw_now = true;
}
#endif
