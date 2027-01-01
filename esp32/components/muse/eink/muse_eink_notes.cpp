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
#include "taurus/sticky_flash_assets.h"
#include "taurus/sticky_handwriting.h"
#include "taurus/sticky_toolbox_kbd.h"
#include <sys/stat.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "nvs.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "muse_eink_util.h"

namespace muse_eink {
namespace {

static constexpr const char *kNvsNs = "sticky_note";
static constexpr int kSlotCount = 4;
static constexpr int kMaxSegs = 2048;
static constexpr int kStampCount = 6;
static constexpr uint8_t kSegFlagErase = 0x01;

struct InkSeg {
    int16_t x0, y0, x1, y1;
    uint8_t thick;
    uint8_t flags;
    uint16_t stroke_id;
};

static const char *const kStamps[kStampCount] = {
    "記得吃藥",
    "開會勿擾",
    "外出辦事",
    "下班採買",
    "待回電",
    "今日待辦",
};

static std::atomic<bool> s_open{false};
static std::atomic<bool> s_loaded{false};
static bool s_view_grid = true;
static bool s_tag_popup = false;
static int s_slot = 0;
static int s_pen_thick = 4;
static bool s_eraser_mode = false;
static uint8_t s_bg_mode[kSlotCount] = {0, 0, 0, 0};
static uint16_t s_ink_w[kSlotCount] = {0, 0, 0, 0};
static uint16_t s_ink_h[kSlotCount] = {0, 0, 0, 0};
static uint16_t s_cur_stroke[kSlotCount] = {1, 1, 1, 1};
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
static SemaphoreHandle_t s_notes_io_mtx = nullptr;
static portMUX_TYPE s_notes_io_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_has_bg_nvs[kSlotCount] = {false, false, false, false};
static std::atomic<bool> s_dirty_remote{false};
static std::atomic<int> s_remote_open_slot{-1};

static InkSeg *ensure_segs(void)
{
    InkSeg *cur = __atomic_load_n(&s_segs, __ATOMIC_ACQUIRE);
    if (cur) return cur;
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_notes_io_mtx, s_notes_io_mux);
    if (mtx) xSemaphoreTake(mtx, portMAX_DELAY);
    cur = __atomic_load_n(&s_segs, __ATOMIC_ACQUIRE);
    if (!cur) {
        InkSeg *mem = (InkSeg *)heap_caps_calloc((size_t)(kSlotCount * kMaxSegs), sizeof(InkSeg),
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!mem) {
            mem = (InkSeg *)calloc((size_t)(kSlotCount * kMaxSegs), sizeof(InkSeg));
        }
        __atomic_store_n(&s_segs, mem, __ATOMIC_RELEASE);
        cur = mem;
    }
    if (mtx) xSemaphoreGive(mtx);
    return cur;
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
    muse_eink_util::copy_utf8_safe(dst, cap, src);
}

static constexpr const char *kNotesInkDir = "/storage/notes";

struct __attribute__((packed)) NotesInkHdr {
    char magic[4]; /* "NIN2" (legacy "NINK" supported on load) */
    uint16_t w;
    uint16_t h;
    uint16_t count;
    uint16_t reserved; /* low 2 bits: bg_mode */
};

struct InkSegV1 {
    int16_t x0, y0, x1, y1;
    uint8_t thick;
};
static_assert(sizeof(InkSegV1) == 10, "Legacy InkSegV1 size mismatch");
static_assert(sizeof(InkSeg) == 12, "InkSeg size mismatch");

struct NotesToolbarLayout {
    int seg_x, seg_y, seg_w, seg_h, half;
    int tag_x, tag_w;
    int btn_w, btn_gap;
    int tool_x, size_x, grid_x;
};

static NotesToolbarLayout compute_toolbar(const NotesLayout &L)
{
    NotesToolbarLayout tb = {};
    tb.seg_y = L.bar_y + 9;
    tb.seg_h = L.bar_h - 18;
    tb.seg_x = 10;
    tb.seg_w = L.is_land ? 148 : 132;
    tb.half = tb.seg_w / 2;
    tb.tag_w = L.is_land ? 96 : 82;
    tb.tag_x = L.W - tb.tag_w - 10;
    tb.btn_gap = L.is_land ? 10 : 6;
    const int mid_l = tb.seg_x + tb.seg_w + tb.btn_gap;
    const int mid_r = tb.tag_x - tb.btn_gap;
    const int avail = std::max(60, mid_r - mid_l - 2 * tb.btn_gap);
    tb.btn_w = std::min(120, avail / 3);
    const int total_mid = tb.btn_w * 3 + tb.btn_gap * 2;
    const int start_x = mid_l + std::max(0, (mid_r - mid_l - total_mid) / 2);
    tb.tool_x = start_x;
    tb.size_x = start_x + tb.btn_w + tb.btn_gap;
    tb.grid_x = start_x + 2 * (tb.btn_w + tb.btn_gap);
    return tb;
}

static void save_bg_nvs(int idx)
{
    if (idx < 0 || idx >= kSlotCount) return;
    uint8_t bg = 0;
    portENTER_CRITICAL(&s_notes_mux);
    bg = s_bg_mode[idx];
    portEXIT_CRITICAL(&s_notes_mux);
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &nh) != ESP_OK) return;
    char key[12];
    snprintf(key, sizeof(key), "g%d", idx);
    nvs_set_u8(nh, key, bg);
    nvs_commit(nh);
    nvs_close(nh);
}

static void save_ink_slot_disk(int slot)
{
    if (slot < 0 || slot >= kSlotCount) return;
    if (!sticky_flash_assets::ensureMounted()) return;
    mkdir(kNotesInkDir, 0755);
    char path[64];
    snprintf(path, sizeof(path), "%s/s%d.ink", kNotesInkDir, slot);

    InkSeg *tmp = nullptr;
    int cnt = 0;
    uint16_t ref_w = 0, ref_h = 0;
    uint8_t bg = 0;
    /* v3.0.22 P1-13: Never call heap allocator or 24KB memcpy inside portENTER_CRITICAL (interrupts disabled). */
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_notes_io_mtx, s_notes_io_mux);
    if (mtx) xSemaphoreTake(mtx, portMAX_DELAY);
    portENTER_CRITICAL(&s_notes_mux);
    cnt = s_seg_cnt[slot];
    if (cnt > kMaxSegs) cnt = kMaxSegs;
    ref_w = s_ink_w[slot];
    ref_h = s_ink_h[slot];
    bg = s_bg_mode[slot];
    portEXIT_CRITICAL(&s_notes_mux);
    if (cnt > 0 && s_segs) {
        tmp = static_cast<InkSeg *>(muse_eink_util::psram_malloc((size_t)cnt * sizeof(InkSeg)));
        if (!tmp) tmp = static_cast<InkSeg *>(malloc((size_t)cnt * sizeof(InkSeg)));
        if (tmp) {
            portENTER_CRITICAL(&s_notes_mux);
            int cur_cnt = s_seg_cnt[slot];
            portEXIT_CRITICAL(&s_notes_mux);
            if (cur_cnt < 0) cur_cnt = 0;
            if (cur_cnt > kMaxSegs) cur_cnt = kMaxSegs;
            int copy_cnt = std::min(cnt, cur_cnt);
            if (copy_cnt > 0) memcpy(tmp, s_segs + slot * kMaxSegs, (size_t)copy_cnt * sizeof(InkSeg));
            cnt = copy_cnt;
        }
    }
    if (mtx) xSemaphoreGive(mtx);

    if (cnt <= 0) {
        remove(path);
        if (tmp) free(tmp);
        return;
    }
    if (!tmp) return;

    const size_t total = sizeof(NotesInkHdr) + (size_t)cnt * sizeof(InkSeg);
    uint8_t *blob = static_cast<uint8_t *>(muse_eink_util::psram_malloc(total));
    if (!blob) blob = static_cast<uint8_t *>(malloc(total));
    if (blob) {
        NotesInkHdr hdr{};
        memcpy(hdr.magic, "NIN2", 4);
        hdr.w = ref_w > 0 ? ref_w : (uint16_t)(g_w > 0 ? g_w : 480);
        hdr.h = ref_h > 0 ? ref_h : (uint16_t)(g_h > 0 ? g_h : 800);
        hdr.count = (uint16_t)cnt;
        hdr.reserved = (uint16_t)(bg & 0x03);
        memcpy(blob, &hdr, sizeof(hdr));
        memcpy(blob + sizeof(hdr), tmp, (size_t)cnt * sizeof(InkSeg));
        sticky_flash_assets::writeFileAtomic(path, blob, total);
        free(blob);
    }
    free(tmp);
}

static void load_ink_all_disk(void)
{
    if (!sticky_flash_assets::ensureMounted()) return;
    for (int i = 0; i < kSlotCount; ++i) {
        char path[64];
        snprintf(path, sizeof(path), "%s/s%d.ink", kNotesInkDir, i);
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        NotesInkHdr hdr{};
        if (fread(&hdr, 1, sizeof(hdr), fp) == sizeof(hdr) &&
            hdr.count > 0 && hdr.count <= kMaxSegs) {
            const bool is_v2 = (memcmp(hdr.magic, "NIN2", 4) == 0);
            const bool is_v1 = (memcmp(hdr.magic, "NINK", 4) == 0);
            InkSeg *segs = (is_v2 || is_v1) ? ensure_segs() : nullptr;
            if (segs && is_v2) {
                InkSeg *tmp = static_cast<InkSeg *>(muse_eink_util::psram_malloc((size_t)hdr.count * sizeof(InkSeg)));
                if (!tmp) tmp = static_cast<InkSeg *>(malloc((size_t)hdr.count * sizeof(InkSeg)));
                if (tmp) {
                    if (fread(tmp, sizeof(InkSeg), hdr.count, fp) == hdr.count) {
                        uint16_t max_sid = 0;
                        for (uint16_t k = 0; k < hdr.count; ++k) {
                            if (tmp[k].stroke_id > max_sid) max_sid = tmp[k].stroke_id;
                        }
                        portENTER_CRITICAL(&s_notes_mux);
                        s_seg_cnt[i] = 0;
                        portEXIT_CRITICAL(&s_notes_mux);
                        memcpy(segs + i * kMaxSegs, tmp, (size_t)hdr.count * sizeof(InkSeg));
                        portENTER_CRITICAL(&s_notes_mux);
                        s_seg_cnt[i] = hdr.count;
                        s_ink_w[i] = hdr.w;
                        s_ink_h[i] = hdr.h;
                        s_cur_stroke[i] = (uint16_t)(max_sid + 1);
                        if (s_cur_stroke[i] == 0) s_cur_stroke[i] = 1;
                        if (!s_has_bg_nvs[i] && s_bg_mode[i] == 0 && (hdr.reserved & 0x03) <= 2) {
                            s_bg_mode[i] = (uint8_t)(hdr.reserved & 0x03);
                        }
                        portEXIT_CRITICAL(&s_notes_mux);
                    }
                    free(tmp);
                }
            } else if (segs && is_v1) {
                InkSegV1 *tmp1 = static_cast<InkSegV1 *>(muse_eink_util::psram_malloc((size_t)hdr.count * sizeof(InkSegV1)));
                if (!tmp1) tmp1 = static_cast<InkSegV1 *>(malloc((size_t)hdr.count * sizeof(InkSegV1)));
                if (tmp1) {
                    if (fread(tmp1, sizeof(InkSegV1), hdr.count, fp) == hdr.count) {
                        portENTER_CRITICAL(&s_notes_mux);
                        s_seg_cnt[i] = 0;
                        portEXIT_CRITICAL(&s_notes_mux);
                        InkSeg *dst = segs + i * kMaxSegs;
                        for (uint16_t k = 0; k < hdr.count; ++k) {
                            dst[k] = InkSeg{tmp1[k].x0, tmp1[k].y0, tmp1[k].x1, tmp1[k].y1,
                                            tmp1[k].thick, 0, (uint16_t)(k + 1)};
                        }
                        portENTER_CRITICAL(&s_notes_mux);
                        s_seg_cnt[i] = hdr.count;
                        s_ink_w[i] = hdr.w;
                        s_ink_h[i] = hdr.h;
                        s_cur_stroke[i] = (uint16_t)(hdr.count + 1);
                        portEXIT_CRITICAL(&s_notes_mux);
                    }
                    free(tmp1);
                }
            }
        }
        fclose(fp);
    }
}

static void load_nvs(void)
{
    bool already = false;
    portENTER_CRITICAL(&s_notes_mux);
    already = s_loaded;
    portEXIT_CRITICAL(&s_notes_mux);
    if (already) return;
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_notes_io_mtx, s_notes_io_mux);
    if (mtx) xSemaphoreTake(mtx, portMAX_DELAY);
    portENTER_CRITICAL(&s_notes_mux);
    already = s_loaded;
    portEXIT_CRITICAL(&s_notes_mux);
    if (already) {
        if (mtx) xSemaphoreGive(mtx);
        return;
    }
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &nh) == ESP_OK) {
        for (int i = 0; i < kSlotCount; ++i) {
            char key[12];
            char tmp_title[sizeof(s_titles[i])] = {};
            snprintf(key, sizeof(key), "t%d", i);
            size_t len = sizeof(tmp_title);
            bool has_t = (nvs_get_str(nh, key, tmp_title, &len) == ESP_OK && tmp_title[0]);

            char tmp_body[sizeof(s_body_txt[i])] = {};
            snprintf(key, sizeof(key), "b%d", i);
            size_t blen = sizeof(tmp_body);
            bool has_b = (nvs_get_str(nh, key, tmp_body, &blen) == ESP_OK);

            snprintf(key, sizeof(key), "m%d", i);
            uint8_t tm = 1;
            bool has_m = (nvs_get_u8(nh, key, &tm) == ESP_OK);

            snprintf(key, sizeof(key), "v%d", i);
            uint32_t rv = 0;
            bool has_v = (nvs_get_u32(nh, key, &rv) == ESP_OK);

            snprintf(key, sizeof(key), "u%d", i);
            int64_t ts = 0;
            bool has_u = (nvs_get_i64(nh, key, &ts) == ESP_OK);

            snprintf(key, sizeof(key), "s%d", i);
            uint8_t src = 0;
            bool has_s = (nvs_get_u8(nh, key, &src) == ESP_OK);

            snprintf(key, sizeof(key), "g%d", i);
            uint8_t bg = 0;
            bool has_g = (nvs_get_u8(nh, key, &bg) == ESP_OK);

            portENTER_CRITICAL(&s_notes_mux);
            if (has_t) copy_utf8_safe(s_titles[i], sizeof(s_titles[i]), tmp_title);
            if (has_b) {
                tmp_body[sizeof(tmp_body) - 1] = '\0';
                memcpy(s_body_txt[i], tmp_body, sizeof(s_body_txt[i]));
                if (s_body_txt[i][0]) s_text_mode[i] = true;
            } else {
                s_body_txt[i][0] = '\0';
            }
            if (has_m) s_text_mode[i] = (tm != 0);
            if (has_v) s_rev[i] = rv;
            if (has_u) s_updated_at[i] = ts;
            if (has_s) s_source[i] = src ? 1 : 0;
            if (has_g && bg <= 2) {
                s_bg_mode[i] = bg;
                s_has_bg_nvs[i] = true;
            }
            portEXIT_CRITICAL(&s_notes_mux);
        }
        nvs_close(nh);
    }
    if (mtx) xSemaphoreGive(mtx);
    load_ink_all_disk();
    portENTER_CRITICAL(&s_notes_mux);
    s_loaded.store(true, std::memory_order_release);
    portEXIT_CRITICAL(&s_notes_mux);
}

static int64_t notes_now_unix(void)
{
    time_t t = time(nullptr);
    return (t > 1700000000) ? (int64_t)t : 0;
}

static void save_meta_nvs_locked(nvs_handle_t nh, int idx, uint8_t src)
{
    char key[12];
    uint32_t rev = 0;
    int64_t ts = notes_now_unix();
    uint8_t s = src ? 1 : 0;
    portENTER_CRITICAL(&s_notes_mux);
    s_rev[idx] += 1;
    s_updated_at[idx] = ts;
    s_source[idx] = s;
    rev = s_rev[idx];
    portEXIT_CRITICAL(&s_notes_mux);
    snprintf(key, sizeof(key), "v%d", idx);
    nvs_set_u32(nh, key, rev);
    snprintf(key, sizeof(key), "u%d", idx);
    nvs_set_i64(nh, key, ts);
    snprintf(key, sizeof(key), "s%d", idx);
    nvs_set_u8(nh, key, s);
}

static void save_title_nvs(int idx, uint8_t src = 0)
{
    if (idx < 0 || idx >= kSlotCount) return;
    char title_snap[48];
    portENTER_CRITICAL(&s_notes_mux);
    memcpy(title_snap, s_titles[idx], sizeof(title_snap));
    portEXIT_CRITICAL(&s_notes_mux);
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &nh) != ESP_OK) return;
    char key[12];
    snprintf(key, sizeof(key), "t%d", idx);
    nvs_set_str(nh, key, title_snap);
    save_meta_nvs_locked(nh, idx, src);
    nvs_commit(nh);
    nvs_close(nh);
}

static void save_body_nvs(int idx, uint8_t src = 0)
{
    if (idx < 0 || idx >= kSlotCount) return;
    char body_snap[256];
    bool tm_snap = true;
    portENTER_CRITICAL(&s_notes_mux);
    memcpy(body_snap, s_body_txt[idx], sizeof(body_snap));
    tm_snap = s_text_mode[idx];
    portEXIT_CRITICAL(&s_notes_mux);
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &nh) != ESP_OK) return;
    char key[12];
    snprintf(key, sizeof(key), "b%d", idx);
    nvs_set_str(nh, key, body_snap);
    snprintf(key, sizeof(key), "m%d", idx);
    nvs_set_u8(nh, key, tm_snap ? 1 : 0);
    save_meta_nvs_locked(nh, idx, src);
    nvs_commit(nh);
    nvs_close(nh);
}

static void on_title_confirmed(const char *text, void *ctx)
{
    int idx = (int)(intptr_t)ctx;
    if (idx >= 0 && idx < kSlotCount && text && text[0]) {
        char buf[48];
        copy_utf8_safe(buf, sizeof(buf), text);
        portENTER_CRITICAL(&s_notes_mux);
        memcpy(s_titles[idx], buf, sizeof(s_titles[idx]));
        portEXIT_CRITICAL(&s_notes_mux);
        save_title_nvs(idx);
    }
}

static void on_body_confirmed(const char *text, void *ctx)
{
    int idx = (int)(intptr_t)ctx;
    if (idx >= 0 && idx < kSlotCount) {
        char buf[256];
        copy_utf8_safe(buf, sizeof(buf), text ? text : "");
        portENTER_CRITICAL(&s_notes_mux);
        memcpy(s_body_txt[idx], buf, sizeof(s_body_txt[idx]));
        s_text_mode[idx] = true;
        portEXIT_CRITICAL(&s_notes_mux);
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

static void map_ink_point(uint16_t src_w, uint16_t src_h, const NotesLayout &curL,
                          int16_t sx, int16_t sy, int16_t *ox, int16_t *oy)
{
    if (src_w == 0 || src_h == 0 || (src_w == curL.W && src_h == curL.H)) {
        *ox = sx;
        *oy = sy;
        return;
    }
    const NotesLayout srcL = compute_layout(src_w, src_h);
    const int src_cv_h = std::max(1, srcL.cv_bot - srcL.cv_top);
    const int cur_cv_h = std::max(1, curL.cv_bot - curL.cv_top);
    const float sc = std::min((float)curL.W / (float)src_w, (float)cur_cv_h / (float)src_cv_h);
    const float dx = ((float)curL.W - (float)src_w * sc) * 0.5f;
    const float dy = (float)curL.cv_top + ((float)cur_cv_h - (float)src_cv_h * sc) * 0.5f;
    *ox = (int16_t)std::clamp((int)lroundf(dx + (float)sx * sc), 4, curL.W - 5);
    *oy = (int16_t)std::clamp((int)lroundf(dy + (float)(sy - srcL.cv_top) * sc), curL.cv_top + 2, curL.cv_bot - 2);
}

/* Inverse-map incoming touch point from curL back into stored (src_w, src_h) canvas space
 * so Portrait<->Landscape editing NEVER mutates or shrinks existing strokes (v3.0.22 P1-8/P1-13). */
static void unmap_ink_point(uint16_t src_w, uint16_t src_h, const NotesLayout &curL,
                            int16_t cx, int16_t cy, int16_t *ox, int16_t *oy)
{
    if (src_w == 0 || src_h == 0 || (src_w == curL.W && src_h == curL.H)) {
        *ox = cx;
        *oy = cy;
        return;
    }
    const NotesLayout srcL = compute_layout(src_w, src_h);
    const int src_cv_h = std::max(1, srcL.cv_bot - srcL.cv_top);
    const int cur_cv_h = std::max(1, curL.cv_bot - curL.cv_top);
    const float sc = std::min((float)curL.W / (float)src_w, (float)cur_cv_h / (float)src_cv_h);
    if (sc <= 0.01f) {
        *ox = cx;
        *oy = cy;
        return;
    }
    const float dx = ((float)curL.W - (float)src_w * sc) * 0.5f;
    const float dy = (float)curL.cv_top + ((float)cur_cv_h - (float)src_cv_h * sc) * 0.5f;
    *ox = (int16_t)std::clamp((int)lroundf(((float)cx - dx) / sc), 4, (int)src_w - 5);
    *oy = (int16_t)std::clamp((int)lroundf(((float)cy - dy) / sc) + srcL.cv_top, srcL.cv_top + 2, srcL.cv_bot - 2);
}

static void draw_canvas_bg(freeink::ui::DisplayTarget *t, const NotesLayout &L, uint8_t bg_mode)
{
    if (bg_mode == 1) {
        const Paint guide = Paint::solid(Color::LightGray);
        for (int y = L.cv_top + 42; y <= L.cv_bot - 8; y += 34) {
            t->fill(Rect{16, (int16_t)y, (int16_t)(L.W - 32), 1}, guide);
        }
    } else if (bg_mode == 2) {
        const Paint dot = Paint::solid(Color::DarkGray);
        for (int y = L.cv_top + 24; y <= L.cv_bot - 12; y += 28) {
            for (int x = 22; x <= L.W - 22; x += 28) {
                t->fill(Rect{(int16_t)x, (int16_t)y, 2, 2}, dot);
            }
        }
    }
}

static void draw_seg(freeink::ui::DisplayTarget *t, const InkSeg &s)
{
    const Paint col = Paint::solid((s.flags & kSegFlagErase) ? Color::White : Color::Black);
    const int dx = s.x1 - s.x0, dy = s.y1 - s.y0;
    const int steps = std::max(std::abs(dx), std::abs(dy));
    const int r = std::max(2, (int)s.thick);
    /* radius=1 on a 2x2 rect clips all 4 pixels in insideRounded(); only round >=4px strokes. */
    const uint8_t rad = (r >= 4) ? (uint8_t)(r / 2) : 0;
    if (steps <= 0) {
        t->fill(Rect{(int16_t)(s.x0 - r / 2), (int16_t)(s.y0 - r / 2),
                     (int16_t)r, (int16_t)r}, col, rad);
        return;
    }
    for (int i = 0; i <= steps; ++i) {
        const int x = s.x0 + dx * i / steps;
        const int y = s.y0 + dy * i / steps;
        t->fill(Rect{(int16_t)(x - r / 2), (int16_t)(y - r / 2),
                     (int16_t)r, (int16_t)r}, col, rad);
    }
}

static void draw_mini_ink(freeink::ui::DisplayTarget *t, int slot, const NotesLayout &L,
                          int px, int py, int pw, int ph)
{
    if (!s_segs || s_seg_cnt[slot] <= 0 || L.W <= 0 || L.cv_bot <= L.cv_top) return;
    const int base = slot * kMaxSegs;
    const int ref_w = (s_ink_w[slot] > 0) ? (int)s_ink_w[slot] : L.W;
    const int ref_h = (s_ink_h[slot] > 0) ? (int)s_ink_h[slot] : L.H;
    const NotesLayout srcL = compute_layout(ref_w, ref_h);
    const int src_h = std::max(1, srcL.cv_bot - srcL.cv_top);
    for (int i = 0; i < s_seg_cnt[slot]; ++i) {
        const InkSeg &sg = s_segs[base + i];
        int mx0 = px + (sg.x0 * pw) / ref_w;
        int my0 = py + ((sg.y0 - srcL.cv_top) * ph) / src_h;
        int mx1 = px + (sg.x1 * pw) / ref_w;
        int my1 = py + ((sg.y1 - srcL.cv_top) * ph) / src_h;
        mx0 = std::clamp(mx0, px + 2, px + pw - 3);
        mx1 = std::clamp(mx1, px + 2, px + pw - 3);
        my0 = std::clamp(my0, py + 2, py + ph - 3);
        my1 = std::clamp(my1, py + 2, py + ph - 3);
        InkSeg ms{(int16_t)mx0, (int16_t)my0, (int16_t)mx1, (int16_t)my1,
                  (uint8_t)((sg.flags & kSegFlagErase) ? 4 : 2), sg.flags, sg.stroke_id};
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
        char title_snap[48], body_snap[256];
        bool tm_snap = true;
        int segs_snap = 0;
        portENTER_CRITICAL(&s_notes_mux);
        memcpy(title_snap, s_titles[i], sizeof(title_snap));
        memcpy(body_snap, s_body_txt[i], sizeof(body_snap));
        tm_snap = s_text_mode[i];
        segs_snap = s_seg_cnt[i];
        portEXIT_CRITICAL(&s_notes_mux);

        const int col = i % 2;
        const int row = i / 2;
        const int cx = L.grid_pad + col * (L.card_w + L.grid_gap);
        const int cy = L.header_h + L.grid_pad + row * (L.card_h + L.grid_gap);
        const int cw = L.card_w;
        const int ch = L.card_h;

        t->fill(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, white, 10);
        t->stroke(Rect{(int16_t)cx, (int16_t)cy, (int16_t)cw, (int16_t)ch}, ink, 2, 10);

        /* Card header: title + mode badge */
        const char *mode_tag = tm_snap ? "文字" : "手繪";
        const int lh16 = line_height(FONT_M16);
        const int badge_h = std::max(30, lh16 + 10);
        const int badge_w = 58;
        const int badge_x = cx + cw - badge_w - 10;
        const int badge_y = cy + 7;
        t->stroke(Rect{(int16_t)badge_x, (int16_t)badge_y, (int16_t)badge_w, (int16_t)badge_h}, ink, 1, 6);
        draw_text_centered(badge_x + badge_w / 2, badge_y + (badge_h - lh16) / 2, FONT_M16, mode_tag);

        char card_title[48];
        fit_utf8_title(title_snap, card_title, sizeof(card_title), cw - badge_w - 30, FONT_M20);
        draw_text(cx + 12, cy + 12, FONT_M20, card_title);
        t->fill(Rect{(int16_t)(cx + 10), (int16_t)(cy + 44), (int16_t)(cw - 20), 1}, ink);

        /* Card content preview */
        const int px = cx + 12;
        const int py = cy + 52;
        const int pw = cw - 24;
        const int ph = ch - 62;
        if (tm_snap) {
            if (body_snap[0]) {
                const int ls16 = 4;
                const int step16 = std::max(1, lh16 + ls16);
                draw_wrapped(px, py, pw, FONT_M16, body_snap,
                             std::max(1, ph / step16), ls16, false, Color::Black);
            } else {
                draw_text_centered(cx + cw / 2, py + ph / 2 - 10, FONT_M16, "空白  點此輸入");
            }
        } else {
            if (s_segs && segs_snap > 0) {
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

    char title_snap[48], body_snap[256];
    bool tm_snap = true;
    int segs_snap = 0;
    uint8_t bg_snap = 0;
    uint16_t src_w_snap = 0, src_h_snap = 0;
    portENTER_CRITICAL(&s_notes_mux);
    memcpy(title_snap, s_titles[s_slot], sizeof(title_snap));
    memcpy(body_snap, s_body_txt[s_slot], sizeof(body_snap));
    tm_snap = s_text_mode[s_slot];
    segs_snap = s_seg_cnt[s_slot];
    bg_snap = s_bg_mode[s_slot];
    src_w_snap = s_ink_w[s_slot];
    src_h_snap = s_ink_h[s_slot];
    portEXIT_CRITICAL(&s_notes_mux);

    /* Clean single-line header: [←]  Title (tap to rename)  [復原] [清除] */
    toolbox_kbd::draw_vec_back(t, 16, L.header_h / 2, Color::Black);
    const int lh16_ed = line_height(FONT_M16);
    const int clr_h = std::max(34, lh16_ed + 10);
    const int clr_y = (L.header_h - clr_h) / 2;
    if (!tm_snap) {
        char disp_title[48];
        fit_utf8_title(title_snap, disp_title, sizeof(disp_title), W - 220, FONT_M28);
        draw_text_centered((62 + (W - 144)) / 2, (L.header_h - 28) / 2, FONT_M28, disp_title);
        t->stroke(Rect{(int16_t)(W - 140), (int16_t)clr_y, 60, (int16_t)clr_h},
                  Paint::solid(segs_snap > 0 ? Color::Black : Color::LightGray), 1, 6);
        draw_text_centered(W - 110, clr_y + (clr_h - lh16_ed) / 2, FONT_M16, "復原",
                           segs_snap > 0 ? Color::Black : Color::DarkGray);
        t->stroke(Rect{(int16_t)(W - 72), (int16_t)clr_y, 60, (int16_t)clr_h}, ink, 1, 6);
        draw_text_centered(W - 42, clr_y + (clr_h - lh16_ed) / 2, FONT_M16, "清除");
    } else {
        char disp_title[48];
        fit_utf8_title(title_snap, disp_title, sizeof(disp_title), W - 156, FONT_M28);
        draw_text_centered(W / 2 - 8, (L.header_h - 28) / 2, FONT_M28, disp_title);
        t->stroke(Rect{(int16_t)(W - 76), (int16_t)clr_y, 64, (int16_t)clr_h}, ink, 1, 6);
        draw_text_centered(W - 44, clr_y + (clr_h - lh16_ed) / 2, FONT_M16, "清除");
    }
    t->fill(Rect{0, (int16_t)(L.header_h - 2), (int16_t)W, 2}, ink);

    /* Main spacious canvas (~78% height) */
    const int cv_top = L.cv_top;
    const int cv_bot = L.cv_bot;
    draw_canvas_bg(t, L, bg_snap);
    if (tm_snap) {
        if (body_snap[0]) {
            const int body_w = W - 44;
            const int avail_h = std::max(40, cv_bot - cv_top - 24);
            struct NoteTier { uint16_t px; int lh; };
            static constexpr NoteTier kTiers[3] = {{26, 33}, {20, 26}, {16, 21}};
            int pick = 2;
            for (int ti = 0; ti < 3; ++ti) {
                int lines = count_wrapped_sized(body_w, kTiers[ti].px, body_snap);
                if (lines * kTiers[ti].lh <= avail_h) {
                    pick = ti;
                    break;
                }
            }
            int max_lines = std::max(1, avail_h / kTiers[pick].lh);
            draw_wrapped_sized(22, cv_top + 12, body_w, kTiers[pick].lh, max_lines,
                               kTiers[pick].px, body_snap, Color::Black);
        } else {
            draw_text_centered(W / 2, (cv_top + cv_bot) / 2 - 12, FONT_M20,
                               "點擊此處輸入內容");
        }
    } else {
        if (segs_snap == 0) {
            draw_text_centered(W / 2, (cv_top + cv_bot) / 2 - 12, FONT_M20,
                               "在此處以手指繪圖或寫字");
        } else {
            if (s_segs) {
                const int base = s_slot * kMaxSegs;
                for (int i = 0; i < segs_snap; ++i) {
                    InkSeg sg = s_segs[base + i];
                    map_ink_point(src_w_snap, src_h_snap, L, sg.x0, sg.y0, &sg.x0, &sg.y0);
                    map_ink_point(src_w_snap, src_h_snap, L, sg.x1, sg.y1, &sg.x1, &sg.y1);
                    draw_seg(t, sg);
                }
            }
            if (segs_snap >= (kMaxSegs * 85) / 100) {
                char cnt_buf[28];
                snprintf(cnt_buf, sizeof(cnt_buf), "%d/%d", segs_snap, kMaxSegs);
                draw_text(W - 92, cv_bot - 22, FONT_M16, cnt_buf);
            }
            if (segs_snap >= kMaxSegs) {
                draw_text(18, cv_top + 6, FONT_M16, "已達筆劃上限，請點復原或清除");
            }
        }
    }

    /* Unified bottom toolbar */
    const NotesToolbarLayout tb = compute_toolbar(L);
    t->fill(Rect{0, (int16_t)L.bar_y, (int16_t)W, (int16_t)L.bar_h}, white);
    t->fill(Rect{0, (int16_t)L.bar_y, (int16_t)W, 2}, ink);

    t->stroke(Rect{(int16_t)tb.seg_x, (int16_t)tb.seg_y, (int16_t)tb.seg_w, (int16_t)tb.seg_h}, ink, 2, 8);
    const int pill_ty = tb.seg_y + (tb.seg_h - lh16_ed) / 2;
    if (tm_snap) {
        t->fill(Rect{(int16_t)tb.seg_x, (int16_t)tb.seg_y, (int16_t)tb.half, (int16_t)tb.seg_h}, ink, 8);
        draw_text_centered(tb.seg_x + tb.half / 2, pill_ty, FONT_M16, "文字", Color::White);
        draw_text_centered(tb.seg_x + tb.half + tb.half / 2, pill_ty, FONT_M16, "手繪", Color::Black);
    } else {
        t->fill(Rect{(int16_t)(tb.seg_x + tb.half), (int16_t)tb.seg_y, (int16_t)tb.half, (int16_t)tb.seg_h}, ink, 8);
        draw_text_centered(tb.seg_x + tb.half / 2, pill_ty, FONT_M16, "文字", Color::Black);
        draw_text_centered(tb.seg_x + tb.half + tb.half / 2, pill_ty, FONT_M16, "手繪", Color::White);
    }

    if (s_tag_popup) {
        t->fill(Rect{(int16_t)tb.tag_x, (int16_t)tb.seg_y, (int16_t)tb.tag_w, (int16_t)tb.seg_h}, ink, 8);
        draw_text(tb.tag_x + 12, pill_ty, FONT_M16, "標籤", Color::White);
        const int ax = tb.tag_x + tb.tag_w - 18;
        const int ay = tb.seg_y + tb.seg_h / 2 + 2;
        t->line(freeink::ui::Point{(int16_t)(ax - 5), (int16_t)ay},
                freeink::ui::Point{(int16_t)ax, (int16_t)(ay - 5)}, 2, white);
        t->line(freeink::ui::Point{(int16_t)ax, (int16_t)(ay - 5)},
                freeink::ui::Point{(int16_t)(ax + 5), (int16_t)ay}, 2, white);
    } else {
        t->stroke(Rect{(int16_t)tb.tag_x, (int16_t)tb.seg_y, (int16_t)tb.tag_w, (int16_t)tb.seg_h}, ink, 2, 8);
        draw_text(tb.tag_x + 12, pill_ty, FONT_M16, "標籤", Color::Black);
        const int ax = tb.tag_x + tb.tag_w - 18;
        const int ay = tb.seg_y + tb.seg_h / 2 - 2;
        t->line(freeink::ui::Point{(int16_t)(ax - 5), (int16_t)ay},
                freeink::ui::Point{(int16_t)ax, (int16_t)(ay + 5)}, 2, ink);
        t->line(freeink::ui::Point{(int16_t)ax, (int16_t)(ay + 5)},
                freeink::ui::Point{(int16_t)(ax + 5), (int16_t)ay}, 2, ink);
    }

    static const char *const kBgLabels[3] = {"空白", "橫線", "點陣"};
    const char *bg_lbl = kBgLabels[bg_snap % 3];
    if (!tm_snap) {
        if (s_eraser_mode) {
            t->fill(Rect{(int16_t)tb.tool_x, (int16_t)tb.seg_y, (int16_t)tb.btn_w, (int16_t)tb.seg_h}, ink, 8);
            draw_text_centered(tb.tool_x + tb.btn_w / 2, pill_ty, FONT_M16, "橡皮", Color::White);
        } else {
            t->stroke(Rect{(int16_t)tb.tool_x, (int16_t)tb.seg_y, (int16_t)tb.btn_w, (int16_t)tb.seg_h}, ink, 2, 8);
            draw_text_centered(tb.tool_x + tb.btn_w / 2, pill_ty, FONT_M16, "畫筆", Color::Black);
        }
        const char *size_lbl = (s_pen_thick <= 3) ? "●細" : (s_pen_thick <= 5) ? "●中" : "●粗";
        t->stroke(Rect{(int16_t)tb.size_x, (int16_t)tb.seg_y, (int16_t)tb.btn_w, (int16_t)tb.seg_h}, ink, 2, 8);
        draw_text_centered(tb.size_x + tb.btn_w / 2, pill_ty, FONT_M16, size_lbl, Color::Black);
        t->stroke(Rect{(int16_t)tb.grid_x, (int16_t)tb.seg_y, (int16_t)tb.btn_w, (int16_t)tb.seg_h}, ink, 2, 8);
        draw_text_centered(tb.grid_x + tb.btn_w / 2, pill_ty, FONT_M16, bg_lbl, Color::Black);
    } else {
        t->stroke(Rect{(int16_t)tb.grid_x, (int16_t)tb.seg_y, (int16_t)tb.btn_w, (int16_t)tb.seg_h}, ink, 2, 8);
        draw_text_centered(tb.grid_x + tb.btn_w / 2, pill_ty, FONT_M16, bg_lbl, Color::Black);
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
            const bool active = (strcmp(title_snap, kStamps[i]) == 0);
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
    s_open.store(true, std::memory_order_release);
    s_view_grid = true;
    s_tag_popup = false;
    s_drawing = false;
    s_eraser_mode = false;
    navigation_changed();
    request_draw();
}

void notes_close(void)
{
    if (toolbox_kbd::modal().isOpen()) toolbox_kbd::modal().close(true);
    if (s_drawing) {
        s_drawing = false;
        save_ink_slot_disk(s_slot);
    }
    s_open.store(false, std::memory_order_release);
    s_tag_popup = false;
    s_eraser_mode = false;
    navigation_changed();
    request_draw();
}

bool notes_is_open(void) { return s_open.load(std::memory_order_acquire); }

bool notes_in_handwriting(void)
{
    return s_open.load(std::memory_order_acquire) && !s_view_grid && !s_tag_popup &&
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
            save_ink_slot_disk(s_slot);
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
                s_eraser_mode = false;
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
                char buf[48];
                copy_utf8_safe(buf, sizeof(buf), kStamps[idx]);
                portENTER_CRITICAL(&s_notes_mux);
                memcpy(s_titles[s_slot], buf, sizeof(s_titles[s_slot]));
                portEXIT_CRITICAL(&s_notes_mux);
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
        bool cur_tm = true;
        char body_snap[256] = {};
        portENTER_CRITICAL(&s_notes_mux);
        cur_tm = s_text_mode[s_slot];
        if (cur_tm) memcpy(body_snap, s_body_txt[s_slot], sizeof(body_snap));
        portEXIT_CRITICAL(&s_notes_mux);
        if (cur_tm) {
            if (!is_move) {
                toolbox_kbd::modal().open("編輯便條內容", body_snap, 240,
                                          sticky_keyboard::Layer::Zhuyin, nullptr, 0,
                                          on_body_confirmed, (void *)(intptr_t)s_slot);
            }
            return true;
        }
        const uint32_t now_ms = static_cast<uint32_t>(now_us / 1000LL);
        const uint8_t eff_flags = s_eraser_mode ? kSegFlagErase : 0;
        const uint8_t eff_thick = s_eraser_mode ? 16 : (uint8_t)std::clamp(s_pen_thick, 2, 10);
        uint16_t ref_w = 0, ref_h = 0;
        portENTER_CRITICAL(&s_notes_mux);
        if (s_seg_cnt[s_slot] > 0) {
            ref_w = s_ink_w[s_slot];
            ref_h = s_ink_h[s_slot];
        }
        portEXIT_CRITICAL(&s_notes_mux);
        int16_t ix = x, iy = y;
        if (ref_w > 0 && ref_h > 0) {
            unmap_ink_point(ref_w, ref_h, L, x, y, &ix, &iy);
        }
        if (!is_move) {
            s_drawing = true;
            s_prev_x = ix;
            s_prev_y = iy;
            s_draw_throttle.reset(now_ms);
            s_dirty_rect.reset();
            s_dirty_rect.includePoint(x, y, static_cast<int16_t>(eff_thick + 2));
            InkSeg *segs = ensure_segs();
            if (segs) {
                portENTER_CRITICAL(&s_notes_mux);
                if (s_seg_cnt[s_slot] == 0) {
                    s_ink_w[s_slot] = (uint16_t)L.W;
                    s_ink_h[s_slot] = (uint16_t)L.H;
                    ix = x;
                    iy = y;
                    s_prev_x = ix;
                    s_prev_y = iy;
                }
                uint16_t sid = s_cur_stroke[s_slot]++;
                if (s_cur_stroke[s_slot] == 0) s_cur_stroke[s_slot] = 1;
                if (s_seg_cnt[s_slot] < kMaxSegs) {
                    segs[s_slot * kMaxSegs + s_seg_cnt[s_slot]++] =
                        InkSeg{ix, iy, ix, iy, eff_thick, eff_flags, sid};
                }
                portEXIT_CRITICAL(&s_notes_mux);
            }
            request_draw();
        } else if (s_drawing) {
            const int dist2 = (ix - s_prev_x) * (ix - s_prev_x) + (iy - s_prev_y) * (iy - s_prev_y);
            InkSeg *segs = ensure_segs();
            bool added_seg = false;
            if (segs && dist2 >= 9) {
                portENTER_CRITICAL(&s_notes_mux);
                const int cnt = s_seg_cnt[s_slot];
                const int base = s_slot * kMaxSegs;
                const uint16_t sid = (s_cur_stroke[s_slot] > 1) ? (uint16_t)(s_cur_stroke[s_slot] - 1) : 65535u;
                bool merged = false;
                if (cnt > 0) {
                    InkSeg &prev = segs[base + cnt - 1];
                    if (prev.stroke_id == sid && prev.flags == eff_flags && prev.thick == eff_thick) {
                        const int32_t ax = prev.x1 - prev.x0;
                        const int32_t ay = prev.y1 - prev.y0;
                        const int32_t bx = ix - prev.x1;
                        const int32_t by = iy - prev.y1;
                        const int32_t seg_len2 = ax * ax + ay * ay;
                        const int32_t dot = ax * bx + ay * by;
                        if (seg_len2 == 0 && (bx * bx + by * by) < 28 * 28) {
                            prev.x1 = ix;
                            prev.y1 = iy;
                            merged = true;
                        } else if (seg_len2 > 0 && seg_len2 < 28 * 28 && dot > 0) {
                            const int32_t cx = ix - prev.x0;
                            const int32_t cy = iy - prev.y0;
                            const int64_t cross = (int64_t)ax * cy - (int64_t)ay * cx;
                            const int64_t full_len2 = (int64_t)cx * cx + (int64_t)cy * cy;
                            if (cross * cross <= full_len2 * 2) {
                                prev.x1 = ix;
                                prev.y1 = iy;
                                merged = true;
                            }
                        }
                    }
                }
                if (merged) {
                    added_seg = true;
                } else if (cnt < kMaxSegs) {
                    segs[base + cnt] = InkSeg{s_prev_x, s_prev_y, ix, iy, eff_thick, eff_flags, sid};
                    s_seg_cnt[s_slot] = cnt + 1;
                    added_seg = true;
                }
                portEXIT_CRITICAL(&s_notes_mux);
            }
            if (added_seg) {
                s_dirty_rect.includeSegment(s_prev_x, s_prev_y, ix, iy, static_cast<int16_t>(eff_thick + 2));
                s_dirty_rect.align8(static_cast<int16_t>(g_w), static_cast<int16_t>(g_h));
                s_prev_x = ix;
                s_prev_y = iy;
                if (s_draw_throttle.shouldRedraw(now_ms)) {
                    request_draw();
                }
            }
        }
        return true;
    }

    if (is_move) return true;

    /* VIEW 2: Header taps ([←] Back to grid, Title rename, [復原], [清除]) */
    if (y <= L.header_h) {
        if (toolbox_kbd::hit_header_back(x, y, L.header_h)) {
            s_view_grid = true;
            s_tag_popup = false;
            s_drawing = false;
            s_eraser_mode = false;
            request_draw();
            return true;
        }
        bool cur_tm_hdr = true;
        portENTER_CRITICAL(&s_notes_mux);
        cur_tm_hdr = s_text_mode[s_slot];
        portEXIT_CRITICAL(&s_notes_mux);
        if (!cur_tm_hdr && x >= W - 146 && x < W - 76) {
            bool undone = false;
            portENTER_CRITICAL(&s_notes_mux);
            int cnt = s_seg_cnt[s_slot];
            if (cnt > 0 && s_segs) {
                const int base = s_slot * kMaxSegs;
                const uint16_t last_sid = s_segs[base + cnt - 1].stroke_id;
                while (cnt > 0 && s_segs[base + cnt - 1].stroke_id == last_sid) {
                    cnt--;
                }
                s_seg_cnt[s_slot] = cnt;
                if (cnt == 0) {
                    s_ink_w[s_slot] = 0;
                    s_ink_h[s_slot] = 0;
                }
                undone = true;
            }
            portEXIT_CRITICAL(&s_notes_mux);
            if (undone) {
                save_ink_slot_disk(s_slot);
                request_draw();
            }
            return true;
        }
        const int clr_x_hit = cur_tm_hdr ? (W - 82) : (W - 76);
        if (x >= clr_x_hit) {
            bool was_text = true;
            portENTER_CRITICAL(&s_notes_mux);
            was_text = s_text_mode[s_slot];
            if (was_text) {
                s_body_txt[s_slot][0] = '\0';
            } else {
                s_seg_cnt[s_slot] = 0;
                s_ink_w[s_slot] = 0;
                s_ink_h[s_slot] = 0;
            }
            portEXIT_CRITICAL(&s_notes_mux);
            if (was_text) save_body_nvs(s_slot);
            else save_ink_slot_disk(s_slot);
            request_draw();
            return true;
        }
        /* Direct tap on centered title to rename (no redundant pencil icon) */
        char title_snap[48] = {};
        portENTER_CRITICAL(&s_notes_mux);
        memcpy(title_snap, s_titles[s_slot], sizeof(title_snap));
        portEXIT_CRITICAL(&s_notes_mux);
        toolbox_kbd::modal().open("修改便條標題", title_snap, 20,
                                  sticky_keyboard::Layer::Zhuyin, kStamps, kStampCount,
                                  on_title_confirmed, (void *)(intptr_t)s_slot);
        return true;
    }

    /* VIEW 2: Bottom toolbar taps */
    if (y >= L.bar_y) {
        const NotesToolbarLayout tb = compute_toolbar(L);
        if (x >= tb.seg_x && x <= tb.seg_x + tb.seg_w) {
            const bool want_text = (x < tb.seg_x + tb.half);
            bool changed = false;
            portENTER_CRITICAL(&s_notes_mux);
            if (s_text_mode[s_slot] != want_text) {
                s_text_mode[s_slot] = want_text;
                changed = true;
            }
            portEXIT_CRITICAL(&s_notes_mux);
            if (changed) {
                s_drawing = false;
                s_eraser_mode = false;
                save_body_nvs(s_slot);
                request_draw();
            }
            return true;
        }
        if (x >= tb.tag_x && x <= tb.tag_x + tb.tag_w) {
            s_tag_popup = !s_tag_popup;
            request_draw();
            return true;
        }
        bool cur_tm = true;
        portENTER_CRITICAL(&s_notes_mux);
        cur_tm = s_text_mode[s_slot];
        portEXIT_CRITICAL(&s_notes_mux);
        if (x >= tb.grid_x && x <= tb.grid_x + tb.btn_w) {
            portENTER_CRITICAL(&s_notes_mux);
            s_bg_mode[s_slot] = (uint8_t)((s_bg_mode[s_slot] + 1) % 3);
            portEXIT_CRITICAL(&s_notes_mux);
            save_bg_nvs(s_slot);
            if (!cur_tm && s_seg_cnt[s_slot] > 0) save_ink_slot_disk(s_slot);
            request_draw();
            return true;
        }
        if (!cur_tm) {
            if (x >= tb.tool_x && x <= tb.tool_x + tb.btn_w) {
                s_eraser_mode = !s_eraser_mode;
                request_draw();
                return true;
            }
            if (x >= tb.size_x && x <= tb.size_x + tb.btn_w) {
                s_eraser_mode = false;
                s_pen_thick = (s_pen_thick <= 3) ? 4 : (s_pen_thick <= 5) ? 7 : 2;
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
            int mlen = snprintf(merged, sizeof(merged), "%s\n%s", new_body, add_clean);
            if (mlen < 0 || (size_t)mlen >= sizeof(new_body)) trunc = true;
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
        bool rev_conflict = false;
        bool cleared_ink = false;
        portENTER_CRITICAL(&s_notes_mux);
        if (s_rev[id] != cur_rev) {
            rev_conflict = true;
        } else {
            if (changed_title) memcpy(s_titles[id], new_title, sizeof(s_titles[id]));
            if (changed_body) {
                memcpy(s_body_txt[id], new_body, sizeof(s_body_txt[id]));
                s_text_mode[id] = new_tm;
                if (strcmp(op, "clr") == 0 && (!cur_tm || force)) {
                    s_seg_cnt[id] = 0;
                    cleared_ink = true;
                }
            }
        }
        portEXIT_CRITICAL(&s_notes_mux);
        if (rev_conflict) {
            if (err_code) *err_code = "conflict";
            if (err_msg) *err_msg = "note modified concurrently";
            return nullptr;
        }
        if (cleared_ink) save_ink_slot_disk(id);

        if (changed_title && changed_body) {
            nvs_handle_t nh = 0;
            if (nvs_open(kNvsNs, NVS_READWRITE, &nh) == ESP_OK) {
                char key[12];
                snprintf(key, sizeof(key), "t%d", id);
                nvs_set_str(nh, key, new_title);
                snprintf(key, sizeof(key), "b%d", id);
                nvs_set_str(nh, key, new_body);
                snprintf(key, sizeof(key), "m%d", id);
                nvs_set_u8(nh, key, new_tm ? 1 : 0);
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
    if ((changed_title || changed_body || open_after) && s_open.load(std::memory_order_acquire)) {
        request_draw();
    }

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
