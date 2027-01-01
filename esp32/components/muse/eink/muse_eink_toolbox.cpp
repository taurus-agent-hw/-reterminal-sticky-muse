/* Muse Native Minimalist 12-Grid Icon Toolbox (v2.9.16)
 * Frameless hairline grid (3x4 portrait / 4x3 landscape) with large crisp icons
 * & legible TC typography tuned for physical 4.26" 480x800 (217 PPI) e-paper.
 */
#include "muse_eink_toolbox.h"
#include "muse_eink_games.h"
#include "muse_eink_stocks.h"
#include "muse_eink_ha.h"
#include "muse_eink_tuner.h"
#include "muse_eink_quiz.h"
#include "taurus/muse_photo_clock_core.h"
#include "muse_eink_weather.h"
#include "muse_eink_notes.h"
#include "muse_eink_pomodoro.h"
#include "muse_eink_calendar.h"
#include "muse_eink_taurus_chat.h"
#include "muse_eink_priv.h"
#include "muse_gesture.h"
#include "muse_eink_otadata.h"
#include "muse_sticky_push.h"
extern "C" {
#include "sticky_env_rtc.h"
}
#include "muse_clock.h"
#include <ctime>

#include "esp_log.h"
#include "esp_flash_partitions.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_rom_crc.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace muse_eink {
namespace {

static const char *TAG = "muse.toolbox";
static bool s_open = false;
static bool s_switching_ota2 = false;
static int64_t s_switch_at_us = 0;
static char s_notice[96] = {};
static int64_t s_notice_until_us = 0;

static constexpr int kAlbumMax = 24;
static bool s_album_open = false;
static int s_album_count = 0;
static int s_album_page = 0;
static int s_album_detail = -1;
static int s_delete_confirm_idx = -1;
static int64_t s_delete_confirm_until_us = 0;
static char s_album_paths[kAlbumMax][96] = {};
static int64_t s_album_ts[kAlbumMax] = {};

static void album_reload(void)
{
    int cnt = sticky_push_list_images(s_album_paths, s_album_ts, kAlbumMax);
    s_album_count = std::clamp(cnt, 0, kAlbumMax);
    int total_pages = (s_album_count + 5) / 6;
    if (total_pages < 1) total_pages = 1;
    if (s_album_page >= total_pages) s_album_page = total_pages - 1;
    if (s_album_page < 0) s_album_page = 0;
    if (s_album_detail >= s_album_count) s_album_detail = -1;
    s_delete_confirm_idx = -1;
    s_delete_confirm_until_us = 0;
}

static void draw_g4_scaled(freeink::ui::DisplayTarget *t, const char *path, int dx, int dy, int dw, int dh)
{
    if (!t || !path || !path[0] || dw <= 0 || dh <= 0) return;
    uint8_t *bits = nullptr;
    int sw = 0, sh = 0;
    if (!sticky_push_load_image_bits(path, &bits, &sw, &sh) || !bits ||
        sw <= 0 || sh <= 0 || sw > 2048 || sh > 2048) {
        if (bits) free(bits);
        draw_text_centered(dx + dw / 2, dy + dh / 2 - 10, FONT_M16, "無法讀取");
        return;
    }
    const size_t stride = (size_t)((sw + 7) / 8);
    const size_t plane = stride * (size_t)sh;
    /* dither_image() writes LSB in plane 0 (bits) and MSB in plane 1 (bits + plane);
     * bit=1 means ink (0=Black: lsb=1,msb=1; 1=DarkGray: lsb=0,msb=1; 2=LightGray: lsb=1,msb=0; 3=White: lsb=0,msb=0). */
    const uint8_t *lsb_p = bits;
    const uint8_t *msb_p = bits + plane;
    auto sample_level = [&](int sx, int sy) -> int {
        if (sx < 0) sx = 0; else if (sx >= sw) sx = sw - 1;
        if (sy < 0) sy = 0; else if (sy >= sh) sy = sh - 1;
        const size_t byte_idx = (size_t)sy * stride + (size_t)(sx >> 3);
        const uint8_t mask = (uint8_t)(0x80u >> (sx & 7));
        const int msb = (msb_p[byte_idx] & mask) ? 1 : 0;
        const int lsb = (lsb_p[byte_idx] & mask) ? 1 : 0;
        return 3 - ((msb << 1) | lsb); /* 0:Black, 1:DarkGray, 2:LightGray, 3:White */
    };
    const bool is_thumb = (dw <= 220);
    /* P1-12: preserve image aspect ratio (sw x sh) letterboxed inside (dx, dy, dw, dh). */
    int rw = dw;
    int rh = (int)(((int64_t)dw * sh) / sw);
    if (rh > dh) {
        rh = dh;
        rw = (int)(((int64_t)dh * sw) / sh);
    }
    if (rw < 1) rw = 1;
    if (rh < 1) rh = 1;
    const int ox = dx + (dw - rw) / 2;
    const int oy = dy + (dh - rh) / 2;

    for (int y = 0; y < rh; ++y) {
        int sy0 = (int)(((int64_t)y * sh) / rh);
        int sy1 = (int)(((int64_t)(y + 1) * sh) / rh);
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > sh) sy1 = sh;
        int run_start = 0;
        int run_col = -1;
        for (int x = 0; x < rw; ++x) {
            int col = 3;
            if (!is_thumb) {
                col = sample_level((int)(((int64_t)x * sw) / rw), sy0);
            } else {
                int sx0 = (int)(((int64_t)x * sw) / rw);
                int sx1 = (int)(((int64_t)(x + 1) * sw) / rw);
                if (sx1 <= sx0) sx1 = sx0 + 1;
                if (sx1 > sw) sx1 = sw;
                int sum = 0, cnt = 0;
                const int sy_step = std::max(1, (sy1 - sy0) / 2);
                const int sx_step = std::max(1, (sx1 - sx0) / 2);
                for (int yy = sy0; yy < sy1; yy += sy_step) {
                    for (int xx = sx0; xx < sx1; xx += sx_step) {
                        sum += sample_level(xx, yy);
                        ++cnt;
                    }
                }
                col = (cnt > 0) ? ((sum + cnt / 2) / cnt) : 3;
                if (col < 0) col = 0; else if (col > 3) col = 3;
            }
            if (col != run_col) {
                if (run_col >= 0 && run_col < 3 && x > run_start) {
                    Color c = (run_col == 0) ? Color::Black :
                              (run_col == 1) ? Color::DarkGray : Color::LightGray;
                    t->fill(Rect{(int16_t)(ox + run_start), (int16_t)(oy + y),
                                 (int16_t)(x - run_start), 1}, Paint::solid(c));
                }
                run_col = col;
                run_start = x;
            }
        }
        if (run_col >= 0 && run_col < 3 && rw > run_start) {
            Color c = (run_col == 0) ? Color::Black :
                      (run_col == 1) ? Color::DarkGray : Color::LightGray;
            t->fill(Rect{(int16_t)(ox + run_start), (int16_t)(oy + y),
                         (int16_t)(rw - run_start), 1}, Paint::solid(c));
        }
    }
    free(bits);
}

static void format_short_ts(int64_t ts, int idx, char *out, size_t cap)
{
    if (ts > 1700000000LL) {
        int64_t ums = 0;
        int16_t off_min = 480;
        uint8_t fl = 0;
        muse_clock_get(&ums, &off_min, &fl);
        time_t tt = (time_t)ts + (time_t)off_min * 60;
        struct tm tm_val{};
        gmtime_r(&tt, &tm_val);
        snprintf(out, cap, "%02d/%02d %02d:%02d",
                 tm_val.tm_mon + 1, tm_val.tm_mday, tm_val.tm_hour, tm_val.tm_min);
    } else {
        snprintf(out, cap, "圖片 #%d", idx + 1);
    }
}

static constexpr int kAppCount = 12;
static constexpr int kGridSlots = 12;
static constexpr int kTotalPages = (kAppCount + kGridSlots - 1) / kGridSlots;

struct AppTile {
    const char *label;
    bool is_cross_os;
};

static constexpr AppTile kApps[kAppCount] = {
    {"遊戲",   false},
    {"股市", false},
    {"電子書", true},
    {"天氣",   false},
    {"便利貼", false},
    {"番茄鐘", false},
    {"行事曆", false},
    {"推圖相簿", false},
    {"設定",   false},
    {"家電",   false},
    {"吉他調音", false},
    {"測驗",   false},
};

static int s_page = 0;
static muse_eink_gesture::GestureRecognizer s_gesture{};

using muse_eink::write_otadata_direct;

static bool ota2_is_valid_app(void)
{
    const esp_partition_t *ota2 = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    if (!ota2) return false;
    esp_app_desc_t desc{};
    if (esp_ota_get_partition_description(ota2, &desc) == ESP_OK &&
        desc.magic_word == ESP_APP_DESC_MAGIC_WORD) {
        return true;
    }
    /* P0-9: require valid ESP_APP_DESC_MAGIC_WORD, reject bare 0xE9 */
    return false;
}

static void launch_crossplay_ota2(void)
{
    if (!ota2_is_valid_app()) {
        ESP_LOGW(TAG, "ota_1 does not contain a valid CrossPlay image");
        snprintf(s_notice, sizeof(s_notice), "ota_1 未燒錄電子書，請選 [2] 雙系統升級");
        s_notice_until_us = esp_timer_get_time() + 4000000LL;
        request_draw();
        return;
    }
    s_switching_ota2 = true;
    s_switch_at_us = esp_timer_get_time() + 260000LL;
    request_draw();
}

static void draw_circle_outline(freeink::ui::DisplayTarget *t, int cx, int cy, int r, int thick)
{
    if (!t || r <= 0 || thick <= 0) return;
    const Paint ink = Paint::solid(Color::Black);
    const int ro = r + thick / 2;
    const int ri = (ro > thick) ? (ro - thick) : 0;
    const int ro2 = ro * ro;
    const int ri2 = ri * ri;
    int xo = ro;
    int xi = ri;
    for (int dy = 0; dy <= ro; ++dy) {
        while (xo > 0 && xo * xo + dy * dy > ro2) --xo;
        const bool has_inner = (ri > 0 && dy < ri);
        if (has_inner) {
            while (xi > 0 && xi * xi + dy * dy > ri2) --xi;
        }
        const int y_top = cy - dy;
        const int y_bot = cy + dy;
        if (!has_inner || xi >= xo) {
            t->fill(Rect{(int16_t)(cx - xo), (int16_t)y_top, (int16_t)(xo * 2 + 1), 1}, ink);
            if (dy != 0) {
                t->fill(Rect{(int16_t)(cx - xo), (int16_t)y_bot, (int16_t)(xo * 2 + 1), 1}, ink);
            }
        } else {
            const int span_w = xo - xi;
            t->fill(Rect{(int16_t)(cx - xo), (int16_t)y_top, (int16_t)span_w, 1}, ink);
            t->fill(Rect{(int16_t)(cx + xi + 1), (int16_t)y_top, (int16_t)span_w, 1}, ink);
            if (dy != 0) {
                t->fill(Rect{(int16_t)(cx - xo), (int16_t)y_bot, (int16_t)span_w, 1}, ink);
                t->fill(Rect{(int16_t)(cx + xi + 1), (int16_t)y_bot, (int16_t)span_w, 1}, ink);
            }
        }
    }
}

static void draw_line_thick(freeink::ui::DisplayTarget *t, int x0, int y0, int x1, int y1, int thick)
{
    int dx = x1 - x0, dy = y1 - y0;
    int steps = std::max(std::abs(dx), std::abs(dy));
    if (steps <= 0) {
        t->fill(Rect{(int16_t)(x0 - thick / 2), (int16_t)(y0 - thick / 2),
                     (int16_t)thick, (int16_t)thick}, Paint::solid(Color::Black));
        return;
    }
    for (int i = 0; i <= steps; ++i) {
        int x = x0 + dx * i / steps;
        int y = y0 + dy * i / steps;
        t->fill(Rect{(int16_t)(x - thick / 2), (int16_t)(y - thick / 2),
                     (int16_t)thick, (int16_t)thick}, Paint::solid(Color::Black));
    }
}

/* Crisp 52px-scale vector icons for 4.26" 217 PPI e-ink legibility */
static void draw_app_icon(freeink::ui::DisplayTarget *t, int idx, int cx, int cy)
{
    Paint ink = Paint::solid(Color::Black);
    Paint wht = Paint::solid(Color::White);
    if (idx == 0) {
        /* Gamepad */
        t->stroke(Rect{(int16_t)(cx - 26), (int16_t)(cy - 15), 52, 30}, ink, 3, 14);
        t->fill(Rect{(int16_t)(cx - 16), (int16_t)(cy - 2), 14, 4}, ink);
        t->fill(Rect{(int16_t)(cx - 11), (int16_t)(cy - 7), 4, 14}, ink);
        t->fill(Rect{(int16_t)(cx + 8),  (int16_t)(cy - 6), 5, 5}, ink, 2);
        t->fill(Rect{(int16_t)(cx + 15), (int16_t)(cy + 1), 5, 5}, ink, 2);
    } else if (idx == 1) {
        /* Stocks bar chart + upward arrow */
        t->fill(Rect{(int16_t)(cx - 22), (int16_t)(cy + 16), 44, 3}, ink);
        t->fill(Rect{(int16_t)(cx - 18), (int16_t)(cy + 4),  8, 12}, ink);
        t->fill(Rect{(int16_t)(cx - 4),  (int16_t)(cy - 5),  8, 21}, ink);
        t->fill(Rect{(int16_t)(cx + 10), (int16_t)(cy - 16), 8, 32}, ink);
        t->fill(Rect{(int16_t)(cx + 8),  (int16_t)(cy - 22), 14, 3}, ink);
        t->fill(Rect{(int16_t)(cx + 19), (int16_t)(cy - 22), 3, 12}, ink);
    } else if (idx == 2) {
        /* Open E-Book */
        t->stroke(Rect{(int16_t)(cx - 24), (int16_t)(cy - 16), 24, 32}, ink, 3, 3);
        t->stroke(Rect{(int16_t)(cx),      (int16_t)(cy - 16), 24, 32}, ink, 3, 3);
        t->fill(Rect{(int16_t)(cx - 18), (int16_t)(cy - 7), 12, 3}, ink);
        t->fill(Rect{(int16_t)(cx - 18), (int16_t)(cy + 2), 12, 3}, ink);
        t->fill(Rect{(int16_t)(cx + 6),  (int16_t)(cy - 7), 12, 3}, ink);
        t->fill(Rect{(int16_t)(cx + 6),  (int16_t)(cy + 2), 10, 3}, ink);
    } else if (idx == 3) {
        /* Sun + Cloud (Weather) */
        draw_circle_outline(t, cx + 10, cy - 10, 9, 3);
        t->fill(Rect{(int16_t)(cx + 9),  (int16_t)(cy - 24), 3, 4}, ink);
        t->fill(Rect{(int16_t)(cx + 22), (int16_t)(cy - 11), 4, 3}, ink);
        t->fill(Rect{(int16_t)(cx - 18), (int16_t)(cy - 1), 28, 17}, wht, 8);
        t->fill(Rect{(int16_t)(cx - 10), (int16_t)(cy - 10), 18, 15}, wht, 7);
        t->stroke(Rect{(int16_t)(cx - 19), (int16_t)(cy - 1), 30, 18}, ink, 3, 9);
        draw_circle_outline(t, cx - 2, cy - 3, 10, 3);
        t->fill(Rect{(int16_t)(cx - 14), (int16_t)(cy + 2), 20, 12}, wht);
    } else if (idx == 4) {
        /* Sticky Note with folded corner */
        t->stroke(Rect{(int16_t)(cx - 19), (int16_t)(cy - 21), 38, 42}, ink, 3, 4);
        t->fill(Rect{(int16_t)(cx - 12), (int16_t)(cy - 11), 24, 3}, ink);
        t->fill(Rect{(int16_t)(cx - 12), (int16_t)(cy - 2),  22, 3}, ink);
        t->fill(Rect{(int16_t)(cx - 12), (int16_t)(cy + 7),  14, 3}, ink);
        t->fill(Rect{(int16_t)(cx + 6),  (int16_t)(cy + 8),  13, 13}, wht);
        t->stroke(Rect{(int16_t)(cx + 6), (int16_t)(cy + 8), 13, 13}, ink, 3, 0);
    } else if (idx == 5) {
        /* Pomodoro Stopwatch */
        draw_circle_outline(t, cx, cy + 3, 19, 3);
        t->fill(Rect{(int16_t)(cx - 8), (int16_t)(cy - 23), 16, 4}, ink, 2);
        t->fill(Rect{(int16_t)(cx - 2), (int16_t)(cy - 19), 4, 5}, ink);
        draw_line_thick(t, cx, cy + 3, cx, cy - 8, 3);
        draw_line_thick(t, cx, cy + 3, cx + 10, cy + 3, 3);
    } else if (idx == 6) {
        /* Calendar Grid */
        t->stroke(Rect{(int16_t)(cx - 21), (int16_t)(cy - 17), 42, 36}, ink, 3, 5);
        t->fill(Rect{(int16_t)(cx - 12), (int16_t)(cy - 23), 4, 9}, ink);
        t->fill(Rect{(int16_t)(cx + 8),  (int16_t)(cy - 23), 4, 9}, ink);
        t->fill(Rect{(int16_t)(cx - 20), (int16_t)(cy - 6),  40, 3}, ink);
        for (int r = 0; r < 2; ++r) {
            for (int c = 0; c < 3; ++c) {
                t->fill(Rect{(int16_t)(cx - 13 + c * 11), (int16_t)(cy + 2 + r * 8), 5, 5}, ink);
            }
        }
    } else if (idx == 7) {
        /* Push Image Album (Photo frame + mountain + sun) */
        t->stroke(Rect{(int16_t)(cx - 22), (int16_t)(cy - 17), 44, 34}, ink, 3, 4);
        draw_circle_outline(t, cx - 10, cy - 6, 4, 2);
        draw_line_thick(t, cx - 16, cy + 12, cx - 3, cy - 2, 3);
        draw_line_thick(t, cx - 3,  cy - 2,  cx + 5, cy + 6, 3);
        draw_line_thick(t, cx + 1,  cy + 3,  cx + 10, cy - 6, 3);
        draw_line_thick(t, cx + 10, cy - 6,  cx + 18, cy + 12, 3);
    } else if (idx == 8) {
        /* Settings (Gear) */
        draw_circle_outline(t, cx, cy, 13, 3);
        draw_circle_outline(t, cx, cy, 5, 3);
        t->fill(Rect{(int16_t)(cx - 3),  (int16_t)(cy - 21), 6, 7}, ink);
        t->fill(Rect{(int16_t)(cx - 3),  (int16_t)(cy + 14), 6, 7}, ink);
        t->fill(Rect{(int16_t)(cx - 21), (int16_t)(cy - 3),  7, 6}, ink);
        t->fill(Rect{(int16_t)(cx + 14), (int16_t)(cy - 3),  7, 6}, ink);
        draw_line_thick(t, cx - 14, cy - 14, cx - 10, cy - 10, 4);
        draw_line_thick(t, cx + 10, cy + 10, cx + 14, cy + 14, 4);
        draw_line_thick(t, cx + 14, cy - 14, cx + 10, cy - 10, 4);
        draw_line_thick(t, cx - 10, cy + 10, cx - 14, cy + 14, 4);
    } else if (idx == 9) {
        /* Home Assistant Smart Home (House + Switch Dot) */
        draw_line_thick(t, cx, cy - 20, cx - 20, cy - 2, 3);
        draw_line_thick(t, cx, cy - 20, cx + 20, cy - 2, 3);
        t->stroke(Rect{(int16_t)(cx - 15), (int16_t)(cy - 2), 30, 20}, ink, 3, 4);
        draw_circle_outline(t, cx, cy + 8, 5, 3);
    } else if (idx == 10) {
        /* Guitar Tuner (Tuning Fork / Pick Outline) */
        draw_line_thick(t, cx - 8, cy - 20, cx - 8, cy - 1, 3);
        draw_line_thick(t, cx + 8, cy - 20, cx + 8, cy - 1, 3);
        draw_line_thick(t, cx - 8, cy - 1, cx, cy + 6, 3);
        draw_line_thick(t, cx + 8, cy - 1, cx, cy + 6, 3);
        draw_line_thick(t, cx, cy + 6, cx, cy + 20, 3);
        draw_circle_outline(t, cx, cy - 11, 3, 2);
    } else if (idx == 11) {
        /* Quiz (Checklist / Question Card with Checkmark) */
        t->stroke(Rect{(int16_t)(cx - 17), (int16_t)(cy - 19), 34, 38}, ink, 3, 5);
        t->fill(Rect{(int16_t)(cx - 8), (int16_t)(cy - 22), 16, 6}, ink, 2);
        draw_line_thick(t, cx - 9, cy - 4, cx - 3, cy + 2, 3);
        draw_line_thick(t, cx - 3, cy + 2, cx + 9, cy - 10, 3);
        t->fill(Rect{(int16_t)(cx - 9), (int16_t)(cy + 9), 18, 3}, ink);
    }
}

static constexpr int kHeaderH = 66;
static constexpr int kFooterH = 56;

static Rect grid_cell_rect(int idx, int W, int H)
{
    const bool land = (W > H);
    const int cols = land ? 4 : 3;
    const int rows = land ? 3 : 4;
    const int avail_h = H - kHeaderH - kFooterH;
    const int cw = W / cols;
    const int ch = avail_h / rows;
    const int r = idx / cols;
    const int c = idx % cols;
    return Rect{
        (int16_t)(c * cw),
        (int16_t)(kHeaderH + r * ch),
        (int16_t)cw,
        (int16_t)ch,
    };
}

}  // namespace

void toolbox_open(void)
{
    s_open = true;
    s_page = 0;
    s_gesture.reset();
    s_album_open = false;
    s_album_detail = -1;
    s_delete_confirm_idx = -1;
    s_delete_confirm_until_us = 0;
    s_switching_ota2 = false;
    s_notice[0] = '\0';
    navigation_changed();
    request_draw();
}

void toolbox_close(void)
{
    s_open = false;
    s_page = 0;
    s_gesture.reset();
    s_album_open = false;
    s_album_detail = -1;
    s_delete_confirm_idx = -1;
    s_delete_confirm_until_us = 0;
    s_switching_ota2 = false;
    navigation_changed();
    request_draw();
}

bool toolbox_is_open(void) { return s_open; }

void toolbox_check_pending_launch(void)
{
    nvs_handle_t nh = 0;
    if (nvs_open("sticky_boot", NVS_READWRITE, &nh) != ESP_OK) return;
    uint8_t app = 0xFF;
    if (nvs_get_u8(nh, "lch_app", &app) == ESP_OK && app != 0xFF) {
        nvs_set_u8(nh, "lch_app", 0xFF);
        nvs_commit(nh);
        nvs_close(nh);
        if (app == 0) {
            ESP_LOGI(TAG, "Pending NVS handoff: opening Muse Stocks");
            stocks_open();
        }
        return;
    }
    nvs_close(nh);
}

namespace {

struct AlbumGridLayout {
    int cols;
    int rows;
    int pad_x;
    int pad_y;
    int gap_x;
    int gap_y;
    int footer_h;
    int cw;
    int ch;
    int thumb_h;
};

static AlbumGridLayout compute_album_grid_layout(int W, int H)
{
    const bool land = (W > H);
    AlbumGridLayout L{};
    L.cols = land ? 3 : 2;
    L.rows = land ? 2 : 3;
    L.pad_x = 16;
    L.pad_y = land ? 10 : 12;
    L.gap_x = 14;
    L.gap_y = land ? 10 : 12;
    L.footer_h = 56;
    const int avail_w = std::max(1, W - 2 * L.pad_x - (L.cols - 1) * L.gap_x);
    const int avail_h = std::max(1, H - kHeaderH - L.footer_h - 2 * L.pad_y - (L.rows - 1) * L.gap_y);
    L.cw = avail_w / L.cols;
    L.ch = avail_h / L.rows;
    L.thumb_h = std::max(24, L.ch - 28);
    return L;
}

}  // namespace

void toolbox_screen(Screen &frame)
{
    (void)frame;
    auto *t = target();
    if (!t) return;
    const int W = g_w, H = g_h;
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    if (s_switching_ota2) {
        draw_text_centered(W / 2, H / 2 - 42, FONT_M28, "切換至電子書系統");
        t->fill(Rect{80, (int16_t)(H / 2 + 6), (int16_t)(W - 160), 2}, Paint::solid(Color::Black));
        draw_text_centered(W / 2, H / 2 + 24, FONT_M20, "CrossPlay / 電子書 啟動中...");
        return;
    }

    if (s_album_open) {
        t->line(freeink::ui::Point{34, 22}, freeink::ui::Point{20, 34}, 2, Paint::solid(Color::Black));
        t->line(freeink::ui::Point{20, 34}, freeink::ui::Point{34, 46}, 2, Paint::solid(Color::Black));
        t->fill(Rect{22, 33, 24, 3}, Paint::solid(Color::Black));
        t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, Paint::solid(Color::Black));

        if (s_album_detail >= 0 && s_album_detail < s_album_count) {
            draw_text_centered(W / 2, 16, FONT_M28, "圖片預覽");
            char ts_buf[32];
            char cap_buf[64];
            format_short_ts(s_album_ts[s_album_detail], s_album_detail, ts_buf, sizeof(ts_buf));
            muse_photo_clock::formatPortraitAlbumCaption(ts_buf, "", cap_buf, sizeof(cap_buf));
            draw_text(W - 130, 24, FONT_M16, cap_buf);

            const int img_top = kHeaderH + 14;
            const int btn_h = 54;
            const int btn_y = H - btn_h - 18;
            const int max_h = btn_y - img_top - 34;
            const int max_w = W - 48;
            int pw = max_w;
            int ph = (pw * H) / W;
            if (ph > max_h) {
                ph = max_h;
                pw = (ph * W) / H;
            }
            const int px = (W - pw) / 2;
            const int py = img_top + (max_h - ph) / 2;
            t->fill(Rect{(int16_t)px, (int16_t)py, (int16_t)pw, (int16_t)ph}, Paint::solid(Color::White));
            draw_g4_scaled(t, s_album_paths[s_album_detail], px, py, pw, ph);
            t->stroke(Rect{(int16_t)(px - 1), (int16_t)(py - 1), (int16_t)(pw + 2), (int16_t)(ph + 2)},
                      Paint::solid(Color::Black), 2, 0);

            if (s_notice[0]) {
                draw_text_centered(W / 2, btn_y - 26, FONT_M16, s_notice);
            }

            const int gap = 12;
            const int bw = (W - 32 - 2 * gap) / 3;
            const char *labels[3] = {"全螢幕檢視", "設為休眠圖", "刪除圖片"};
            for (int b = 0; b < 3; ++b) {
                const int bx = 16 + b * (bw + gap);
                const bool armed_del = (b == 2 && s_delete_confirm_idx == s_album_detail);
                if (armed_del) {
                    t->fill(Rect{(int16_t)bx, (int16_t)btn_y, (int16_t)bw, (int16_t)btn_h},
                            Paint::solid(Color::Black), 6);
                    draw_text_centered(bx + bw / 2, btn_y + 15, FONT_M16, "確認刪除?", Color::White);
                } else {
                    t->stroke(Rect{(int16_t)bx, (int16_t)btn_y, (int16_t)bw, (int16_t)btn_h},
                              Paint::solid(Color::Black), 2, 6);
                    draw_text_centered(bx + bw / 2, btn_y + 15, FONT_M16, labels[b]);
                }
            }
            return;
        }

        draw_text_centered(W / 2, 16, FONT_M28, "推圖相簿");
        char cnt_buf[24];
        snprintf(cnt_buf, sizeof(cnt_buf), "%d 張", s_album_count);
        draw_text(W - 84, 24, FONT_M16, cnt_buf);

        if (s_album_count == 0) {
            draw_text_centered(W / 2, H / 2 - 28, FONT_M28, "尚無推播圖片");
            draw_text_centered(W / 2, H / 2 + 16, FONT_M16, "透過 AI / Push 傳送圖片後將顯示於此");
            return;
        }

        const int total_pages = (s_album_count + 5) / 6;
        if (s_album_page >= total_pages) s_album_page = total_pages - 1;
        if (s_album_page < 0) s_album_page = 0;

        const AlbumGridLayout L = compute_album_grid_layout(W, H);
        const int start_idx = s_album_page * 6;

        for (int slot = 0; slot < 6; ++slot) {
            const int idx = start_idx + slot;
            if (idx >= s_album_count) break;
            const int r = slot / L.cols;
            const int c = slot % L.cols;
            const int cx = L.pad_x + c * (L.cw + L.gap_x);
            const int cy = kHeaderH + L.pad_y + r * (L.ch + L.gap_y);
            int tw = (L.thumb_h * W) / std::max(H, 1);
            if (tw > L.cw - 8) tw = L.cw - 8;
            const int tx = cx + (L.cw - tw) / 2;
            const int ty = cy + 2;
            draw_g4_scaled(t, s_album_paths[idx], tx, ty, tw, L.thumb_h);
            t->stroke(Rect{(int16_t)tx, (int16_t)ty, (int16_t)tw, (int16_t)L.thumb_h},
                      Paint::solid(Color::Black), 1, 0);
            char ts_buf[32];
            format_short_ts(s_album_ts[idx], idx, ts_buf, sizeof(ts_buf));
            draw_text_centered(cx + L.cw / 2, cy + L.thumb_h + 6, FONT_M16, ts_buf);
        }

        const int fy = H - L.footer_h;
        t->fill(Rect{0, (int16_t)fy, (int16_t)W, 1}, Paint::solid(Color::Black));
        if (s_album_page > 0) {
            draw_text(20, fy + 16, FONT_M20, "< 上一頁");
        }
        if (s_notice[0]) {
            draw_text_centered(W / 2, fy + 18, FONT_M16, s_notice);
        } else {
            char pg_buf[48];
            snprintf(pg_buf, sizeof(pg_buf), "第 %d / %d 頁", s_album_page + 1, total_pages);
            draw_text_centered(W / 2, fy + 18, FONT_M16, pg_buf);
        }
        if (s_album_page + 1 < total_pages) {
            draw_text(W - 110, fy + 16, FONT_M20, "下一頁 >");
        }
        return;
    }

    /* Frameless minimalist top header + full-width divider */
    /* Crisp 2px vector Back Arrow icon (no missing-glyph tofu box) */
    t->line(freeink::ui::Point{34, 22}, freeink::ui::Point{20, 34}, 2, Paint::solid(Color::Black));
    t->line(freeink::ui::Point{20, 34}, freeink::ui::Point{34, 46}, 2, Paint::solid(Color::Black));
    t->fill(Rect{22, 33, 24, 3}, Paint::solid(Color::Black));
    draw_text_centered(W / 2, 16, FONT_M28, "工具箱");
    /* Show compact firmware version on top-right instead of duplicate 'X' close button */
    {
        char ver_str[40];
        snprintf(ver_str, sizeof(ver_str), "v%s", esp_app_get_description()->version);
        int vw = text_width(FONT_M16, ver_str);
        draw_text(W - 18 - vw, 24, FONT_M16, ver_str);
    }
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, Paint::solid(Color::Black));

    if (s_page < 0) s_page = 0;
    if (s_page >= kTotalPages) s_page = kTotalPages - 1;

    const bool land = (W > H);
    const int cols = land ? 4 : 3;
    const int rows = land ? 3 : 4;
    const int avail_h = H - kHeaderH - kFooterH;
    const int cw = W / cols;
    const int ch = avail_h / rows;
    const int grid_bottom = kHeaderH + rows * ch;

    /* Pure architectural hairline dividers (zero rounded boxes!) */
    for (int c = 1; c < cols; ++c) {
        t->fill(Rect{(int16_t)(c * cw), (int16_t)kHeaderH, 1, (int16_t)(rows * ch)},
                Paint::solid(Color::Black));
    }
    for (int r = 1; r <= rows; ++r) {
        t->fill(Rect{0, (int16_t)(kHeaderH + r * ch), (int16_t)W, 1},
                Paint::solid(Color::Black));
    }

    /* Paged 4x3 / 3x4 Grid Icon Cells */
    const int base_idx = s_page * kGridSlots;
    for (int slot = 0; slot < kGridSlots; ++slot) {
        Rect cell = grid_cell_rect(slot, W, H);
        const int cx = cell.x + cell.width / 2;
        const int cy = cell.y + cell.height / 2;
        const int app_idx = base_idx + slot;

        if (app_idx < kAppCount) {
            draw_app_icon(t, app_idx, cx, cy - 16);
            draw_text_centered(cx, cy + 28, FONT_M20, kApps[app_idx].label);
            if (kApps[app_idx].is_cross_os) {
                t->fill(Rect{(int16_t)(cell.x + cell.width - 18), (int16_t)(cell.y + 14), 7, 7},
                        Paint::solid(Color::Black), 3);
            }
        }
    }

    /* Bottom Pagination Bar: vector < | page dots ● ○ | vector > */
    const int fcy = grid_bottom + (H - grid_bottom) / 2;
    if (s_notice[0]) {
        draw_text_centered(W / 2, fcy - 8, FONT_M16, s_notice);
    } else {
        if (s_page > 0) {
            const int lx = 48;
            t->line(freeink::ui::Point{(int16_t)(lx + 7), (int16_t)(fcy - 10)},
                    freeink::ui::Point{(int16_t)(lx - 5), (int16_t)fcy}, 2, Paint::solid(Color::Black));
            t->line(freeink::ui::Point{(int16_t)(lx - 5), (int16_t)fcy},
                    freeink::ui::Point{(int16_t)(lx + 7), (int16_t)(fcy + 10)}, 2, Paint::solid(Color::Black));
        }
        if (kTotalPages > 1) {
            const int dot_gap = 24;
            const int dots_x0 = W / 2 - ((kTotalPages - 1) * dot_gap) / 2;
            for (int p_i = 0; p_i < kTotalPages; ++p_i) {
                const int dx = dots_x0 + p_i * dot_gap;
                if (p_i == s_page) {
                    t->fill(Rect{(int16_t)(dx - 6), (int16_t)(fcy - 6), 12, 12},
                            Paint::solid(Color::Black), 6);
                } else {
                    draw_circle_outline(t, dx, fcy, 6, 2);
                }
            }
        }
        if (s_page + 1 < kTotalPages) {
            const int rx = W - 48;
            t->line(freeink::ui::Point{(int16_t)(rx - 7), (int16_t)(fcy - 10)},
                    freeink::ui::Point{(int16_t)(rx + 5), (int16_t)fcy}, 2, Paint::solid(Color::Black));
            t->line(freeink::ui::Point{(int16_t)(rx + 5), (int16_t)fcy},
                    freeink::ui::Point{(int16_t)(rx - 7), (int16_t)(fcy + 10)}, 2, Paint::solid(Color::Black));
        }
    }
}

bool toolbox_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (s_switching_ota2) return true;
    if (!s_album_open || s_album_detail < 0) {
        const auto ev = s_gesture.feed(x, y, down, is_move, now_us);
        if (ev.kind == muse_eink_gesture::GestureKind::SwipeLeft ||
            ev.kind == muse_eink_gesture::GestureKind::SwipeRight) {
            const int dir = (ev.kind == muse_eink_gesture::GestureKind::SwipeLeft) ? 1 : -1;
            if (!s_album_open) {
                int nxt = std::clamp(s_page + dir, 0, kTotalPages - 1);
                if (nxt != s_page) {
                    s_page = nxt;
                    request_draw();
                }
            } else if (s_album_count > 0) {
                const int total_pages = std::max(1, (s_album_count + 5) / 6);
                int nxt = std::clamp(s_album_page + dir, 0, total_pages - 1);
                if (nxt != s_album_page) {
                    s_album_page = nxt;
                    request_draw();
                }
            }
            return true;
        }
        if (ev.kind != muse_eink_gesture::GestureKind::Tap &&
            ev.kind != muse_eink_gesture::GestureKind::LongPress) {
            return true;
        }
        x = ev.x;
        y = ev.y;
    } else if (!down || is_move) {
        return true;
    }

    const int W = g_w, H = g_h;
    if (s_album_open) {
        if (y <= kHeaderH + 10 && x <= 144) {
            if (s_album_detail >= 0) {
                s_album_detail = -1;
                s_delete_confirm_idx = -1;
                s_delete_confirm_until_us = 0;
            } else {
                s_album_open = false;
                s_delete_confirm_idx = -1;
                s_delete_confirm_until_us = 0;
            }
            request_draw();
            return true;
        }
        if (s_album_detail >= 0 && s_album_detail < s_album_count) {
            const int btn_h = 54;
            const int btn_y = H - btn_h - 18;
            if (y >= btn_y && y <= btn_y + btn_h) {
                const int gap = 12;
                const int bw = (W - 32 - 2 * gap) / 3;
                for (int b = 0; b < 3; ++b) {
                    const int bx = 16 + b * (bw + gap);
                    if (x >= bx && x <= bx + bw) {
                        if (b == 0) {
                            s_delete_confirm_idx = -1;
                            s_delete_confirm_until_us = 0;
                            char path_copy[96];
                            snprintf(path_copy, sizeof(path_copy), "%s", s_album_paths[s_album_detail]);
                            if (muse_eink_show_saved_g4(path_copy)) {
                                s_album_open = false;
                                s_album_detail = -1;
                                s_open = false;
                                navigation_changed();
                            } else {
                                snprintf(s_notice, sizeof(s_notice), "顯示失敗（請確認直橫方向）");
                                s_notice_until_us = esp_timer_get_time() + 3000000LL;
                                request_draw();
                            }
                        } else if (b == 1) {
                            s_delete_confirm_idx = -1;
                            s_delete_confirm_until_us = 0;
                            bool ok = sticky_push_pin_wallpaper_file(s_album_paths[s_album_detail]);
                            snprintf(s_notice, sizeof(s_notice), "%s",
                                     ok ? "已設為休眠圖片" : "設定休眠圖片失敗");
                            s_notice_until_us = esp_timer_get_time() + 3000000LL;
                            request_draw();
                        } else if (b == 2) {
                            const int64_t now_t = esp_timer_get_time();
                            if (s_delete_confirm_idx != s_album_detail || now_t > s_delete_confirm_until_us) {
                                s_delete_confirm_idx = s_album_detail;
                                s_delete_confirm_until_us = now_t + 4000000LL;
                                snprintf(s_notice, sizeof(s_notice), "再按一次刪除圖片（4 秒內）");
                                s_notice_until_us = s_delete_confirm_until_us;
                                request_draw();
                            } else {
                                s_delete_confirm_idx = -1;
                                s_delete_confirm_until_us = 0;
                                bool ok = sticky_push_delete_image(s_album_paths[s_album_detail]);
                                if (ok) {
                                    s_album_detail = -1;
                                    album_reload();
                                }
                                snprintf(s_notice, sizeof(s_notice), "%s",
                                         ok ? "已刪除圖片" : "刪除圖片失敗");
                                s_notice_until_us = esp_timer_get_time() + 2500000LL;
                                request_draw();
                            }
                        }
                        return true;
                    }
                }
            }
            return true;
        }

        const AlbumGridLayout L = compute_album_grid_layout(W, H);
        if (y >= H - L.footer_h) {
            const int total_pages = (s_album_count + 5) / 6;
            if (x < W / 3 && s_album_page > 0) {
                s_album_page--;
                request_draw();
            } else if (x > (W * 2) / 3 && s_album_page + 1 < total_pages) {
                s_album_page++;
                request_draw();
            }
            return true;
        }

        const int start_idx = s_album_page * 6;
        for (int slot = 0; slot < 6; ++slot) {
            const int idx = start_idx + slot;
            if (idx >= s_album_count) break;
            const int r = slot / L.cols;
            const int c = slot % L.cols;
            const int cx = L.pad_x + c * (L.cw + L.gap_x);
            const int cy = kHeaderH + L.pad_y + r * (L.ch + L.gap_y);
            if (x >= cx && x <= cx + L.cw && y >= cy && y <= cy + L.ch) {
                s_album_detail = idx;
                request_draw();
                return true;
            }
        }
        return true;
    }

    /* Left back arrow only (top-right X removed) */
    if (y <= kHeaderH + 10 && x <= 144) {
        toolbox_close();
        return true;
    }

    /* Footer pagination arrows (guarded when notice covers footer, P1-11) */
    const int grid_bottom_y = H - kFooterH;
    if (y >= grid_bottom_y) {
        if (!s_notice[0]) {
            if (x <= 120 && s_page > 0) {
                --s_page;
                request_draw();
            } else if (x >= W - 120 && s_page + 1 < kTotalPages) {
                ++s_page;
                request_draw();
            }
        }
        return true;
    }

    const int base_idx = s_page * kGridSlots;
    for (int slot = 0; slot < kGridSlots; ++slot) {
        const int i = base_idx + slot;
        if (i >= kAppCount) break;
        Rect c = grid_cell_rect(slot, W, H);
        if (x >= c.x && x <= c.x + c.width && y >= c.y && y <= c.y + c.height) {
            if (i == 0) {
                s_open = false;
                games_open();
            } else if (i == 1) {
                s_open = false;
                stocks_open();
            } else if (i == 2) {
                launch_crossplay_ota2();
            } else if (i == 3) {
                s_open = false;
                weather_open();
            } else if (i == 4) {
                s_open = false;
                notes_open();
            } else if (i == 5) {
                s_open = false;
                pomodoro_open();
            } else if (i == 6) {
                s_open = false;
                calendar_open_from_toolbox();
            } else if (i == 7) {
                s_gesture.reset();
                s_album_open = true;
                s_album_detail = -1;
                s_album_page = 0;
                album_reload();
                request_draw();
            } else if (i == 8) {
                s_open = false;
                muse_ui_open_settings_from_toolbox();
            } else if (i == 9) {
                s_open = false;
                ha_open();
            } else if (i == 10) {
                s_open = false;
                tuner_open();
            } else if (i == 11) {
                s_open = false;
                quiz_open();
            }
            return true;
        }
    }
    return true;
}

bool toolbox_handle_key(bool is_up)
{
    if (!s_open) return false;
    if (s_album_open && s_album_detail < 0 && s_album_count > 0) {
        int total_pages = (s_album_count + 5) / 6;
        if (total_pages < 1) total_pages = 1;
        int nxt = s_album_page + (is_up ? -1 : 1);
        if (nxt < 0) nxt = 0;
        if (nxt >= total_pages) nxt = total_pages - 1;
        if (nxt != s_album_page) {
            s_album_page = nxt;
            request_draw();
        }
        return true;
    }
    if (!s_album_open && kTotalPages > 1) {
        int nxt = s_page + (is_up ? -1 : 1);
        if (nxt < 0) nxt = 0;
        if (nxt >= kTotalPages) nxt = kTotalPages - 1;
        if (nxt != s_page) {
            s_page = nxt;
            request_draw();
        }
        return true;
    }
    return false;
}

bool toolbox_tick(void)
{
    if (s_switching_ota2 && esp_timer_get_time() >= s_switch_at_us) {
        const esp_partition_t *ota2 = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
        if (ota2) {
            /* Always use write_otadata_direct(ota2) with ESP_OTA_IMG_VALID so
             * bootloader does not mark ota_2 as PENDING_VERIFY and roll back to ota_0. */
            esp_err_t err = write_otadata_direct(ota2);
            if (err == ESP_OK) {
                ESP_LOGW(TAG, "Rebooting into CrossPlay / E-Book (ota_1)");
                esp_restart();
            }
            ESP_LOGE(TAG, "Failed to switch to ota_1: %s", esp_err_to_name(err));
        }
        s_switching_ota2 = false;
        snprintf(s_notice, sizeof(s_notice), "切換電子書系統失敗");
        s_notice_until_us = esp_timer_get_time() + 3500000LL;
        return true;
    }
    bool dirty = false;
    const int64_t now_t = esp_timer_get_time();
    if (s_delete_confirm_idx >= 0 && now_t >= s_delete_confirm_until_us) {
        s_delete_confirm_idx = -1;
        s_delete_confirm_until_us = 0;
        dirty = true;
    }
    if (s_notice[0] && now_t >= s_notice_until_us) {
        s_notice[0] = '\0';
        dirty = true;
    }
    return dirty;
}

}  // namespace muse_eink
