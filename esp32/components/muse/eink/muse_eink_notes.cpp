/* Muse Native Google-Keep-Style Sticky Notes App (v2.9.81)
 * - View 1: 2x2 Card Grid Overview (title + mode badge + text / mini-ink preview).
 * - View 2: Clean Single-Note Editor (tap title to rename, zero duplicate pencil icons,
 *           full canvas, unified bottom segmented toggle [文字|手繪] + pop-up quick tags).
 * - Live ink drawing via shared sticky_handwriting::RefreshThrottle & DirtyRect8.
 * - 100% NVS-compatible with existing sticky_note keys (t0..t3, b0..b3, m0..m3).
 */
#include "muse_eink_notes.h"
#include "muse_sticky_push.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include <atomic>
#include <ctime>
#include "taurus/sticky_handwriting.h"
#include "taurus/sticky_toolbox_kbd.h"

#include "esp_heap_caps.h"
#include "nvs.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace muse_eink {
namespace {

static constexpr const char *kNvsNs = "sticky_note";
static constexpr int kSlotCount = 4;
static constexpr int kMaxSegs = 256;
static constexpr int kStampCount = 6;

struct InkSeg {
    int16_t x0, y0, x1, y1;
    uint8_t thick;
};

static const char *const kStamps[kStampCount] = {
    "記得吃藥",
    "開會勿擾",
    "外出辦事",
    "下班採買",
    "待回電",
    "今日待辦",
};

static bool s_open = false;
static bool s_loaded = false;
static bool s_view_grid = true;
static bool s_tag_popup = false;
static int s_slot = 0;
static int s_pen_thick = 4;
static bool s_drawing = false;
static int16_t s_prev_x = 0, s_prev_y = 0;
static sticky_handwriting::RefreshThrottle s_draw_throttle;
static sticky_handwriting::DirtyRect8 s_dirty_rect;
static bool s_text_mode[kSlotCount] = {true, true, true, true};

static char s_titles[kSlotCount][48] = {
    "今日待辦",
    "開會勿擾",
    "外出辦事",
    "下班採買",
};
static char s_body_txt[kSlotCount][256] = {};
static InkSeg *s_segs = nullptr;
static int s_seg_cnt[kSlotCount] = {0, 0, 0, 0};
static uint32_t s_rev[kSlotCount] = {0, 0, 0, 0};
static int64_t s_updated_at[kSlotCount] = {0, 0, 0, 0};
static uint8_t s_source[kSlotCount] = {0, 0, 0, 0}; /* 0=device, 1=muse */
static portMUX_TYPE s_notes_mux = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> s_dirty_remote{false};
static std::atomic<int> s_remote_open_slot{-1};

static InkSeg *ensure_segs(void)
{
    if (!s_segs) {
        s_segs = (InkSeg *)heap_caps_calloc((size_t)(kSlotCount * kMaxSegs), sizeof(InkSeg),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_segs) {
            s_segs = (InkSeg *)calloc((size_t)(kSlotCount * kMaxSegs), sizeof(InkSeg));
        }
    }
    return s_segs;
}

struct NotesLayout {
    bool is_land;
    int W, H;
    int header_h;
    int bar_h;
    int bar_y;
    int cv_top, cv_bot;
    int grid_pad;
    int grid_gap;
    int card_w, card_h;
    int popup_y, popup_h;
};

static NotesLayout compute_layout(int W, int H)
{
    NotesLayout L = {};
    L.is_land = (W > H);
    L.W = W;
    L.H = H;
    L.header_h = L.is_land ? 52 : 62;
    L.bar_h = L.is_land ? 48 : 58;
    L.bar_y = H - L.bar_h;
    L.cv_top = L.header_h + 6;
    L.cv_bot = L.bar_y - 6;
    L.grid_pad = L.is_land ? 16 : 14;
    L.grid_gap = L.is_land ? 12 : 12;
    const int avail_h = (L.bar_y - L.header_h) - 2 * L.grid_pad - L.grid_gap;
    L.card_w = (W - 2 * L.grid_pad - L.grid_gap) / 2;
    L.card_h = std::max(80, avail_h / 2);
    L.popup_h = L.is_land ? 132 : 164;
    L.popup_y = L.bar_y - L.popup_h - 6;
    return L;
}

static void copy_utf8_safe(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src || !src[0]) return;
    size_t slen = strlen(src);
    size_t n = (slen < cap - 1) ? slen : (cap - 1);
    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
        n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void load_nvs(void)
{
    if (s_loaded) return;
    s_loaded = true;
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &nh) != ESP_OK) return;
    for (int i = 0; i < kSlotCount; ++i) {
        char key[12];
        char tmp_title[sizeof(s_titles[i])] = {};
        snprintf(key, sizeof(key), "t%d", i);
        size_t len = sizeof(tmp_title);
        if (nvs_get_str(nh, key, tmp_title, &len) == ESP_OK && tmp_title[0]) {
            copy_utf8_safe(s_titles[i], sizeof(s_titles[i]), tmp_title);
        }

        snprintf(key, sizeof(key), "b%d", i);
        size_t blen = sizeof(s_body_txt[i]);
        if (nvs_get_str(nh, key, s_body_txt[i], &blen) == ESP_OK) {
            s_body_txt[i][sizeof(s_body_txt[i]) - 1] = '\0';
            if (s_body_txt[i][0]) s_text_mode[i] = true;
        } else {
            s_body_txt[i][0] = '\0';
        }
        snprintf(key, sizeof(key), "m%d", i);
        uint8_t tm = 1;
        if (nvs_get_u8(nh, key, &tm) == ESP_OK) s_text_mode[i] = (tm != 0);

        snprintf(key, sizeof(key), "v%d", i);
        uint32_t rv = 0;
        if (nvs_get_u32(nh, key, &rv) == ESP_OK) s_rev[i] = rv;

        snprintf(key, sizeof(key), "u%d", i);
        int64_t ts = 0;
        if (nvs_get_i64(nh, key, &ts) == ESP_OK) s_updated_at[i] = ts;

        snprintf(key, sizeof(key), "s%d", i);
        uint8_t src = 0;
        if (nvs_get_u8(nh, key, &src) == ESP_OK) s_source[i] = src ? 1 : 0;
    }
    nvs_close(nh);
}

static int64_t notes_now_unix(void)
{
    time_t t = time(nullptr);
    return (t > 1700000000) ? (int64_t)t : 0;
}

static void save_meta_nvs_locked(nvs_handle_t nh, int idx, uint8_t src)
{
    char key[12];
    s_rev[idx] += 1;
    s_updated_at[idx] = notes_now_unix();
    s_source[idx] = src ? 1 : 0;
    snprintf(key, sizeof(key), "v%d", idx);
    nvs_set_u32(nh, key, s_rev[idx]);
    snprintf(key, sizeof(key), "u%d", idx);
    nvs_set_i64(nh, key, s_updated_at[idx]);
    snprintf(key, sizeof(key), "s%d", idx);
    nvs_set_u8(nh, key, s_source[idx]);
}

static void save_title_nvs(int idx, uint8_t src = 0)
{
    if (idx < 0 || idx >= kSlotCount) return;
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &nh) != ESP_OK) return;
    char key[12];
    snprintf(key, sizeof(key), "t%d", idx);
    nvs_set_str(nh, key, s_titles[idx]);
    save_meta_nvs_locked(nh, idx, src);
    nvs_commit(nh);
    nvs_close(nh);
}

static void save_body_nvs(int idx, uint8_t src = 0)
{
    if (idx < 0 || idx >= kSlotCount) return;
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &nh) != ESP_OK) return;
    char key[12];
    snprintf(key, sizeof(key), "b%d", idx);
    nvs_set_str(nh, key, s_body_txt[idx]);
    snprintf(key, sizeof(key), "m%d", idx);
    nvs_set_u8(nh, key, s_text_mode[idx] ? 1 : 0);
    save_meta_nvs_locked(nh, idx, src);
    nvs_commit(nh);
    nvs_close(nh);
}

static void on_title_confirmed(const char *text, void *ctx)
{
    int idx = (int)(intptr_t)ctx;
    if (idx >= 0 && idx < kSlotCount && text && text[0]) {
        copy_utf8_safe(s_titles[idx], sizeof(s_titles[idx]), text);
        save_title_nvs(idx);
    }
}

static void on_body_confirmed(const char *text, void *ctx)
{
    int idx = (int)(intptr_t)ctx;
    if (idx >= 0 && idx < kSlotCount) {
        copy_utf8_safe(s_body_txt[idx], sizeof(s_body_txt[idx]), text ? text : "");
        s_text_mode[idx] = true;
        save_body_nvs(idx);
    }
}

static void fit_utf8_title(const char *src, char *dst, size_t cap, int max_w, int font_id)
{
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src || !src[0]) return;
    copy_utf8_safe(dst, cap, src);
    if (text_width(font_id, dst) <= max_w) return;
    size_t copy_len = strlen(dst);
    while (copy_len > 0) {
        copy_len--;
        while (copy_len > 0 && ((unsigned char)dst[copy_len] & 0xC0) == 0x80) {
            copy_len--;
        }
        dst[copy_len] = '\0';
        char probe[64];
        size_t max_prefix = (cap > 4 && cap - 4 < 47) ? (cap - 4) : 47;
        snprintf(probe, sizeof(probe), "%.*s...", (int)max_prefix, dst);
        if (text_width(font_id, probe) <= max_w || copy_len == 0) {
            copy_utf8_safe(dst, cap, probe);
            return;
        }
    }
}

static void draw_seg(freeink::ui::DisplayTarget *t, const InkSeg &s)
{
    const int dx = s.x1 - s.x0, dy = s.y1 - s.y0;
    const int steps = std::max(std::abs(dx), std::abs(dy));
    const int r = std::max(2, (int)s.thick);
    if (steps <= 0) {
        t->fill(Rect{(int16_t)(s.x0 - r / 2), (int16_t)(s.y0 - r / 2),
                     (int16_t)r, (int16_t)r}, Paint::solid(Color::Black), (uint8_t)(r / 2));
        return;
    }
    for (int i = 0; i <= steps; ++i) {
        const int x = s.x0 + dx * i / steps;
        const int y = s.y0 + dy * i / steps;
        t->fill(Rect{(int16_t)(x - r / 2), (int16_t)(y - r / 2),
                     (int16_t)r, (int16_t)r}, Paint::solid(Color::Black), (uint8_t)(r / 2));
    }
}

static void draw_mini_ink(freeink::ui::DisplayTarget *t, int slot, const NotesLayout &L,
                          int px, int py, int pw, int ph)
{
    if (!s_segs || s_seg_cnt[slot] <= 0 || L.W <= 0 || L.cv_bot <= L.cv_top) return;
    const int base = slot * kMaxSegs;
    const int src_h = std::max(1, L.cv_bot - L.cv_top);
    for (int i = 0; i < s_seg_cnt[slot]; ++i) {
        const InkSeg &sg = s_segs[base + i];
        int mx0 = px + (sg.x0 * pw) / L.W;
        int my0 = py + ((sg.y0 - L.cv_top) * ph) / src_h;
        int mx1 = px + (sg.x1 * pw) / L.W;
        int my1 = py + ((sg.y1 - L.cv_top) * ph) / src_h;
        mx0 = std::clamp(mx0, px + 2, px + pw - 3);
        mx1 = std::clamp(mx1, px + 2, px + pw - 3);
        my0 = std::clamp(my0, py + 2, py + ph - 3);
        my1 = std::clamp(my1, py + 2, py + ph - 3);
        InkSeg ms{(int16_t)mx0, (int16_t)my0, (int16_t)mx1, (int16_t)my1, 2};
        draw_seg(t, ms);
    }
}

static void draw_grid_view(freeink::ui::DisplayTarget *t, const NotesLayout &L)
{
    const Paint ink = Paint::solid(Color::Black);
    const Paint white = Paint::solid(Color::White);
    const int W = L.W;

    /* Header */
    toolbox_kbd::draw_vec_back(t, 16, L.header_h / 2, Color::Black);
    draw_text_centered(W / 2, (L.header_h - 28) / 2, FONT_M28, "便利貼");
    t->fill(Rect{0, (int16_t)(L.header_h - 2), (int16_t)W, 2}, ink);

    /* 2x2 Google-Keep-style overview cards */
    for (int i = 0; i < kSlotCount; ++i) {
        const int col = i % 2;
        const int row = i / 2;
        const int cx = L.grid_pad + col * (L.card_w + L.grid_gap);
        const int cy = L.header_h + L.grid_pad + row * (L.card_h + L.grid_gap);
        const int cw = L.card_w;
        const int ch = L.card_h;

        t->fill(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, white, 10);
        t->stroke(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, ink, 2, 10);

        /* Card header: title + mode badge */
        const char *mode_tag = s_text_mode[i] ? "文字" : "手繪";
        const int lh16 = line_height(FONT_M16);
        const int badge_h = std::max(26, lh16 + 6);
        const int badge_w = 54;
        const int badge_x = cx + cw - badge_w - 10;
        const int badge_y = cy + 9;
        t->stroke(Rect{(int16_t)badge_x, (int16_t)badge_y, (int16_t)badge_w, (int16_t)badge_h}, ink, 1, 6);
        draw_text_centered(badge_x + badge_w / 2, badge_y + (badge_h - lh16) / 2, FONT_M16, mode_tag);

        char card_title[48];
        fit_utf8_title(s_titles[i], card_title, sizeof(card_title), cw - badge_w - 30, FONT_M20);
        draw_text(cx + 12, cy + 12, FONT_M20, card_title);
        t->fill(Rect{(int16_t)(cx + 10), (int16_t)(cy + 44), (int16_t)(cw - 20), 1}, ink);

        /* Card content preview */
        const int px = cx + 12;
        const int py = cy + 52;
        const int pw = cw - 24;
        const int ph = ch - 62;
        if (s_text_mode[i]) {
            if (s_body_txt[i][0]) {
                draw_wrapped(px, py, pw, FONT_M16, s_body_txt[i],
                             std::max(1, ph / 24), 24, false, Color::Black);
            } else {
                draw_text_centered(cx + cw / 2, py + ph / 2 - 10, FONT_M16, "空白  點此輸入");
            }
        } else {
            if (s_segs && s_seg_cnt[i] > 0) {
                draw_mini_ink(t, i, L, px, py, pw, ph);
            } else {
                draw_text_centered(cx + cw / 2, py + ph / 2 - 10, FONT_M16, "空白  點此手繪");
            }
        }
    }

    /* Clean bottom tip bar */
    t->fill(Rect{0, (int16_t)L.bar_y, (int16_t)W, 2}, ink);
    draw_text_centered(W / 2, L.bar_y + (L.bar_h - line_height(FONT_M16)) / 2, FONT_M16,
                       "點選卡片編輯，支援文字與即時手繪");
}

static void draw_editor_view(freeink::ui::DisplayTarget *t, const NotesLayout &L)
{
    const Paint ink = Paint::solid(Color::Black);
    const Paint white = Paint::solid(Color::White);
    const int W = L.W;

    /* Clean single-line header: [←]  Title (tap to rename)  [清除] */
    toolbox_kbd::draw_vec_back(t, 16, L.header_h / 2, Color::Black);
    char disp_title[48];
    fit_utf8_title(s_titles[s_slot], disp_title, sizeof(disp_title), W - 156, FONT_M28);
    draw_text_centered(W / 2 - 8, (L.header_h - 28) / 2, FONT_M28, disp_title);
    const int lh16_ed = line_height(FONT_M16);
    const int clr_h = std::max(34, lh16_ed + 10);
    const int clr_y = (L.header_h - clr_h) / 2;
    t->stroke(Rect{(int16_t)(W - 76), (int16_t)clr_y, 64, (int16_t)clr_h}, ink, 1, 6);
    draw_text_centered(W - 44, clr_y + (clr_h - lh16_ed) / 2, FONT_M16, "清除");
    t->fill(Rect{0, (int16_t)(L.header_h - 2), (int16_t)W, 2}, ink);

    /* Main spacious canvas (~78% height) */
    const int cv_top = L.cv_top;
    const int cv_bot = L.cv_bot;
    if (s_text_mode[s_slot]) {
        if (s_body_txt[s_slot][0]) {
            draw_wrapped(22, cv_top + 12, W - 44, FONT_M28, s_body_txt[s_slot],
                         std::max(1, (cv_bot - cv_top - 24) / 38), 38, false, Color::Black);
        } else {
            draw_text_centered(W / 2, (cv_top + cv_bot) / 2 - 12, FONT_M20,
                               "點擊此處輸入內容");
        }
    } else {
        if (s_seg_cnt[s_slot] == 0) {
            draw_text_centered(W / 2, (cv_top + cv_bot) / 2 - 12, FONT_M20,
                               "在此處以手指繪圖或寫字");
        } else {
            if (s_segs) {
                const int base = s_slot * kMaxSegs;
                for (int i = 0; i < s_seg_cnt[s_slot]; ++i) {
                    draw_seg(t, s_segs[base + i]);
                }
            }
            char cnt_buf[24];
            snprintf(cnt_buf, sizeof(cnt_buf), "%d/%d", s_seg_cnt[s_slot], kMaxSegs);
            draw_text(W - 76, cv_bot - 22, FONT_M16, cnt_buf);
            if (s_seg_cnt[s_slot] >= kMaxSegs) {
                draw_text(18, cv_top + 6, FONT_M16, "已達筆劃上限，請點右上清除");
            }
        }
    }

    /* Unified bottom toolbar: [ 文字 | 手繪 ]  ...  ([細/粗])  [標籤 ▾] */
    t->fill(Rect{0, (int16_t)L.bar_y, (int16_t)W, (int16_t)L.bar_h}, white);
    t->fill(Rect{0, (int16_t)L.bar_y, (int16_t)W, 2}, ink);

    const int seg_y = L.bar_y + 9;
    const int seg_h = L.bar_h - 18;
    const int seg_w = 148;
    const int seg_x = 14;
    const int half = seg_w / 2;
    t->stroke(Rect{(int16_t)seg_x, (int16_t)seg_y, (int16_t)seg_w, (int16_t)seg_h}, ink, 2, 8);
    const int pill_ty = seg_y + (seg_h - lh16_ed) / 2;
    if (s_text_mode[s_slot]) {
        t->fill(Rect{(int16_t)seg_x, (int16_t)seg_y, (int16_t)half, (int16_t)seg_h}, ink, 8);
        draw_text_centered(seg_x + half / 2, pill_ty, FONT_M16, "文字", Color::White);
        draw_text_centered(seg_x + half + half / 2, pill_ty, FONT_M16, "手繪", Color::Black);
    } else {
        t->fill(Rect{(int16_t)(seg_x + half), (int16_t)seg_y, (int16_t)half, (int16_t)seg_h}, ink, 8);
        draw_text_centered(seg_x + half / 2, pill_ty, FONT_M16, "文字", Color::Black);
        draw_text_centered(seg_x + half + half / 2, pill_ty, FONT_M16, "手繪", Color::White);
    }

    const int tag_w = 96;
    const int tag_x = W - tag_w - 14;
    if (s_tag_popup) {
        t->fill(Rect{(int16_t)tag_x, (int16_t)seg_y, (int16_t)tag_w, (int16_t)seg_h}, ink, 8);
        draw_text_centered(tag_x + tag_w / 2, pill_ty, FONT_M16, "標籤 ▴", Color::White);
    } else {
        t->stroke(Rect{(int16_t)tag_x, (int16_t)seg_y, (int16_t)tag_w, (int16_t)seg_h}, ink, 2, 8);
        draw_text_centered(tag_x + tag_w / 2, pill_ty, FONT_M16, "標籤 ▾", Color::Black);
    }

    if (!s_text_mode[s_slot]) {
        const int pen_w = 88;
        const int pen_x = tag_x - pen_w - 10;
        t->stroke(Rect{(int16_t)pen_x, (int16_t)seg_y, (int16_t)pen_w, (int16_t)seg_h}, ink, 2, 8);
        draw_text_centered(pen_x + pen_w / 2, pill_ty, FONT_M16,
                           s_pen_thick > 4 ? "● 粗筆" : "○ 細筆", Color::Black);
    }

    /* Pop-up quick tag sheet (only when opened!) */
    if (s_tag_popup) {
        const int px = 14;
        const int pw = W - 28;
        const int py = L.popup_y;
        const int ph = L.popup_h;
        t->fill(Rect{(int16_t)px, (int16_t)py, (int16_t)pw, (int16_t)ph}, white, 10);
        t->stroke(Rect{(int16_t)px, (int16_t)py, (int16_t)pw, (int16_t)ph}, ink, 2, 10);
        const int cols = 3, rows = 2;
        const int cw = pw / cols;
        const int ch = ph / rows;
        for (int i = 0; i < kStampCount; ++i) {
            const int c = i % cols, r = i / cols;
            const int bx = px + c * cw;
            const int by = py + r * ch;
            if (c > 0) t->fill(Rect{(int16_t)bx, (int16_t)(by + 10), 1, (int16_t)(ch - 20)}, ink);
            if (r > 0) t->fill(Rect{(int16_t)(bx + 10), (int16_t)by, (int16_t)(cw - 20), 1}, ink);
            const bool active = (strcmp(s_titles[s_slot], kStamps[i]) == 0);
            draw_text_centered(bx + cw / 2, by + (ch - 22) / 2, FONT_M20, kStamps[i]);
            if (active) {
                t->fill(Rect{(int16_t)(bx + 20), (int16_t)(by + ch - 12), (int16_t)(cw - 40), 3}, ink);
            }
        }
    }
}

}  // namespace

void notes_open(void)
{
    load_nvs();
    s_open = true;
    s_view_grid = true;
    s_tag_popup = false;
    s_drawing = false;
    navigation_changed();
    request_draw();
}

void notes_close(void)
{
    if (toolbox_kbd::modal().isOpen()) toolbox_kbd::modal().close(true);
    s_open = false;
    s_tag_popup = false;
    s_drawing = false;
    navigation_changed();
    request_draw();
}

bool notes_is_open(void) { return s_open; }

bool notes_in_handwriting(void)
{
    return s_open && !s_view_grid && !s_tag_popup &&
           !toolbox_kbd::modal().isOpen() && !s_text_mode[s_slot];
}

void notes_screen(Screen &screen)
{
    (void)screen;
    auto *t = target();
    if (!t) return;
    const int W = g_w, H = g_h;
    if (toolbox_kbd::modal().isOpen()) {
        toolbox_kbd::modal().draw(t, W, H);
        return;
    }

    const NotesLayout L = compute_layout(W, H);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));
    if (s_view_grid) {
        draw_grid_view(t, L);
    } else {
        draw_editor_view(t, L);
    }
}

bool notes_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (toolbox_kbd::modal().isOpen()) {
        return toolbox_kbd::modal().touch(x, y, down, is_move, now_us);
    }

    const NotesLayout L = compute_layout(g_w, g_h);
    const int W = L.W;

    if (!down) {
        if (s_drawing) {
            s_drawing = false;
            request_draw();
        }
        return true;
    }

    /* VIEW 1: 2x2 Card Grid Overview */
    if (s_view_grid) {
        if (is_move) return true;
        if (y <= L.header_h && toolbox_kbd::hit_header_back(x, y, L.header_h)) {
            notes_close();
            return true;
        }
        for (int i = 0; i < kSlotCount; ++i) {
            const int col = i % 2, row = i / 2;
            const int cx = L.grid_pad + col * (L.card_w + L.grid_gap);
            const int cy = L.header_h + L.grid_pad + row * (L.card_h + L.grid_gap);
            if (x >= cx && x <= cx + L.card_w && y >= cy && y <= cy + L.card_h) {
                s_slot = i;
                s_view_grid = false;
                s_tag_popup = false;
                s_drawing = false;
                request_draw();
                return true;
            }
        }
        return true;
    }

    /* VIEW 2: Pop-up Quick Tags handling */
    if (s_tag_popup && !is_move) {
        const int px = 14, pw = W - 28;
        if (x >= px && x <= px + pw && y >= L.popup_y && y <= L.popup_y + L.popup_h) {
            const int cols = 3, rows = 2;
            const int c = std::clamp(((x - px) * cols) / pw, 0, cols - 1);
            const int r = std::clamp(((y - L.popup_y) * rows) / L.popup_h, 0, rows - 1);
            const int idx = r * cols + c;
            if (idx >= 0 && idx < kStampCount) {
                copy_utf8_safe(s_titles[s_slot], sizeof(s_titles[s_slot]), kStamps[idx]);
                save_title_nvs(s_slot);
            }
            s_tag_popup = false;
            request_draw();
            return true;
        }
        s_tag_popup = false;
        request_draw();
        return true;
    }

    /* VIEW 2: Main Canvas (Text tap OR Live Ink draw) */
    if (y >= L.cv_top && y <= L.cv_bot && x >= 10 && x <= W - 10) {
        if (s_text_mode[s_slot]) {
            if (!is_move) {
                toolbox_kbd::modal().open("編輯便條內容", s_body_txt[s_slot], 240,
                                          sticky_keyboard::Layer::Zhuyin, nullptr, 0,
                                          on_body_confirmed, (void *)(intptr_t)s_slot);
            }
            return true;
        }
        const uint32_t now_ms = static_cast<uint32_t>(now_us / 1000LL);
        const uint8_t eff_thick = static_cast<uint8_t>(s_pen_thick < 2 ? 2 : s_pen_thick);
        if (!is_move) {
            s_drawing = true;
            s_prev_x = x;
            s_prev_y = y;
            s_draw_throttle.reset(now_ms);
            s_dirty_rect.reset();
            s_dirty_rect.includePoint(x, y, static_cast<int16_t>(eff_thick + 2));
            InkSeg *segs = ensure_segs();
            if (segs && s_seg_cnt[s_slot] < kMaxSegs) {
                segs[s_slot * kMaxSegs + s_seg_cnt[s_slot]++] = InkSeg{x, y, x, y, eff_thick};
            }
            request_draw();
        } else if (s_drawing) {
            const int dist2 = (x - s_prev_x) * (x - s_prev_x) + (y - s_prev_y) * (y - s_prev_y);
            InkSeg *segs = ensure_segs();
            if (segs && dist2 >= 9 && s_seg_cnt[s_slot] < kMaxSegs) {
                segs[s_slot * kMaxSegs + s_seg_cnt[s_slot]++] = InkSeg{s_prev_x, s_prev_y, x, y, eff_thick};
                s_dirty_rect.includeSegment(s_prev_x, s_prev_y, x, y, static_cast<int16_t>(eff_thick + 2));
                s_dirty_rect.align8(static_cast<int16_t>(g_w), static_cast<int16_t>(g_h));
                s_prev_x = x;
                s_prev_y = y;
                if (s_draw_throttle.shouldRedraw(now_ms)) {
                    request_draw();
                }
            }
        }
        return true;
    }

    if (is_move) return true;

    /* VIEW 2: Header taps ([←] Back to grid, Title rename, [清除]) */
    if (y <= L.header_h) {
        if (toolbox_kbd::hit_header_back(x, y, L.header_h)) {
            s_view_grid = true;
            s_tag_popup = false;
            s_drawing = false;
            request_draw();
            return true;
        }
        if (x >= W - 82) {
            if (s_text_mode[s_slot]) {
                s_body_txt[s_slot][0] = '\0';
                save_body_nvs(s_slot);
            } else {
                s_seg_cnt[s_slot] = 0;
            }
            request_draw();
            return true;
        }
        /* Direct tap on centered title to rename (no redundant pencil icon) */
        toolbox_kbd::modal().open("修改便條標題", s_titles[s_slot], 20,
                                  sticky_keyboard::Layer::Zhuyin, kStamps, kStampCount,
                                  on_title_confirmed, (void *)(intptr_t)s_slot);
        return true;
    }

    /* VIEW 2: Bottom toolbar taps ([文字|手繪], [細/粗], [標籤 ▾]) */
    if (y >= L.bar_y) {
        const int seg_x = 14, seg_w = 148, half = seg_w / 2;
        if (x >= seg_x && x <= seg_x + seg_w) {
            const bool want_text = (x < seg_x + half);
            if (s_text_mode[s_slot] != want_text) {
                s_text_mode[s_slot] = want_text;
                s_drawing = false;
                save_body_nvs(s_slot);
                request_draw();
            }
            return true;
        }
        const int tag_w = 96, tag_x = W - tag_w - 14;
        if (x >= tag_x && x <= tag_x + tag_w) {
            s_tag_popup = !s_tag_popup;
            request_draw();
            return true;
        }
        if (!s_text_mode[s_slot]) {
            const int pen_w = 88, pen_x = tag_x - pen_w - 10;
            if (x >= pen_x && x <= pen_x + pen_w) {
                s_pen_thick = (s_pen_thick > 4) ? 3 : 6;
                request_draw();
                return true;
            }
        }
        return true;
    }

    return true;
}

bool notes_tick(void)
{
    int open_slot = s_remote_open_slot.exchange(-1);
    bool dirty = s_dirty_remote.exchange(false);
    if (open_slot >= 0 && open_slot < kSlotCount) {
        s_slot = open_slot;
        s_view_grid = false;
        s_tag_popup = false;
        dirty = true;
    }
    return dirty;
}

}  // namespace muse_eink

namespace {

using namespace muse_eink;

static bool apply_line_delete(const char *src, int line_1based, char *dst, size_t cap)
{
    if (!dst || cap == 0 || !src || line_1based < 1) return false;
    dst[0] = '\0';
    size_t out_len = 0;
    int cur_line = 1;
    bool removed = false;
    const char *p = src;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t seg_len = eol ? (size_t)(eol - p) : strlen(p);
        if (cur_line == line_1based) {
            removed = true;
        } else {
            if (out_len > 0 && out_len + 1 < cap) {
                dst[out_len++] = '\n';
            }
            size_t avail = (out_len < cap) ? (cap - 1 - out_len) : 0;
            size_t cpy = std::min(seg_len, avail);
            if (cpy > 0) {
                memcpy(dst + out_len, p, cpy);
                out_len += cpy;
            }
        }
        cur_line++;
        if (!eol) break;
        p = eol + 1;
    }
    dst[out_len] = '\0';
    return removed;
}

static bool apply_line_toggle(const char *src, int line_1based, char *dst, size_t cap, bool *out_trunc)
{
    if (out_trunc) *out_trunc = false;
    if (!dst || cap == 0 || !src || line_1based < 1) return false;
    dst[0] = '\0';
    size_t out_len = 0;
    int cur_line = 1;
    bool matched = false;
    const char *p = src;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t seg_len = eol ? (size_t)(eol - p) : strlen(p);
        char line_buf[280];
        size_t copy_n = std::min(seg_len, sizeof(line_buf) - 1);
        memcpy(line_buf, p, copy_n);
        line_buf[copy_n] = '\0';

        const char *write_ptr = line_buf;
        char toggled_buf[288];
        if (cur_line == line_1based) {
            matched = true;
            if (strncmp(line_buf, "- [ ] ", 6) == 0) {
                snprintf(toggled_buf, sizeof(toggled_buf), "- [x] %s", line_buf + 6);
                write_ptr = toggled_buf;
            } else if (strncmp(line_buf, "- [x] ", 6) == 0 || strncmp(line_buf, "- [X] ", 6) == 0) {
                snprintf(toggled_buf, sizeof(toggled_buf), "- [ ] %s", line_buf + 6);
                write_ptr = toggled_buf;
            } else if (strncmp(line_buf, "[ ] ", 4) == 0) {
                snprintf(toggled_buf, sizeof(toggled_buf), "[x] %s", line_buf + 4);
                write_ptr = toggled_buf;
            } else if (strncmp(line_buf, "[x] ", 4) == 0 || strncmp(line_buf, "[X] ", 4) == 0) {
                snprintf(toggled_buf, sizeof(toggled_buf), "[ ] %s", line_buf + 4);
                write_ptr = toggled_buf;
            } else {
                snprintf(toggled_buf, sizeof(toggled_buf), "[x] %s", line_buf);
                write_ptr = toggled_buf;
            }
        }

        if (out_len > 0) {
            if (out_len + 1 < cap) dst[out_len++] = '\n';
            else if (out_trunc) *out_trunc = true;
        }
        size_t wlen = strlen(write_ptr);
        size_t avail = (out_len < cap) ? (cap - 1 - out_len) : 0;
        if (wlen > avail && out_trunc) *out_trunc = true;
        size_t cpy = std::min(wlen, avail);
        /* Keep UTF-8 boundary safe */
        while (cpy > 0 && ((unsigned char)write_ptr[cpy] & 0xC0) == 0x80) cpy--;
        if (cpy > 0) {
            memcpy(dst + out_len, write_ptr, cpy);
            out_len += cpy;
        }
        cur_line++;
        if (!eol) break;
        p = eol + 1;
    }
    dst[out_len] = '\0';
    return matched;
}

static bool copy_sanitized_utf8(const char *src, char *dst, size_t cap, bool *out_trunc)
{
    if (!dst || cap == 0) return false;
    dst[0] = '\0';
    if (out_trunc) *out_trunc = false;
    if (!src) return true;
    char clean[320];
    sticky_sanitize_utf8(src, clean, sizeof(clean));
    size_t clen = strlen(clean);
    if (clen >= cap && out_trunc) *out_trunc = true;
    copy_utf8_safe(dst, cap, clean);
    return true;
}

}  // namespace

extern "C" cJSON *muse_eink_notes_ls_json(void)
{
    load_nvs();
    cJSON *root = cJSON_CreateObject();
    if (!root) return nullptr;
    cJSON_AddBoolToObject(root, "ok", true);

    static const char *const kCols[] = {"id", "t", "m", "r", "i", "u", "s", "b"};
    cJSON *cols = cJSON_CreateArray();
    for (const char *col : kCols) {
        cJSON_AddItemToArray(cols, cJSON_CreateString(col));
    }
    cJSON_AddItemToObject(root, "c", cols);

    cJSON *rows = cJSON_CreateArray();
    for (int i = 0; i < kSlotCount; ++i) {
        char t_buf[48], b_buf[256];
        bool tm = true;
        uint32_t rv = 0;
        int64_t ts = 0;
        uint8_t src = 0;
        int segs = 0;
        portENTER_CRITICAL(&s_notes_mux);
        memcpy(t_buf, s_titles[i], sizeof(t_buf));
        memcpy(b_buf, s_body_txt[i], sizeof(b_buf));
        tm = s_text_mode[i];
        rv = s_rev[i];
        ts = s_updated_at[i];
        src = s_source[i];
        segs = s_seg_cnt[i];
        portEXIT_CRITICAL(&s_notes_mux);

        cJSON *row = cJSON_CreateArray();
        cJSON_AddItemToArray(row, cJSON_CreateNumber(i));
        cJSON_AddItemToArray(row, cJSON_CreateString(t_buf));
        cJSON_AddItemToArray(row, cJSON_CreateString(tm ? "T" : "I"));
        cJSON_AddItemToArray(row, cJSON_CreateNumber((double)rv));
        cJSON_AddItemToArray(row, cJSON_CreateNumber(segs));
        cJSON_AddItemToArray(row, cJSON_CreateNumber((double)ts));
        cJSON_AddItemToArray(row, cJSON_CreateString(src ? "M" : "D"));
        cJSON_AddItemToArray(row, cJSON_CreateString(b_buf));
        cJSON_AddItemToArray(rows, row);
    }
    cJSON_AddItemToObject(root, "r", rows);
    return root;
}

extern "C" cJSON *muse_eink_notes_get_json(int slot, const char **err_code, const char **err_msg)
{
    if (slot < 0 || slot >= kSlotCount) {
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "slot must be 0..3";
        return nullptr;
    }
    load_nvs();
    char t_buf[48], b_buf[256];
    bool tm = true;
    uint32_t rv = 0;
    int64_t ts = 0;
    uint8_t src = 0;
    int segs = 0;
    portENTER_CRITICAL(&s_notes_mux);
    memcpy(t_buf, s_titles[slot], sizeof(t_buf));
    memcpy(b_buf, s_body_txt[slot], sizeof(b_buf));
    tm = s_text_mode[slot];
    rv = s_rev[slot];
    ts = s_updated_at[slot];
    src = s_source[slot];
    segs = s_seg_cnt[slot];
    portEXIT_CRITICAL(&s_notes_mux);

    cJSON *root = cJSON_CreateObject();
    if (!root) return nullptr;
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddNumberToObject(root, "id", slot);
    cJSON_AddStringToObject(root, "t", t_buf);
    cJSON_AddStringToObject(root, "m", tm ? "T" : "I");
    cJSON_AddNumberToObject(root, "r", (double)rv);
    cJSON_AddNumberToObject(root, "i", segs);
    cJSON_AddNumberToObject(root, "u", (double)ts);
    cJSON_AddStringToObject(root, "s", src ? "M" : "D");
    cJSON_AddStringToObject(root, "b", b_buf);
    return root;
}

extern "C" cJSON *muse_eink_notes_patch_json(cJSON *params, const char **err_code, const char **err_msg)
{
    if (!params) {
        if (err_code) *err_code = "missing_param";
        if (err_msg) *err_msg = "params required";
        return nullptr;
    }
    cJSON *id_j = cJSON_GetObjectItem(params, "id");
    if (!cJSON_IsNumber(id_j)) id_j = cJSON_GetObjectItem(params, "slot");
    if (!cJSON_IsNumber(id_j) || id_j->valueint < 0 || id_j->valueint >= kSlotCount) {
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "id must be 0..3";
        return nullptr;
    }
    const int id = id_j->valueint;

    cJSON *op_j = cJSON_GetObjectItem(params, "op");
    const char *op = (cJSON_IsString(op_j) && op_j->valuestring) ? op_j->valuestring : "set";
    cJSON *force_j = cJSON_GetObjectItem(params, "force");
    const bool force = cJSON_IsBool(force_j) && cJSON_IsTrue(force_j);
    cJSON *open_j = cJSON_GetObjectItem(params, "open");
    const bool open_after = cJSON_IsBool(open_j) && cJSON_IsTrue(open_j);

    cJSON *rev_j = cJSON_GetObjectItem(params, "r");
    if (!cJSON_IsNumber(rev_j)) rev_j = cJSON_GetObjectItem(params, "expected_rev");

    load_nvs();

    /* Snapshot current state under lock */
    char cur_title[48], cur_body[256];
    bool cur_tm = true;
    uint32_t cur_rev = 0;
    int cur_segs = 0;
    portENTER_CRITICAL(&s_notes_mux);
    memcpy(cur_title, s_titles[id], sizeof(cur_title));
    memcpy(cur_body, s_body_txt[id], sizeof(cur_body));
    cur_tm = s_text_mode[id];
    cur_rev = s_rev[id];
    cur_segs = s_seg_cnt[id];
    portEXIT_CRITICAL(&s_notes_mux);

    /* Optimistic concurrency check */
    if (cJSON_IsNumber(rev_j) && (uint32_t)rev_j->valueint != cur_rev) {
        if (err_code) *err_code = "conflict";
        if (err_msg) *err_msg = "revision mismatch; call notes.get first";
        return nullptr;
    }

    bool trunc = false;
    bool changed_title = false;
    bool changed_body = false;
    char new_title[48];
    char new_body[256];
    bool new_tm = cur_tm;
    memcpy(new_title, cur_title, sizeof(new_title));
    memcpy(new_body, cur_body, sizeof(new_body));

    if (strcmp(op, "set") == 0) {
        cJSON *tj = cJSON_GetObjectItem(params, "t");
        if (!cJSON_IsString(tj)) tj = cJSON_GetObjectItem(params, "title");
        if (cJSON_IsString(tj) && tj->valuestring && tj->valuestring[0]) {
            bool t_trunc = false;
            copy_sanitized_utf8(tj->valuestring, new_title, sizeof(new_title), &t_trunc);
            if (t_trunc) trunc = true;
            changed_title = true;
        }
        cJSON *mj = cJSON_GetObjectItem(params, "m");
        if (!cJSON_IsString(mj)) mj = cJSON_GetObjectItem(params, "mode");
        if (cJSON_IsString(mj) && mj->valuestring) {
            if (strcmp(mj->valuestring, "T") == 0 || strcmp(mj->valuestring, "text") == 0) {
                if (!cur_tm && cur_segs > 0 && !force) {
                    if (err_code) *err_code = "ink_protected";
                    if (err_msg) *err_msg = "slot has ink; pass force:true to switch";
                    return nullptr;
                }
                new_tm = true;
                changed_body = true;
            } else if (strcmp(mj->valuestring, "I") == 0 || strcmp(mj->valuestring, "ink") == 0) {
                new_tm = false;
                changed_body = true;
            }
        }
        cJSON *bj = cJSON_GetObjectItem(params, "b");
        if (!cJSON_IsString(bj)) bj = cJSON_GetObjectItem(params, "body");
        if (cJSON_IsString(bj) && bj->valuestring) {
            if (!cur_tm && cur_segs > 0 && !force) {
                if (err_code) *err_code = "ink_protected";
                if (err_msg) *err_msg = "slot has ink; pass force:true to overwrite";
                return nullptr;
            }
            bool b_trunc = false;
            copy_sanitized_utf8(bj->valuestring, new_body, sizeof(new_body), &b_trunc);
            if (b_trunc) trunc = true;
            new_tm = true;
            changed_body = true;
        }
    } else if (strcmp(op, "add") == 0) {
        if (!cur_tm && cur_segs > 0 && !force) {
            if (err_code) *err_code = "ink_protected";
            if (err_msg) *err_msg = "slot has ink; pass force:true to append text";
            return nullptr;
        }
        cJSON *vj = cJSON_GetObjectItem(params, "v");
        if (!cJSON_IsString(vj)) vj = cJSON_GetObjectItem(params, "b");
        if (!cJSON_IsString(vj)) vj = cJSON_GetObjectItem(params, "text");
        if (!cJSON_IsString(vj) || !vj->valuestring || !vj->valuestring[0]) {
            if (err_code) *err_code = "missing_param";
            if (err_msg) *err_msg = "v required for add";
            return nullptr;
        }
        char add_clean[256];
        bool a_trunc = false;
        copy_sanitized_utf8(vj->valuestring, add_clean, sizeof(add_clean), &a_trunc);
        if (a_trunc) trunc = true;
        if (new_body[0]) {
            char merged[320];
            size_t mlen = snprintf(merged, sizeof(merged), "%s\n%s", new_body, add_clean);
            if (mlen >= sizeof(new_body)) trunc = true;
            copy_utf8_safe(new_body, sizeof(new_body), merged);
        } else {
            copy_utf8_safe(new_body, sizeof(new_body), add_clean);
        }
        new_tm = true;
        changed_body = true;
    } else if (strcmp(op, "del") == 0) {
        if (!cur_tm && cur_segs > 0 && !force) {
            if (err_code) *err_code = "ink_protected";
            if (err_msg) *err_msg = "slot has ink";
            return nullptr;
        }
        cJSON *lj = cJSON_GetObjectItem(params, "line");
        if (!cJSON_IsNumber(lj) || lj->valueint < 1) {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "line must be >= 1";
            return nullptr;
        }
        if (!apply_line_delete(cur_body, lj->valueint, new_body, sizeof(new_body))) {
            if (err_code) *err_code = "not_found";
            if (err_msg) *err_msg = "line out of range";
            return nullptr;
        }
        new_tm = true;
        changed_body = true;
    } else if (strcmp(op, "chk") == 0) {
        if (!cur_tm && cur_segs > 0 && !force) {
            if (err_code) *err_code = "ink_protected";
            if (err_msg) *err_msg = "slot has ink";
            return nullptr;
        }
        cJSON *lj = cJSON_GetObjectItem(params, "line");
        if (!cJSON_IsNumber(lj) || lj->valueint < 1) {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "line must be >= 1";
            return nullptr;
        }
        bool t_trunc = false;
        if (!apply_line_toggle(cur_body, lj->valueint, new_body, sizeof(new_body), &t_trunc)) {
            if (err_code) *err_code = "not_found";
            if (err_msg) *err_msg = "line out of range";
            return nullptr;
        }
        if (t_trunc) trunc = true;
        new_tm = true;
        changed_body = true;
    } else if (strcmp(op, "clr") == 0) {
        if (!cur_tm && cur_segs > 0 && !force) {
            if (err_code) *err_code = "ink_protected";
            if (err_msg) *err_msg = "slot has ink; pass force:true to clear";
            return nullptr;
        }
        new_body[0] = '\0';
        changed_body = true;
    } else {
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "op must be set|add|del|chk|clr";
        return nullptr;
    }

    uint32_t out_rev = cur_rev;
    int64_t out_ts = 0;
    if (changed_title || changed_body) {
        portENTER_CRITICAL(&s_notes_mux);
        if (changed_title) memcpy(s_titles[id], new_title, sizeof(s_titles[id]));
        if (changed_body) {
            memcpy(s_body_txt[id], new_body, sizeof(s_body_txt[id]));
            s_text_mode[id] = new_tm;
            if (strcmp(op, "clr") == 0 && (!cur_tm || force)) s_seg_cnt[id] = 0;
        }
        portEXIT_CRITICAL(&s_notes_mux);

        if (changed_title && changed_body) {
            nvs_handle_t nh = 0;
            if (nvs_open(kNvsNs, NVS_READWRITE, &nh) == ESP_OK) {
                char key[12];
                snprintf(key, sizeof(key), "t%d", id);
                nvs_set_str(nh, key, s_titles[id]);
                snprintf(key, sizeof(key), "b%d", id);
                nvs_set_str(nh, key, s_body_txt[id]);
                snprintf(key, sizeof(key), "m%d", id);
                nvs_set_u8(nh, key, s_text_mode[id] ? 1 : 0);
                save_meta_nvs_locked(nh, id, 1);
                nvs_commit(nh);
                nvs_close(nh);
            }
        } else if (changed_title) {
            save_title_nvs(id, 1);
        } else {
            save_body_nvs(id, 1);
        }
        s_dirty_remote.store(true);
    }
    if (open_after) s_remote_open_slot.store(id);

    portENTER_CRITICAL(&s_notes_mux);
    out_rev = s_rev[id];
    out_ts = s_updated_at[id];
    portEXIT_CRITICAL(&s_notes_mux);

    cJSON *res = cJSON_CreateObject();
    if (!res) return nullptr;
    cJSON_AddBoolToObject(res, "ok", true);
    cJSON_AddNumberToObject(res, "id", id);
    cJSON_AddStringToObject(res, "m", new_tm ? "T" : "I");
    cJSON_AddNumberToObject(res, "r", (double)out_rev);
    cJSON_AddNumberToObject(res, "u", (double)out_ts);
    cJSON_AddStringToObject(res, "s", "M");
    cJSON_AddBoolToObject(res, "trunc", trunc);
    cJSON_AddBoolToObject(res, "ui_dirty", s_dirty_remote.load());
    return res;
}
