/* Muse Native Minimalist Pomodoro Focus Timer (v2.9.16)
 * Frameless divider-line design + huge FONT_M84 countdown for 4.26" 480x800 e-ink.
 */
#include "muse_eink_pomodoro.h"
#include "muse_sticky_push.h"
#include "muse_clock.h"
#include "cJSON.h"
#include <atomic>
#include <ctime>
#include "muse_eink_util.h"
#include <cstring>
#include "taurus/sticky_toolbox_kbd.h"

#include "esp_timer.h"
#include "nvs.h"
#include <cmath>
#include <cstdio>

namespace muse_eink {
namespace {

static constexpr const char *kNvsNs = "sticky_pomo";
static constexpr int kModeSecs[3] = {25 * 60, 5 * 60, 15 * 60};
static const char *const kModeNames[3] = {"專注 25", "短休 5", "長休 15"};

static std::atomic<bool> s_open{false};
static bool s_loaded = false;
static int s_mode = 0;
static std::atomic<bool> s_running{false};
static int s_total_sec = kModeSecs[0];
static int s_remain_sec = kModeSecs[0];
static int s_completed = 0;
static int32_t s_done_ymd = 0;
static int64_t s_last_tick_us = 0;
static char s_banner[40] = "準備專注";
static char s_task_name[48] = "";
static std::atomic<bool> s_remote_dirty{false};
static SemaphoreHandle_t s_pomo_mtx = nullptr;
static portMUX_TYPE s_pomo_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void ensure_pomo_mtx(void)
{
    muse_eink_util::ensure_mutex(s_pomo_mtx, s_pomo_init_mux);
}

struct PomoGuard {
    bool locked = false;
    explicit PomoGuard(uint32_t wait_ms = 100) {
        ensure_pomo_mtx();
        if (s_pomo_mtx) locked = (xSemaphoreTake(s_pomo_mtx, pdMS_TO_TICKS(wait_ms)) == pdTRUE);
    }
    ~PomoGuard() {
        if (locked && s_pomo_mtx) xSemaphoreGive(s_pomo_mtx);
    }
};

struct PomoLayout {
    bool landscape;
    int header_h;
    int mode_y;
    int mode_h;
    int split_x;
    int ring_cx;
    int ring_cy;
    int ring_r;
    int task_x0;
    int task_x1;
    int task_y0;
    int task_y1;
    int ctrl_x0;
    int ctrl_x1;
    int ctrl_y;
    int ctrl_h;
    int ctrl_c1;
    int ctrl_c2;
    int stat_x0;
    int stat_x1;
    int stat_y;
    int stat_h;
    int reset_x1;
    int dot_cx;
    int dot_y;
};

static PomoLayout compute_pomo_layout(int W, int H)
{
    PomoLayout L{};
    L.landscape = (W > H);
    if (!L.landscape) {
        L.header_h = 66;
        L.mode_y = 66;
        L.mode_h = 54;
        L.split_x = 0;
        L.ring_cx = W / 2;
        L.ring_cy = 332;
        L.ring_r = 150;
        L.task_x0 = W / 2 - 140;
        L.task_x1 = W / 2 + 140;
        L.task_y0 = 340;
        L.task_y1 = 430;
        L.ctrl_x0 = 0;
        L.ctrl_x1 = W;
        L.ctrl_y = 546;
        L.ctrl_h = 84;
        L.ctrl_c1 = 128;
        L.ctrl_c2 = W - 128;
        L.stat_x0 = 0;
        L.stat_x1 = W;
        L.stat_y = 630;
        L.stat_h = 74;
        L.reset_x1 = 150;
        L.dot_cx = W / 2;
        L.dot_y = L.stat_y + L.stat_h + 34;
    } else {
        L.header_h = 56;
        L.mode_y = 56;
        L.mode_h = 46;
        L.split_x = W / 2;
        L.ring_cx = L.split_x / 2;
        L.ring_cy = 290;
        L.ring_r = 148;
        L.task_x0 = L.ring_cx - 140;
        L.task_x1 = L.ring_cx + 140;
        L.task_y0 = L.ring_cy + 12;
        L.task_y1 = L.ring_cy + 92;
        L.ctrl_x0 = L.split_x;
        L.ctrl_x1 = W;
        L.ctrl_y = 132;
        L.ctrl_h = 96;
        L.ctrl_c1 = L.ctrl_x0 + 110;
        L.ctrl_c2 = W - 110;
        L.stat_x0 = L.split_x;
        L.stat_x1 = W;
        L.stat_y = 248;
        L.stat_h = 76;
        L.reset_x1 = L.stat_x0 + 130;
        L.dot_cx = L.split_x + (W - L.split_x) / 2;
        L.dot_y = 376;
    }
    return L;
}

static int32_t current_local_ymd(void)
{
    int64_t utc_ms = 0;
    int16_t off_min = 480;
    uint8_t flags = 0;
    muse_clock_get(&utc_ms, &off_min, &flags);
    if (utc_ms <= 1700000000000LL) return 0;
    time_t lt = (time_t)(utc_ms / 1000LL) + (time_t)off_min * 60;
    struct tm tm_v{};
    gmtime_r(&lt, &tm_v);
    return (int32_t)((tm_v.tm_year + 1900) * 10000 + (tm_v.tm_mon + 1) * 100 + tm_v.tm_mday);
}

static void save_nvs(void);

static void check_midnight_reset_locked(void)
{
    int32_t today = current_local_ymd();
    if (today > 0 && s_done_ymd > 0 && today != s_done_ymd) {
        s_completed = 0;
        s_done_ymd = today;
        save_nvs();
    } else if (today > 0 && s_done_ymd == 0) {
        s_done_ymd = today;
    }
}

static void flush_elapsed_locked(int64_t now_us)
{
    if (!s_running.load() || s_last_tick_us <= 0 || now_us <= s_last_tick_us) return;
    int64_t el = (now_us - s_last_tick_us) / 1000000LL;
    if (el > 0) {
        if (el > 86400LL) el = 86400LL;
        s_remain_sec = (s_remain_sec > (int)el) ? (s_remain_sec - (int)el) : 0;
        s_last_tick_us = now_us;
    }
}

static void load_nvs(void)
{
    if (s_loaded) return;
    s_loaded = true;
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &nh) == ESP_OK) {
        uint8_t c = 0;
        if (nvs_get_u8(nh, "done", &c) == ESP_OK) s_completed = c;
        int32_t ymd = 0;
        if (nvs_get_i32(nh, "done_ymd", &ymd) == ESP_OK) s_done_ymd = ymd;
        size_t tlen = sizeof(s_task_name);
        if (nvs_get_str(nh, "task", s_task_name, &tlen) != ESP_OK) {
            s_task_name[0] = '\0';
        }
        s_task_name[sizeof(s_task_name) - 1] = '\0';
        nvs_close(nh);
    }
    check_midnight_reset_locked();
}

static void save_task_nvs(void)
{
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &nh) == ESP_OK) {
        nvs_set_str(nh, "task", s_task_name);
        nvs_commit(nh);
        nvs_close(nh);
    }
}

static void copy_utf8_safe(char *dst, size_t cap, const char *src)
{
    muse_eink_util::copy_utf8_safe(dst, cap, src);
}

static void on_pomo_task_confirmed(const char *text, void *ctx)
{
    (void)ctx;
    {
        PomoGuard _guard;
        if (!_guard.locked) return;
        copy_utf8_safe(s_task_name, sizeof(s_task_name), text ? text : "");
        save_task_nvs();
    }
    request_draw();
}

static void save_nvs(void)
{
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &nh) == ESP_OK) {
        nvs_set_u8(nh, "done", (uint8_t)(s_completed > 250 ? 250 : s_completed));
        if (s_done_ymd > 0) nvs_set_i32(nh, "done_ymd", s_done_ymd);
        nvs_commit(nh);
        nvs_close(nh);
    }
}

static void draw_progress_ring(freeink::ui::DisplayTarget *t, int cx, int cy, int r, float frac)
{
    Paint ink = Paint::solid(Color::Black);
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;

    /* Subtle dotted track */
    for (int deg = 0; deg < 360; deg += 4) {
        float a = ((float)deg - 90.0f) * 3.14159265f / 180.0f;
        int x = cx + (int)lroundf((float)r * cosf(a));
        int y = cy + (int)lroundf((float)r * sinf(a));
        t->fill(Rect{(int16_t)(x - 1), (int16_t)(y - 1), 2, 2}, ink);
    }

    /* Bold remaining-time arc */
    const int sweep = (int)lroundf(360.0f * frac);
    for (int deg = 0; deg <= sweep; deg += 1) {
        float a = ((float)deg - 90.0f) * 3.14159265f / 180.0f;
        int x = cx + (int)lroundf((float)r * cosf(a));
        int y = cy + (int)lroundf((float)r * sinf(a));
        t->fill(Rect{(int16_t)(x - 4), (int16_t)(y - 4), 8, 8}, ink, 4);
    }
}

}  // namespace

void pomodoro_open(void)
{
    {
        PomoGuard _guard;
        if (_guard.locked) {
            load_nvs();
            check_midnight_reset_locked();
        }
    }
    s_open.store(true, std::memory_order_release);
    navigation_changed();
    request_draw();
}

void pomodoro_close(void)
{
    if (toolbox_kbd::modal().isOpen()) toolbox_kbd::modal().close(true);
    s_open.store(false, std::memory_order_release);
    navigation_changed();
    request_draw();
}

bool pomodoro_is_open(void) { return s_open.load(std::memory_order_acquire); }
bool pomodoro_is_running(void) { return s_running.load(); }

void pomodoro_screen(Screen &screen)
{
    (void)screen;
    auto *t = target();
    if (!t) return;
    const int W = g_w, H = g_h;
    if (toolbox_kbd::modal().isOpen()) {
        toolbox_kbd::modal().draw(t, W, H);
        return;
    }

    int mode = 0, total_sec = kModeSecs[0], remain_sec = kModeSecs[0], completed = 0;
    bool running = false;
    char banner[40] = {};
    char task_name[48] = {};
    {
        PomoGuard _guard(60);
        if (!_guard.locked) return;
        mode = s_mode;
        running = s_running.load();
        total_sec = s_total_sec;
        remain_sec = s_remain_sec;
        completed = s_completed;
        copy_utf8_safe(banner, sizeof(banner), s_banner);
        copy_utf8_safe(task_name, sizeof(task_name), s_task_name);
    }

    const PomoLayout L = compute_pomo_layout(W, H);
    Paint ink = Paint::solid(Color::Black);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    /* Frameless minimalist header */
    toolbox_kbd::draw_vec_back(t, 16, L.header_h / 2, Color::Black);
    draw_text_centered(W / 2, L.landscape ? 12 : 16, FONT_M28, "番茄鐘");
    t->fill(Rect{0, (int16_t)L.header_h, (int16_t)W, 2}, ink);

    /* 3-mode tab bar with inverted highlight on active mode */
    const int mw = W / 3;
    for (int i = 0; i < 3; ++i) {
        const int x0 = i * mw;
        const int tw = (i == 2) ? (W - x0) : mw;
        const bool active = (i == mode);
        if (active) {
            t->fill(Rect{(int16_t)x0, (int16_t)L.mode_y, (int16_t)tw, (int16_t)L.mode_h}, ink);
        }
        draw_text_centered(x0 + tw / 2, L.mode_y + (L.landscape ? 11 : 14), FONT_M20, kModeNames[i],
                           active ? Color::White : Color::Black);
    }
    t->fill(Rect{0, (int16_t)(L.mode_y + L.mode_h), (int16_t)W, 1}, ink);
    if (L.landscape) {
        t->fill(Rect{(int16_t)L.split_x, (int16_t)(L.mode_y + L.mode_h),
                     1, (int16_t)(H - L.mode_y - L.mode_h)}, ink);
    }

    /* Large circular progress ring + huge FONT_M84 countdown */
    const float frac = (total_sec > 0) ? ((float)remain_sec / (float)total_sec) : 0.0f;
    draw_progress_ring(t, L.ring_cx, L.ring_cy, L.ring_r, frac);

    const int disp_rem = (remain_sec > 0) ? remain_sec : 0;
    char clk[16];
    snprintf(clk, sizeof(clk), "%02d:%02d", disp_rem / 60, disp_rem % 60);
    const FontId clk_font = (disp_rem >= 6000) ? FONT_M36 : FONT_M84;
    draw_text_centered(L.ring_cx, L.ring_cy - (disp_rem >= 6000 ? 30 : 62), clk_font, clk);
    const char *sub_lbl = task_name[0] ? task_name : banner;
    char fit_sub[48];
    fit_utf8_text(FONT_M20, sub_lbl, 210, fit_sub, sizeof(fit_sub));
    draw_text_centered(L.ring_cx, L.ring_cy + 58, FONT_M20, fit_sub);
    toolbox_kbd::draw_vec_edit(t, L.ring_cx + text_width(FONT_M20, fit_sub) / 2 + 20, L.ring_cy + 69, Color::Black);

    /* Frameless 3-column action bar separated by hairlines */
    const int cw = L.ctrl_x1 - L.ctrl_x0;
    t->fill(Rect{(int16_t)L.ctrl_x0, (int16_t)L.ctrl_y, (int16_t)cw, 2}, ink);
    t->fill(Rect{(int16_t)L.ctrl_c1, (int16_t)L.ctrl_y, 1, (int16_t)L.ctrl_h}, ink);
    t->fill(Rect{(int16_t)L.ctrl_c2, (int16_t)L.ctrl_y, 1, (int16_t)L.ctrl_h}, ink);

    const Color adj_col = running ? Color::DarkGray : Color::Black;
    draw_text_centered(L.ctrl_x0 + (L.ctrl_c1 - L.ctrl_x0) / 2, L.ctrl_y + (L.ctrl_h - 24) / 2, FONT_M20, "-5 分", adj_col);
    if (running) {
        t->fill(Rect{(int16_t)(L.ctrl_c1 + 1), (int16_t)(L.ctrl_y + 2),
                     (int16_t)(L.ctrl_c2 - L.ctrl_c1 - 1), (int16_t)(L.ctrl_h - 2)}, ink);
    }
    draw_text_centered(L.ctrl_c1 + (L.ctrl_c2 - L.ctrl_c1) / 2, L.ctrl_y + (L.ctrl_h - 32) / 2,
                       FONT_M28, running ? "暫停" : "開始專注",
                       running ? Color::White : Color::Black);
    draw_text_centered(L.ctrl_c2 + (L.ctrl_x1 - L.ctrl_c2) / 2, L.ctrl_y + (L.ctrl_h - 24) / 2, FONT_M20, "+5 分", adj_col);

    /* Frameless 2-column footer: Reset | Completed count */
    const int sw = L.stat_x1 - L.stat_x0;
    t->fill(Rect{(int16_t)L.stat_x0, (int16_t)L.stat_y, (int16_t)sw, 1}, ink);
    t->fill(Rect{(int16_t)L.reset_x1, (int16_t)L.stat_y, 1, (int16_t)L.stat_h}, ink);
    draw_text_centered(L.stat_x0 + (L.reset_x1 - L.stat_x0) / 2, L.stat_y + (L.stat_h - 24) / 2, FONT_M20, "重設");

    char stat[40];
    snprintf(stat, sizeof(stat), "今日完成 %d 顆番茄", completed);
    draw_text_centered(L.reset_x1 + (L.stat_x1 - L.reset_x1) / 2, L.stat_y + (L.stat_h - 24) / 2, FONT_M20, stat);
    t->fill(Rect{(int16_t)L.stat_x0, (int16_t)(L.stat_y + L.stat_h), (int16_t)sw, 1}, ink);

    /* Minimal tomato dots */
    const int show_dots = (completed > 8) ? 8 : completed;
    const int dot_gap = L.landscape ? 32 : 30;
    const int dot_x0 = L.dot_cx - (7 * dot_gap) / 2;
    for (int i = 0; i < 8; ++i) {
        Rect dr{(int16_t)(dot_x0 + i * dot_gap - 6), (int16_t)(L.dot_y - 6), 12, 12};
        if (i < show_dots) {
            t->fill(dr, ink, 6);
        } else {
            t->stroke(dr, ink, 2, 6);
        }
    }
}

bool pomodoro_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (toolbox_kbd::modal().isOpen()) {
        return toolbox_kbd::modal().touch(x, y, down, is_move, now_us);
    }
    if (!down || is_move) return true;
    const int W = g_w, H = g_h;
    const PomoLayout L = compute_pomo_layout(W, H);
    if (toolbox_kbd::hit_header_back(x, y, L.header_h)) {
        pomodoro_close();
        return true;
    }
    if (y >= L.mode_y && y <= L.mode_y + L.mode_h && W > 0) {
        int idx = (x * 3) / W;
        if (idx < 0) idx = 0;
        if (idx > 2) idx = 2;
        bool updated = false;
        {
            PomoGuard _guard;
            if (_guard.locked) {
                s_mode = idx;
                s_running.store(false);
                s_total_sec = kModeSecs[idx];
                s_remain_sec = kModeSecs[idx];
                snprintf(s_banner, sizeof(s_banner), "%s 模式", kModeNames[idx]);
                updated = true;
            }
        }
        if (updated) request_draw();
        return true;
    }
    if (y >= L.ctrl_y && y <= L.ctrl_y + L.ctrl_h && x >= L.ctrl_x0 && x <= L.ctrl_x1) {
        bool need_draw = false;
        {
            PomoGuard _guard;
            if (_guard.locked) {
                const bool running = s_running.load();
                if (x < L.ctrl_c1 && !running) {
                    s_total_sec = (s_total_sec > 300) ? (s_total_sec - 300) : 60;
                    s_remain_sec = s_total_sec;
                    need_draw = true;
                } else if (x >= L.ctrl_c1 && x <= L.ctrl_c2) {
                    const bool next_run = !running;
                    if (!next_run) flush_elapsed_locked(now_us);
                    s_running.store(next_run);
                    s_last_tick_us = now_us;
                    snprintf(s_banner, sizeof(s_banner), next_run ? "專注計時中" : "已暫停");
                    need_draw = true;
                } else if (x > L.ctrl_c2 && !running) {
                    s_total_sec = (s_total_sec < 90 * 60) ? (s_total_sec + 300) : 90 * 60;
                    s_remain_sec = s_total_sec;
                    need_draw = true;
                }
            }
        }
        if (need_draw) request_draw();
        return true;
    }
    if (y >= L.task_y0 && y <= L.task_y1 && x >= L.task_x0 && x <= L.task_x1) {
        char task_snap[48] = {};
        {
            PomoGuard _guard;
            if (_guard.locked) copy_utf8_safe(task_snap, sizeof(task_snap), s_task_name);
        }
        toolbox_kbd::modal().open("設定專注任務", task_snap, 40,
                                  sticky_keyboard::Layer::Zhuyin, nullptr, 0,
                                  on_pomo_task_confirmed, nullptr);
        return true;
    }
    if (y >= L.stat_y && y <= L.stat_y + L.stat_h && x >= L.stat_x0 && x < L.reset_x1) {
        bool updated = false;
        {
            PomoGuard _guard;
            if (_guard.locked) {
                s_running.store(false);
                s_remain_sec = s_total_sec;
                snprintf(s_banner, sizeof(s_banner), "已重設");
                updated = true;
            }
        }
        if (updated) request_draw();
        return true;
    }
    return true;
}

bool pomodoro_tick(void)
{
    PomoGuard _guard(20);
    if (!_guard.locked) return false;
    int prev_comp = s_completed;
    check_midnight_reset_locked();
    if (s_completed != prev_comp) s_remote_dirty.store(true);
    if (s_remote_dirty.exchange(false)) {
        return true;
    }
    if (!s_running.load()) return false;
    int64_t now_us = esp_timer_get_time();
    if (s_last_tick_us == 0 || now_us < s_last_tick_us) {
        s_last_tick_us = now_us;
        return false;
    }
    int64_t elapsed_sec = (now_us - s_last_tick_us) / 1000000LL;
    const int64_t cadence = (s_remain_sec <= 60) ? 5LL : 15LL;
    if (elapsed_sec < cadence) return false;
    if (elapsed_sec > 86400LL) elapsed_sec = 86400LL;

    s_last_tick_us += elapsed_sec * 1000000LL;
    s_remain_sec -= (int)elapsed_sec;
    if (s_remain_sec <= 0) {
        s_remain_sec = 0;
        s_running.store(false);
        if (s_mode == 0) {
            check_midnight_reset_locked();
            s_completed++;
            save_nvs();
            snprintf(s_banner, sizeof(s_banner), "完成！休息一下");
        } else {
            snprintf(s_banner, sizeof(s_banner), "休息結束");
        }
        sticky_buzzer_beep_async(180);
        request_draw();
        return true;
    }
    return true;
}

}  // namespace muse_eink


extern "C" cJSON *muse_eink_pomo_ctrl_json(cJSON *params, const char **err_code, const char **err_msg)
{
    using namespace muse_eink;
    bool notify_ui = false;
    cJSON *out = nullptr;
    {
        PomoGuard _guard;
        if (!_guard.locked) {
            if (err_code) *err_code = "busy";
            if (err_msg) *err_msg = "pomodoro lock timeout";
            return nullptr;
        }
        load_nvs();
        cJSON *op_j = params ? cJSON_GetObjectItem(params, "op") : nullptr;
        const char *op = (cJSON_IsString(op_j) && op_j->valuestring) ? op_j->valuestring : "status";

        if (strcmp(op, "status") == 0) {
            check_midnight_reset_locked();
        } else if (strcmp(op, "start") == 0) {
            cJSON *mj = params ? cJSON_GetObjectItem(params, "min") : nullptr;
            if (cJSON_IsNumber(mj) && mj->valueint >= 1 && mj->valueint <= 90) {
                s_total_sec = mj->valueint * 60;
                s_remain_sec = s_total_sec;
            } else {
                if (s_total_sec <= 0) s_total_sec = kModeSecs[0];
                if (s_remain_sec <= 0) s_remain_sec = s_total_sec;
            }
            cJSON *tj = params ? cJSON_GetObjectItem(params, "task") : nullptr;
            if (cJSON_IsString(tj) && tj->valuestring) {
                copy_utf8_safe(s_task_name, sizeof(s_task_name), tj->valuestring);
                save_task_nvs();
            }
            s_running.store(true);
            s_last_tick_us = esp_timer_get_time();
            snprintf(s_banner, sizeof(s_banner), "專注進行中");
            s_remote_dirty.store(true);
            notify_ui = true;
        } else if (strcmp(op, "pause") == 0 || strcmp(op, "stop") == 0) {
            flush_elapsed_locked(esp_timer_get_time());
            s_running.store(false);
            snprintf(s_banner, sizeof(s_banner), "已暫停");
            s_remote_dirty.store(true);
            notify_ui = true;
        } else if (strcmp(op, "reset") == 0) {
            s_running.store(false);
            s_remain_sec = s_total_sec;
            snprintf(s_banner, sizeof(s_banner), "準備專注");
            s_remote_dirty.store(true);
            notify_ui = true;
        } else if (strcmp(op, "set") == 0) {
            cJSON *md = params ? cJSON_GetObjectItem(params, "mode") : nullptr;
            if (cJSON_IsNumber(md) && md->valueint >= 0 && md->valueint <= 2) {
                s_mode = md->valueint;
                s_total_sec = kModeSecs[s_mode];
                s_remain_sec = s_total_sec;
                s_running.store(false);
            }
            cJSON *mj = params ? cJSON_GetObjectItem(params, "min") : nullptr;
            if (cJSON_IsNumber(mj) && mj->valueint >= 1 && mj->valueint <= 90) {
                s_total_sec = mj->valueint * 60;
                s_remain_sec = s_total_sec;
                s_running.store(false);
            }
            cJSON *tj = params ? cJSON_GetObjectItem(params, "task") : nullptr;
            if (cJSON_IsString(tj) && tj->valuestring) {
                copy_utf8_safe(s_task_name, sizeof(s_task_name), tj->valuestring);
                save_task_nvs();
            }
            s_remote_dirty.store(true);
            notify_ui = true;
        } else {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "op must be status|start|pause|stop|reset|set";
            return nullptr;
        }

        out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddNumberToObject(out, "run", s_running.load() ? 1 : 0);
        cJSON_AddNumberToObject(out, "m", s_mode);
        cJSON_AddNumberToObject(out, "rem", s_remain_sec);
        cJSON_AddNumberToObject(out, "tot", s_total_sec);
        cJSON_AddNumberToObject(out, "done", s_completed);
        cJSON_AddStringToObject(out, "task", s_task_name);
    }
    if (notify_ui && s_open.load(std::memory_order_acquire)) request_draw();
    return out;
}
