/* Muse Native Minimalist Calendar + Lunar + Taiwan Holidays App (v2.9.18)
 * Frameless divider-line design + large legible TC typography for 4.26" 480x800 e-ink.
 */
#include "muse_eink_calendar.h"
#include "muse_eink_util.h"
#include "sticky_lunar.h"
#include "taurus/sticky_toolbox_kbd.h"
#include "muse_eink_toolbox.h"
#include "muse_eink_weather.h"
#include "nvs.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

extern "C" bool muse_clock_local(struct tm *out);
extern "C" bool sticky_sht40_get_cached(float *temp_c, float *rh_pct, bool force_refresh);

namespace muse_eink {
namespace {

static std::atomic<bool> s_open{false};
static bool s_from_toolbox = false;
static int s_view_year = 2026;
static int s_view_month = 12;
static int s_sel_day = 10;
static int s_today_year = 2026;
static int s_today_month = 12;
static int s_today_day = 10;
static int s_last_tick_hour = -1;
static int s_last_tick_mday = -1;

static const char *const kWdayZh[7] = {"日", "一", "二", "三", "四", "五", "六"};

using muse_eink_util::days_in_month;

/* Sakamoto weekday: 0 = Sunday .. 6 = Saturday */
static int calc_wday(int y, int m, int d)
{
    if (m < 1 || m > 12) return 0;
    static const int t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    int w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
    return (w < 0) ? (w + 7) : w;
}

/* Taiwan national holidays & major traditional festivals */
static const char *lookup_tw_holiday(int y, int m, int d, const sticky_lunar::LunarDate &ld)
{
    if (m == 1 && d == 1) return "元旦開國紀念日";
    if (m == 2 && d == 28) return "和平紀念日";
    if (m == 4 && d == 4) return "兒童節";
    if (m == 4 && d == 5) return "清明節";
    if (m == 5 && d == 1) return "勞動節";
    if (m == 10 && d == 10) return "國慶日";
    if (m == 12 && d == 25) return "行憲紀念日";
    if (ld.valid && !ld.isLeap) {
        if (ld.month == 1 && ld.day == 1) return "農曆春節";
        if (ld.month == 1 && ld.day == 2) return "農曆初二";
        if (ld.month == 1 && ld.day == 3) return "農曆初三";
        if (ld.month == 1 && ld.day == 15) return "元宵節";
        if (ld.month == 5 && ld.day == 5) return "端午節";
        if (ld.month == 7 && ld.day == 15) return "中元節";
        if (ld.month == 8 && ld.day == 15) return "中秋節";
        if (ld.month == 9 && ld.day == 9) return "重陽節";
        if (ld.month == 12 && (ld.day == 29 || ld.day == 30)) {
            /* Exact check: 除夕 is the day immediately preceding lunar Jan 1 (handles both 29- and 30-day lunar Dec). */
            int ny = y, nm = m, nd = d + 1;
            if (nd > days_in_month(y, m)) {
                nd = 1;
                if (++nm > 12) { nm = 1; ++ny; }
            }
            sticky_lunar::LunarDate next_ld = sticky_lunar::gregorianToLunar(ny, nm, nd);
            if (next_ld.valid && !next_ld.isLeap && next_ld.month == 1 && next_ld.day == 1) {
                return "除夕";
            }
        }
    }
    return nullptr;
}

/* Approximate 24 Solar Terms within ±1 day for display */
static const char *lookup_solar_term(int m, int d)
{
    struct Term { uint8_t m, d; const char *name; };
    static constexpr Term kTerms[24] = {
        {1, 5, "小寒"},  {1, 20, "大寒"}, {2, 4, "立春"},  {2, 19, "雨水"},
        {3, 5, "驚蟄"},  {3, 20, "春分"}, {4, 5, "清明"},  {4, 20, "穀雨"},
        {5, 5, "立夏"},  {5, 21, "小滿"}, {6, 5, "芒種"},  {6, 21, "夏至"},
        {7, 7, "小暑"},  {7, 22, "大暑"}, {8, 7, "立秋"},  {8, 23, "處暑"},
        {9, 7, "白露"},  {9, 23, "秋分"}, {10, 8, "寒露"}, {10, 23, "霜降"},
        {11, 7, "立冬"}, {11, 22, "小雪"},{12, 7, "大雪"}, {12, 21, "冬至"},
    };
    for (const auto &t : kTerms) {
        if (t.m == m && t.d == d) return t.name;
    }
    return nullptr;
}


static constexpr const char *kCalNvsNs = "sticky_cal";
static constexpr int kMaxMemos = 20;
static constexpr int kMinViewYear = 1900;
static constexpr int kMaxViewYear = 2100;

static void copy_utf8_safe_cal(char *dst, size_t cap, const char *src)
{
    muse_eink_util::copy_utf8_safe(dst, cap, src);
}

static const char *short_tw_holiday(const char *hol)
{
    if (!hol) return nullptr;
    if (strstr(hol, "元旦")) return "元旦";
    if (strstr(hol, "和平")) return "和平";
    if (strstr(hol, "兒童")) return "兒童";
    if (strstr(hol, "清明")) return "清明";
    if (strstr(hol, "勞動")) return "勞動";
    if (strstr(hol, "國慶")) return "國慶";
    if (strstr(hol, "行憲")) return "行憲";
    if (strstr(hol, "春節")) return "春節";
    if (strstr(hol, "初二")) return "初二";
    if (strstr(hol, "初三")) return "初三";
    if (strstr(hol, "元宵")) return "元宵";
    if (strstr(hol, "端午")) return "端午";
    if (strstr(hol, "中元")) return "中元";
    if (strstr(hol, "中秋")) return "中秋";
    if (strstr(hol, "重陽")) return "重陽";
    if (strstr(hol, "除夕")) return "除夕";
    return "節日";
}


static int weeks_in_month(int y, int m)
{
    int first_wd = calc_wday(y, m, 1);
    int dim = days_in_month(y, m);
    int rows = (first_wd + dim + 6) / 7;
    if (rows < 4) rows = 4;
    if (rows > 6) rows = 6;
    return rows;
}

/* Crisp 2px vector icons shared across interactive calendar */
static void draw_vec_chevron_left(freeink::ui::DisplayTarget *t, int cx, int cy, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    t->line(freeink::ui::Point{(int16_t)(cx + 4), (int16_t)(cy - 8)},
            freeink::ui::Point{(int16_t)(cx - 4), (int16_t)cy}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx - 4), (int16_t)cy},
            freeink::ui::Point{(int16_t)(cx + 4), (int16_t)(cy + 8)}, 2, ink);
}

static void draw_vec_chevron_right(freeink::ui::DisplayTarget *t, int cx, int cy, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    t->line(freeink::ui::Point{(int16_t)(cx - 4), (int16_t)(cy - 8)},
            freeink::ui::Point{(int16_t)(cx + 4), (int16_t)cy}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx + 4), (int16_t)cy},
            freeink::ui::Point{(int16_t)(cx - 4), (int16_t)(cy + 8)}, 2, ink);
}

static void draw_vec_today(freeink::ui::DisplayTarget *t, int cx, int cy, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    /* Target square + center dot (clearly distinct from text or plain dot) */
    t->stroke(Rect{(int16_t)(cx - 9), (int16_t)(cy - 9), 18, 18}, ink, 2, 5);
    t->fill(Rect{(int16_t)(cx - 3), (int16_t)(cy - 3), 6, 6}, ink, 2);
}

static void draw_vec_memo_badge(freeink::ui::DisplayTarget *t, int x, int y, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    /* Tiny note-page icon (9x11) with two horizontal text lines */
    t->stroke(Rect{(int16_t)x, (int16_t)y, 9, 11}, ink, 1, 1);
    t->fill(Rect{(int16_t)(x + 2), (int16_t)(y + 3), 5, 1}, ink);
    t->fill(Rect{(int16_t)(x + 2), (int16_t)(y + 6), 4, 1}, ink);
}

struct MonthGridStyle {
    int gx0;
    int dow_y;
    int grid_top;
    int col_w;
    int row_h;
    int dow_h;
    bool landscape;
    int today_y;
    int today_m;
    int today_d;
    int sel_day;          // 0 for sleep mode (no selection highlight)
    bool show_memos;      // true for interactive mode
    bool show_solar_term; // true for interactive mode (fallback when no holiday)
};

static const char *find_memo(int y, int m, int d);

static int draw_month_grid(freeink::ui::DisplayTarget *t, int year, int month, const MonthGridStyle &st)
{
    if (!t) return 0;
    Paint ink = Paint::solid(Color::Black);
    Paint wknd_tint = Paint::dither(Color::LightGray);

    /* Weekday header with subtle weekend column pills (clamped above separator) */
    const int pill_h = std::min(st.dow_h, std::max(16, (st.grid_top - 8) - st.dow_y));
    for (int c = 0; c < 7; ++c) {
        int col_x = st.gx0 + c * st.col_w;
        if (c == 0 || c == 6) {
            t->fill(Rect{(int16_t)(col_x + 4), (int16_t)st.dow_y,
                         (int16_t)(st.col_w - 8), (int16_t)pill_h}, wknd_tint, 6);
        }
        draw_text_centered(col_x + st.col_w / 2, st.dow_y + (pill_h - 16) / 2,
                           FONT_M16, kWdayZh[c], Color::Black);
    }
    t->fill(Rect{(int16_t)st.gx0, (int16_t)(st.grid_top - 6), (int16_t)(st.col_w * 7), 1}, ink);

    const int first_wd = calc_wday(year, month, 1);
    const int dim = days_in_month(year, month);
    const int rows = weeks_in_month(year, month);

    for (int d = 1; d <= dim; ++d) {
        int idx = first_wd + (d - 1);
        int row = idx / 7;
        int col = idx % 7;
        if (row >= rows) break;
        int col_x = st.gx0 + col * st.col_w;
        int cell_cx = col_x + st.col_w / 2;
        int cell_cy = st.grid_top + row * st.row_h;

        /* Dithered gray tint on weekend columns (Sun / Sat) */
        if (col == 0 || col == 6) {
            t->fill(Rect{(int16_t)(col_x + 3), (int16_t)(cell_cy - 2),
                         (int16_t)(st.col_w - 6), (int16_t)(st.row_h - 6)}, wknd_tint, 8);
        }

        sticky_lunar::LunarDate cell_ld = sticky_lunar::gregorianToLunar(year, month, d);
        const char *cell_hol = lookup_tw_holiday(year, month, d, cell_ld);
        const char *cell_term = (st.show_solar_term && !cell_hol) ? lookup_solar_term(month, d) : nullptr;
        const char *cell_label = cell_hol ? short_tw_holiday(cell_hol) : cell_term;

        bool is_today = (year == st.today_y && month == st.today_m && d == st.today_d);
        bool is_sel = (st.sel_day > 0 && d == st.sel_day);
        bool has_memo = (st.show_memos && find_memo(year, month, d) != nullptr);

        char dstr[16];
        snprintf(dstr, sizeof(dstr), "%d", d);

        if (is_today) {
            int pill_h = std::min(44, st.row_h - 6);
            int pill_w = std::min(48, st.col_w - 10);
            /* NEW-P1-G: clear weekend dither behind today's highlight so no gray stipple bleeds around it */
            if (col == 0 || col == 6) {
                t->fill(Rect{(int16_t)(col_x + 2), (int16_t)(cell_cy - 3),
                             (int16_t)(st.col_w - 4), (int16_t)(st.row_h - 4)},
                        Paint::solid(Color::White), 8);
            }
            const int pill_y = cell_cy - 1;
            t->fill(Rect{(int16_t)(cell_cx - pill_w / 2), (int16_t)pill_y,
                         (int16_t)pill_w, (int16_t)pill_h}, ink, 10);
            if (is_sel) {
                t->stroke(Rect{(int16_t)(cell_cx - pill_w / 2 - 3), (int16_t)(pill_y - 3),
                               (int16_t)(pill_w + 6), (int16_t)(pill_h + 6)}, ink, 1, 12);
            }
            const int ty = pill_y + (pill_h - line_height(FONT_M28)) / 2;
            draw_text_centered(cell_cx, ty, FONT_M28, dstr, Color::White);
        } else if (cell_label) {
            t->stroke(Rect{(int16_t)(col_x + 5), (int16_t)(cell_cy - 1),
                           (int16_t)(st.col_w - 10), (int16_t)(st.row_h - 8)},
                      ink, is_sel ? 2 : 1, 8);
            draw_text_centered(cell_cx, cell_cy + (st.landscape ? 0 : 1), FONT_M20, dstr, Color::Black);
            draw_text_centered(cell_cx, cell_cy + (st.landscape ? 21 : 25), FONT_M14, cell_label, Color::Black);
        } else {
            if (is_sel) {
                t->stroke(Rect{(int16_t)(col_x + 5), (int16_t)(cell_cy - 1),
                               (int16_t)(st.col_w - 10), (int16_t)(st.row_h - 8)}, ink, 2, 8);
            }
            draw_text_centered(cell_cx, cell_cy + (st.landscape ? 6 : 8), FONT_M20, dstr, Color::Black);
        }

        if (has_memo) {
            int bx = col_x + st.col_w - 15;
            int by = cell_cy + 2;
            Color bcol = (is_today && (st.col_w <= 60)) ? Color::White : Color::Black;
            draw_vec_memo_badge(t, bx, by, bcol);
        }
    }
    return rows;
}

static void draw_env_readings(int cx, int temp_y, int hum_y,
                              int16_t temp_x10, int16_t rh_x10,
                              bool horizontal_strip)
{
    char tstr[24] = "--.-°C";
    char hstr[24] = "--%";
    if (temp_x10 != INT16_MIN) {
        int t_abs = temp_x10 < 0 ? -temp_x10 : temp_x10;
        const char *sign = temp_x10 < 0 ? "-" : "";
        snprintf(tstr, sizeof(tstr), "%s%d.%d°C", sign, t_abs / 10, t_abs % 10);
    }
    if (rh_x10 != INT16_MIN) {
        snprintf(hstr, sizeof(hstr), "%d%%", (int)(rh_x10 / 10));
    }

    if (horizontal_strip) {
        const int gap = 28;
        int tw = 18 + text_width(FONT_M20, tstr);
        int hw = 18 + text_width(FONT_M20, hstr);
        int x0 = cx - (tw + gap + hw) / 2;
        draw_icon_temp(x0, temp_y + 3, Color::Black);
        draw_text(x0 + 18, temp_y, FONT_M20, tstr, Color::Black);
        int x1 = x0 + tw + gap;
        draw_icon_hum(x1, temp_y + 3, Color::Black);
        draw_text(x1 + 18, temp_y, FONT_M20, hstr, Color::Black);
        return;
    }

    if (temp_x10 != INT16_MIN) {
        int tw = 16 + text_width(FONT_M28, tstr);
        int tx = cx - tw / 2;
        draw_icon_temp(tx, temp_y + 4, Color::Black);
        draw_text(tx + 16, temp_y, FONT_M28, tstr, Color::Black);
    } else {
        draw_text_centered(cx, temp_y + 4, FONT_M20, tstr, Color::Black);
    }
    if (rh_x10 != INT16_MIN) {
        int hw = 16 + text_width(FONT_M20, hstr);
        int hx = cx - hw / 2;
        draw_icon_hum(hx, hum_y + 3, Color::Black);
        draw_text(hx + 16, hum_y, FONT_M20, hstr, Color::Black);
    }
}

struct CalendarLayout {
    bool landscape;
    int hdr_h;
    int nav_cx;
    int prev_cx;
    int next_cx;
    int gx0;
    int dow_y;
    int dow_h;
    int grid_top;
    int cw;
    int ch;
    int rows;
    int grid_h;
    int split_x;
    int detail_x;
    int detail_y;
    int detail_w;
    int footer_y;
};

static CalendarLayout compute_calendar_layout(int W, int H, int year, int month)
{
    CalendarLayout L{};
    L.landscape = (W > H);
    L.rows = weeks_in_month(year, month);
    if (L.landscape) {
        L.hdr_h = 52;
        L.footer_y = H - 48;
        L.split_x = (W * 59) / 100;
        L.nav_cx = L.split_x / 2 + 12;
        L.prev_cx = L.nav_cx - 108;
        L.next_cx = L.nav_cx + 108;
        L.dow_y = L.hdr_h + 10;
        L.dow_h = 26;
        L.grid_top = L.dow_y + L.dow_h + 10;
        L.ch = std::max(38, std::min(62, (L.footer_y - 12 - L.grid_top) / L.rows));
        L.grid_h = L.ch * L.rows;
        L.cw = std::max(32, (L.split_x - 24) / 7);
        L.gx0 = std::max(12, (L.split_x - L.cw * 7) / 2);
        L.detail_x = L.split_x;
        L.detail_y = L.hdr_h;
        L.detail_w = W - L.split_x;
    } else {
        L.hdr_h = 62;
        L.footer_y = H - 58;
        L.split_x = 0;
        L.nav_cx = W / 2;
        L.prev_cx = L.nav_cx - 118;
        L.next_cx = L.nav_cx + 118;
        L.dow_y = L.hdr_h + 14;
        L.dow_h = 26;
        L.grid_top = L.dow_y + L.dow_h + 12;
        L.cw = (W - 48) / 7;
        L.gx0 = (W - L.cw * 7) / 2;
        L.ch = 62;
        L.grid_h = L.ch * L.rows;
        L.detail_x = 0;
        L.detail_y = L.grid_top + L.grid_h + 14;
        L.detail_w = W;
    }
    return L;
}

struct CalMemo {
    char date[24];  // YYYYMMDD
    char text[64];
};
static CalMemo s_memos[kMaxMemos] = {};
static int s_memo_count = 0;
static bool s_memos_loaded = false;

static void format_date_key(int y, int m, int d, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    unsigned uy = (y < 0) ? 0U : (unsigned)y;
    unsigned um = (m < 1 || m > 12) ? 1U : (unsigned)m;
    unsigned ud = (d < 1 || d > 31) ? 1U : (unsigned)d;
    snprintf(out, cap, "%04u%02u%02u", uy % 10000U, um % 100U, ud % 100U);
}

static void load_memos_nvs(void)
{
    if (s_memos_loaded) return;
    s_memos_loaded = true;
    s_memo_count = 0;
    nvs_handle_t nh = 0;
    if (nvs_open(kCalNvsNs, NVS_READONLY, &nh) != ESP_OK) return;
    uint8_t cnt = 0;
    if (nvs_get_u8(nh, "cnt", &cnt) == ESP_OK) {
        if (cnt > kMaxMemos) cnt = kMaxMemos;
        for (int i = 0; i < (int)cnt; ++i) {
            char kd[16], kt[16];
            snprintf(kd, sizeof(kd), "d%u", (unsigned)(i & 0x1F));
            snprintf(kt, sizeof(kt), "t%u", (unsigned)(i & 0x1F));
            CalMemo tmp{};
            size_t dl = sizeof(tmp.date);
            size_t tl = sizeof(tmp.text);
            if (nvs_get_str(nh, kd, tmp.date, &dl) == ESP_OK &&
                nvs_get_str(nh, kt, tmp.text, &tl) == ESP_OK &&
                tmp.date[0] && tmp.text[0]) {
                s_memos[s_memo_count++] = tmp;
            }
        }
    }
    nvs_close(nh);
}

static void save_memos_nvs(void)
{
    nvs_handle_t nh = 0;
    if (nvs_open(kCalNvsNs, NVS_READWRITE, &nh) != ESP_OK) return;
    if (s_memo_count < 0) s_memo_count = 0;
    if (s_memo_count > kMaxMemos) s_memo_count = kMaxMemos;
    if (nvs_set_u8(nh, "cnt", (uint8_t)s_memo_count) == ESP_OK) {
        for (int i = 0; i < s_memo_count; ++i) {
            char kd[16], kt[16];
            snprintf(kd, sizeof(kd), "d%u", (unsigned)(i & 0x1F));
            snprintf(kt, sizeof(kt), "t%u", (unsigned)(i & 0x1F));
            (void)nvs_set_str(nh, kd, s_memos[i].date);
            (void)nvs_set_str(nh, kt, s_memos[i].text);
        }
        for (int i = s_memo_count; i < kMaxMemos; ++i) {
            char kd[16], kt[16];
            snprintf(kd, sizeof(kd), "d%u", (unsigned)(i & 0x1F));
            snprintf(kt, sizeof(kt), "t%u", (unsigned)(i & 0x1F));
            (void)nvs_erase_key(nh, kd);
            (void)nvs_erase_key(nh, kt);
        }
        (void)nvs_commit(nh);
    }
    nvs_close(nh);
}

static const char *find_memo(int y, int m, int d)
{
    char key[24];
    format_date_key(y, m, d, key, sizeof(key));
    for (int i = 0; i < s_memo_count; ++i) {
        if (strcmp(s_memos[i].date, key) == 0) return s_memos[i].text;
    }
    return nullptr;
}

static void on_cal_memo_confirmed(const char *text, void *ctx)
{
    (void)ctx;
    char key[24];
    format_date_key(s_view_year, s_view_month, s_sel_day, key, sizeof(key));
    int found = -1;
    for (int i = 0; i < s_memo_count; ++i) {
        if (strcmp(s_memos[i].date, key) == 0) { found = i; break; }
    }
    if (!text || !text[0]) {
        if (found >= 0) {
            for (int j = found; j + 1 < s_memo_count; ++j) s_memos[j] = s_memos[j + 1];
            s_memo_count--;
            save_memos_nvs();
        }
        return;
    }
    if (found >= 0) {
        copy_utf8_safe_cal(s_memos[found].text, sizeof(s_memos[found].text), text);
    } else if (s_memo_count < kMaxMemos) {
        snprintf(s_memos[s_memo_count].date, sizeof(s_memos[s_memo_count].date), "%s", key);
        copy_utf8_safe_cal(s_memos[s_memo_count].text, sizeof(s_memos[s_memo_count].text), text);
        s_memo_count++;
    } else {
        /* Overwrite oldest */
        for (int j = 0; j + 1 < kMaxMemos; ++j) s_memos[j] = s_memos[j + 1];
        snprintf(s_memos[kMaxMemos - 1].date, sizeof(s_memos[kMaxMemos - 1].date), "%s", key);
        copy_utf8_safe_cal(s_memos[kMaxMemos - 1].text, sizeof(s_memos[kMaxMemos - 1].text), text);
    }
    save_memos_nvs();
}

static void sync_today(void)
{
    struct tm ltm{};
    if (muse_clock_local(&ltm)) {
        const int y = ltm.tm_year + 1900;
        const int m = ltm.tm_mon + 1;
        const int d = ltm.tm_mday;
        if (y >= 2023 && y <= kMaxViewYear && m >= 1 && m <= 12 &&
            d >= 1 && d <= days_in_month(y, m)) {
            s_today_year = y;
            s_today_month = m;
            s_today_day = d;
        }
    }
    s_view_year = s_today_year;
    s_view_month = s_today_month;
    s_sel_day = s_today_day;
}

}  // namespace

void calendar_open(void)
{
    s_from_toolbox = false;
    load_memos_nvs();
    sync_today();
    s_open.store(true, std::memory_order_release);
    s_last_tick_hour = -1;
    s_last_tick_mday = -1;
    navigation_changed();
    request_draw();
}

void calendar_open_from_toolbox(void)
{
    calendar_open();
    s_from_toolbox = true;
}

void calendar_close(void)
{
    if (toolbox_kbd::modal().isOpen()) toolbox_kbd::modal().close(true);
    s_open.store(false, std::memory_order_release);
    if (s_from_toolbox) {
        s_from_toolbox = false;
        toolbox_open();
    }
    navigation_changed();
    request_draw();
}

bool calendar_is_open(void) { return s_open.load(std::memory_order_acquire); }

void calendar_screen(Screen &screen)
{
    (void)screen;
    auto *t = target();
    if (!t) return;
    const int W = g_w, H = g_h;
    if (toolbox_kbd::modal().isOpen()) {
        toolbox_kbd::modal().draw(t, W, H);
        return;
    }
    const CalendarLayout L = compute_calendar_layout(W, H, s_view_year, s_view_month);
    Paint ink = Paint::solid(Color::Black);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    /* Merged Single Header: [Back]  < 2026年 12月 >  [Today Icon] */
    const int hcy = L.hdr_h / 2;
    toolbox_kbd::draw_vec_back(t, 16, hcy, Color::Black);
    draw_vec_chevron_left(t, L.prev_cx, hcy, Color::Black);
    char ym[48];
    snprintf(ym, sizeof(ym), "%d年 %d月", s_view_year, s_view_month);
    draw_text_centered(L.nav_cx, L.landscape ? (hcy - 11) : (hcy - 15),
                       L.landscape ? FONT_M20 : FONT_M28, ym);
    draw_vec_chevron_right(t, L.next_cx, hcy, Color::Black);
    draw_vec_today(t, W - 30, hcy, Color::Black);

    t->fill(Rect{0, (int16_t)L.hdr_h, (int16_t)W, 2}, ink);
    if (L.landscape) {
        t->fill(Rect{(int16_t)L.split_x, (int16_t)L.hdr_h, 1, (int16_t)(L.footer_y - L.hdr_h)}, ink);
    }

    /* Shared Editorial Month Grid (dynamic 5/6 rows, weekend tint, today pill, holiday/term labels, memo icon) */
    MonthGridStyle gst{};
    gst.gx0 = L.gx0;
    gst.dow_y = L.dow_y;
    gst.grid_top = L.grid_top;
    gst.col_w = L.cw;
    gst.row_h = L.ch;
    gst.dow_h = L.dow_h;
    gst.landscape = L.landscape;
    gst.today_y = s_today_year;
    gst.today_m = s_today_month;
    gst.today_d = s_today_day;
    gst.sel_day = s_sel_day;
    gst.show_memos = true;
    gst.show_solar_term = true;
    draw_month_grid(t, s_view_year, s_view_month, gst);

    /* Minimal Selected Date Detail Section (no redundant YYYY/MM, weekday type, or tutorial hint) */
    if (!L.landscape) {
        t->fill(Rect{24, (int16_t)(L.detail_y - 6), (int16_t)(W - 48), 1}, ink);
    }
    const int sel_wd = calc_wday(s_view_year, s_view_month, s_sel_day);
    sticky_lunar::LunarDate sel_ld = sticky_lunar::gregorianToLunar(s_view_year, s_view_month, s_sel_day);
    char lbuf[48] = {};
    if (sel_ld.valid) {
        sticky_lunar::formatLunarZh(sel_ld, lbuf, sizeof(lbuf));
    }

    const int dx = L.detail_x + (L.landscape ? 18 : 24);
    const int dw = std::max(80, L.detail_w - (L.landscape ? 36 : 48));
    const int title_w = std::max(60, dw - 44);
    char dtitle[80];
    if (!L.landscape && lbuf[0]) {
        snprintf(dtitle, sizeof(dtitle), "%d日 星期%s  %s", s_sel_day, kWdayZh[sel_wd], lbuf);
    } else {
        snprintf(dtitle, sizeof(dtitle), "%d日 星期%s", s_sel_day, kWdayZh[sel_wd]);
    }
    char tfit[80];
    fit_utf8_text(FONT_M20, dtitle, title_w, tfit, sizeof(tfit));
    draw_text(dx, L.detail_y + (L.landscape ? 14 : 12), FONT_M20, tfit);

    toolbox_kbd::draw_vec_edit(t, W - 34, L.detail_y + (L.landscape ? 24 : 22), Color::Black);

    int cur_y = L.detail_y + (L.landscape ? 46 : 48);
    if (L.landscape && lbuf[0]) {
        char lfit[64];
        fit_utf8_text(FONT_M16, lbuf, dw, lfit, sizeof(lfit));
        draw_text(dx, cur_y, FONT_M16, lfit);
        cur_y += 26;
    }
    const char *hol = lookup_tw_holiday(s_view_year, s_view_month, s_sel_day, sel_ld);
    const char *term = lookup_solar_term(s_view_month, s_sel_day);
    if (hol || term) {
        char badge[64] = {};
        if (hol && term) snprintf(badge, sizeof(badge), "%s  %s", hol, term);
        else snprintf(badge, sizeof(badge), "%s", hol ? hol : term);
        char bfit[80];
        fit_utf8_text(FONT_M16, badge, dw, bfit, sizeof(bfit));
        draw_text(dx, cur_y, FONT_M16, bfit);
        cur_y += 28;
    }

    const char *memo = find_memo(s_view_year, s_view_month, s_sel_day);
    if (memo && memo[0]) {
        draw_vec_memo_badge(t, dx, cur_y + 4, Color::Black);
        const int mw = std::max(60, dw - 16);
        const int m_avail = std::max(28, L.footer_y - cur_y - 6);
        FontId mf = (wrapped_lines(mw, FONT_M20, memo) * (line_height(FONT_M20) + 6) <= m_avail)
                        ? FONT_M20 : FONT_M16;
        int mstep = std::max(1, line_height(mf) + 4);
        draw_wrapped(dx + 16, cur_y, mw, mf, memo, std::max(1, m_avail / mstep), 4, false);
    }

    /* Bottom SHT40 Indoor Environment Strip — reuses sleep-calendar temp & hum icons */
    t->fill(Rect{24, (int16_t)L.footer_y, (int16_t)(W - 48), 1}, ink);
    float in_t = 0.0f, in_rh = 0.0f;
    int16_t temp_x10 = INT16_MIN, rh_x10 = INT16_MIN;
    if (sticky_sht40_get_cached(&in_t, &in_rh, false)) {
        if (std::isfinite(in_t)) {
            const float ct = std::clamp(in_t, -40.0f, 85.0f);
            temp_x10 = (int16_t)(ct >= 0.0f ? (ct * 10.0f + 0.5f) : (ct * 10.0f - 0.5f));
        }
        if (std::isfinite(in_rh)) {
            const float crh = std::clamp(in_rh, 0.0f, 100.0f);
            rh_x10 = (int16_t)(crh * 10.0f + 0.5f);
        }
    }
    draw_env_readings(W / 2, L.landscape ? (H - 36) : (H - 42), 0, temp_x10, rh_x10, true);
}

bool calendar_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (toolbox_kbd::modal().isOpen()) {
        return toolbox_kbd::modal().touch(x, y, down, is_move, now_us);
    }
    if (!down || is_move) return true;
    const int W = g_w, H = g_h;
    const CalendarLayout L = compute_calendar_layout(W, H, s_view_year, s_view_month);

    if (toolbox_kbd::hit_header_back(x, y, L.hdr_h)) {
        calendar_close();
        return true;
    }
    if (y <= L.hdr_h) {
        if (x >= W - 64) {
            sync_today();
            request_draw();
            return true;
        }
        if (x >= L.prev_cx - 32 && x <= L.prev_cx + 32) {
            if (s_view_month > 1) {
                s_view_month--;
            } else if (s_view_year > kMinViewYear) {
                s_view_month = 12;
                s_view_year--;
            }
            int dim = days_in_month(s_view_year, s_view_month);
            if (s_sel_day > dim) s_sel_day = dim;
            request_draw();
            return true;
        }
        if (x >= L.next_cx - 32 && x <= L.next_cx + 32) {
            if (s_view_month < 12) {
                s_view_month++;
            } else if (s_view_year < kMaxViewYear) {
                s_view_month = 1;
                s_view_year++;
            }
            int dim = days_in_month(s_view_year, s_view_month);
            if (s_sel_day > dim) s_sel_day = dim;
            request_draw();
            return true;
        }
        return true;
    }

    if (y >= L.grid_top && y < L.grid_top + L.grid_h &&
        x >= L.gx0 && x < L.gx0 + L.cw * 7) {
        int c = (x - L.gx0) / L.cw;
        int r = (y - L.grid_top) / L.ch;
        if (c >= 0 && c < 7 && r >= 0 && r < L.rows) {
            int first_wd = calc_wday(s_view_year, s_view_month, 1);
            int d = r * 7 + c - first_wd + 1;
            int dim = days_in_month(s_view_year, s_view_month);
            if (d >= 1 && d <= dim) {
                s_sel_day = d;
                request_draw();
            }
        }
        return true;
    }

    bool hit_detail = L.landscape
        ? (x >= L.detail_x && y >= L.detail_y && y < L.footer_y)
        : (y >= L.detail_y && y < L.footer_y);
    if (hit_detail) {
        char ttl[48];
        const char *cur = find_memo(s_view_year, s_view_month, s_sel_day);
        if (!cur && s_memo_count >= kMaxMemos) {
            snprintf(ttl, sizeof(ttl), "%02d/%02d 備忘(滿20將覆蓋最舊)", s_view_month, s_sel_day);
        } else {
            snprintf(ttl, sizeof(ttl), "%02d/%02d 備忘(%d/%d)", s_view_month, s_sel_day, s_memo_count, kMaxMemos);
        }
        toolbox_kbd::modal().open(ttl, cur ? cur : "", 60,
                                  sticky_keyboard::Layer::Zhuyin, nullptr, 0,
                                  on_cal_memo_confirmed, nullptr);
        return true;
    }
    return true;
}

bool calendar_tick(void)
{
    if (!s_open.load(std::memory_order_acquire)) return false;
    struct tm ltm{};
    if (!muse_clock_local(&ltm) || (ltm.tm_year + 1900) < 2023) return false;
    static int s_last_tick_year = -1;
    static int s_last_tick_mon = -1;
    if (s_last_tick_hour == -1) {
        s_last_tick_hour = ltm.tm_hour;
        s_last_tick_mday = ltm.tm_mday;
        s_last_tick_mon = ltm.tm_mon;
        s_last_tick_year = ltm.tm_year;
        return false;
    }
    const bool date_changed = (ltm.tm_mday != s_last_tick_mday) ||
                              (ltm.tm_mon != s_last_tick_mon) ||
                              (ltm.tm_year != s_last_tick_year);
    if (!date_changed && ltm.tm_hour == s_last_tick_hour) {
        return false;
    }
    s_last_tick_hour = ltm.tm_hour;
    s_last_tick_mday = ltm.tm_mday;
    s_last_tick_mon = ltm.tm_mon;
    s_last_tick_year = ltm.tm_year;
    if (date_changed) {
        const bool viewing_today_month = (s_view_year == s_today_year && s_view_month == s_today_month);
        s_today_year = ltm.tm_year + 1900;
        s_today_month = ltm.tm_mon + 1;
        s_today_day = ltm.tm_mday;
        if (viewing_today_month) {
            s_view_year = s_today_year;
            s_view_month = s_today_month;
            s_sel_day = s_today_day;
        }
    }
    return true;
}

void calendar_draw_sleep_body(int year, int month, int day, int wday, int batt_pct,
                              int16_t temp_x10, int16_t rh_x10)
{
    (void)wday;
    (void)batt_pct; /* Low-battery alert is isolated in top-right header */
    auto *t = target();
    if (!t) return;
    const int W = g_w, H = g_h;
    const bool landscape = (W > H);
    const int cx = W / 2;
    Paint ink = Paint::solid(Color::Black);

    if (year >= 2023 && month >= 1 && month <= 12 && day >= 1 && day <= 31) {
        char ym[24];
        snprintf(ym, sizeof(ym), "%d 年 %d 月", year, month);
        sticky_lunar::LunarDate ld = sticky_lunar::gregorianToLunar(year, month, day);
        char lbuf[48] = {};
        if (ld.valid) sticky_lunar::formatLunarZh(ld, lbuf, sizeof(lbuf));
        const char *hol = lookup_tw_holiday(year, month, day, ld);
        const char *term = lookup_solar_term(month, day);
        const char *tag = hol ? hol : term;
        char rbuf[72] = {};
        if (lbuf[0] && tag) snprintf(rbuf, sizeof(rbuf), "%s  %s", lbuf, tag);
        else if (lbuf[0]) snprintf(rbuf, sizeof(rbuf), "%s", lbuf);
        else if (tag) snprintf(rbuf, sizeof(rbuf), "%s", tag);

        const int gx0 = landscape ? 20 : 24;
        const int col_w = landscape ? std::max(32, ((W * 58) / 100 - 32) / 7) : ((W - 48) / 7);
        const int dow_y = landscape ? 178 : 220;
        const int grid_top = landscape ? 210 : 262;
        const int rows = weeks_in_month(year, month);
        const int row_h = landscape ? std::max(32, (H - 12 - grid_top) / rows) : 56;

        if (!landscape) {
            draw_text(28, 184, FONT_M20, ym, Color::Black);
            if (rbuf[0]) {
                const int ym_w = text_width(FONT_M20, ym);
                const int rw_max = std::max(60, W - 56 - ym_w - 12);
                char rfit[72];
                fit_utf8_text(FONT_M16, rbuf, rw_max, rfit, sizeof(rfit));
                const int rw = text_width(FONT_M16, rfit);
                draw_text(W - 28 - rw, 188, FONT_M16, rfit, Color::Black);
            }
        } else {
            const int rx = gx0 + col_w * 7 + 20;
            const int rw_max = std::max(80, W - rx - 20);
            draw_text(rx, 178, FONT_M20, ym, Color::Black);
            if (rbuf[0]) {
                char rfit[72];
                fit_utf8_text(FONT_M16, rbuf, rw_max, rfit, sizeof(rfit));
                draw_text(rx, 204, FONT_M16, rfit, Color::Black);
            }
        }

        MonthGridStyle gst{};
        gst.gx0 = gx0;
        gst.dow_y = dow_y;
        gst.grid_top = grid_top;
        gst.col_w = col_w;
        gst.row_h = row_h;
        gst.dow_h = landscape ? 24 : 26;
        gst.landscape = landscape;
        gst.today_y = year;
        gst.today_m = month;
        gst.today_d = day;
        gst.sel_day = 0;
        gst.show_memos = false;
        gst.show_solar_term = false;
        draw_month_grid(t, year, month, gst);
    } else {
        draw_text_centered(cx, H / 2 - 20, FONT_M28, "MUSE");
    }

    /* Editorial Environment Card: Portrait (Dual-Column Bottom) vs Landscape (Right-Column Stacked) */
    const int gx0_l = 20;
    const int col_w_l = std::max(32, ((W * 58) / 100 - 32) / 7);
    const int card_x = landscape ? (gx0_l + col_w_l * 7 + 20) : 24;
    const int card_y = landscape ? 228 : 618;
    const int card_w = landscape ? std::max(140, W - card_x - 20) : (W - 48);
    const int card_h = landscape ? std::max(160, H - card_y - 12) : 152;
    t->stroke(Rect{(int16_t)card_x, (int16_t)card_y, (int16_t)card_w, (int16_t)card_h}, ink, 1, 12);
    if (landscape) {
        t->fill(Rect{(int16_t)(card_x + 16), (int16_t)(card_y + card_h / 2), (int16_t)(card_w - 32), 1}, ink);
    } else {
        t->fill(Rect{(int16_t)cx, (int16_t)(card_y + 18), 1, (int16_t)(card_h - 36)}, ink);
    }

    const int left_cx = landscape ? (card_x + card_w / 2) : (card_x + card_w / 4);
    const int out_y0 = card_y + (landscape ? 8 : 12);
    const int right_cx = landscape ? (card_x + card_w / 2) : (card_x + (card_w * 3) / 4);
    const int in_y0 = landscape ? (card_y + card_h / 2 + 8) : (card_y + 14);

    char wbuf[72] = {};
    if (weather_get_summary(wbuf, sizeof(wbuf))) {
        char tpart[16] = {}, ppart[12] = {};
        const char *deg = strstr(wbuf, "°C");
        if (deg) {
            const char *sp = deg;
            while (sp > wbuf && ((sp[-1] >= '0' && sp[-1] <= '9') || sp[-1] == '.' || sp[-1] == '-' || sp[-1] == '+')) sp--;
            if (sp < deg) {
                size_t tl = (size_t)(deg + strlen("°C") - sp);
                if (tl < sizeof(tpart)) { memcpy(tpart, sp, tl); tpart[tl] = '\0'; }
            }
        }
        const char *pop_s = strstr(wbuf, "降雨 ");
        if (pop_s) {
            pop_s += strlen("降雨 ");
            size_t pl = 0;
            while (pop_s[pl] && pop_s[pl] != ' ' && pl + 1 < sizeof(ppart)) {
                ppart[pl] = pop_s[pl];
                pl++;
            }
            ppart[pl] = '\0';
        }
        draw_weather_icon(left_cx, out_y0 + 18, 16, wbuf, Color::Black);
        if (tpart[0]) {
            int tw = 16 + text_width(FONT_M28, tpart);
            int tx = left_cx - tw / 2;
            draw_icon_temp(tx, out_y0 + 48, Color::Black);
            draw_text(tx + 16, out_y0 + 44, FONT_M28, tpart, Color::Black);
        } else {
            draw_text_centered(left_cx, out_y0 + 46, FONT_M20, "--°C", Color::Black);
        }
        if (ppart[0]) {
            int hw = 16 + text_width(FONT_M20, ppart);
            int hx = left_cx - hw / 2;
            draw_icon_hum(hx, out_y0 + 88, Color::Black);
            draw_text(hx + 16, out_y0 + 85, FONT_M20, ppart, Color::Black);
        }
    } else {
        draw_weather_icon(left_cx, out_y0 + 24, 16, nullptr, Color::Black);
        draw_text_centered(left_cx, out_y0 + 52, FONT_M20, "--°C", Color::Black);
    }

    draw_text_centered(right_cx, in_y0, FONT_M16, "室內環境", Color::Black);
    draw_env_readings(right_cx, in_y0 + 30, in_y0 + 73, temp_x10, rh_x10, false);
}

}  // namespace muse_eink
