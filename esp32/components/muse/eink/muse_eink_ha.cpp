/* Muse Native Traditional Chinese Home Assistant Appliance Control App
 * for Seeed reTerminal Sticky (ESP32-S3, 480x800 / 800x480 FreeInk E-Ink).
 *
 * Architecture (Plan A):
 *  - Direct LAN HTTP REST API (GET /api/states/<entity>, POST /api/services/<domain>/<service>).
 *  - Credentials (ha_url, ha_token) stored write-only in NVS namespace "sticky_ha".
 *  - 2x2 borderless quadrant layout (2 pages, 8 slots) with Layer 2 detail sliders.
 *  - Zero persistent DIRAM/PSRAM footprint: all runtime state & HTTP scratch buffers are
 *    allocated on ha_open() and freed when ha_close() finishes.
 */

#include "muse_eink_ha.h"
#include "muse_sticky_push.h"
#include "taurus/sticky_toolbox_kbd.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "muse_http_util.h"
#include "muse_eink_util.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "rom/tjpgd.h"

namespace muse_eink {

[[maybe_unused]] static const char *TAG = "muse.ha";
static constexpr char kNvsNs[] = "sticky_ha";
static constexpr int kPages = 2;
static constexpr int kPerPage = 4;
static constexpr int kDevSlots = 8;   /* 2x2 x 2 pages = 8 configurable HA slots (e0..e7 / l0..l7) */
static constexpr int kTotalSlots = 8;
static constexpr size_t kHttpBufCap = 16384;
static constexpr int64_t kPollIntervalUs = 8LL * 1000000LL;
static std::atomic<int64_t> s_poll_backoff_us{kPollIntervalUs};

static const char *const kDefaultEntities[kDevSlots] = {
    "light.desk_lamp",
    "light.living_room",
    "light.bedroom",
    "light.study",
    "fan.living_room",
    "media_player.speaker",
    "input_button.frame_next",
    "switch.aux_device",
};

static const char *const kDefaultLabels[kDevSlots] = {
    "檯燈",
    "客廳",
    "臥室",
    "書房",
    "風扇",
    "音響",
    "相框",
    "插座",
};

enum class HaKind { Light, Fan, MediaPlayer, Switch, Button, InputBoolean, InputSelect, Script, Camera };

static HaKind slot_kind(const char *entity)
{
    if (!entity) return HaKind::Light;
    if (strncmp(entity, "fan.", 4) == 0) return HaKind::Fan;
    if (strncmp(entity, "media_player.", 13) == 0) return HaKind::MediaPlayer;
    if (strncmp(entity, "switch.", 7) == 0) return HaKind::Switch;
    if (strncmp(entity, "button.", 7) == 0 || strncmp(entity, "input_button.", 13) == 0) return HaKind::Button;
    if (strncmp(entity, "input_boolean.", 14) == 0) return HaKind::InputBoolean;
    if (strncmp(entity, "input_select.", 13) == 0) return HaKind::InputSelect;
    if (strncmp(entity, "script.", 7) == 0) return HaKind::Script;
    if (strncmp(entity, "camera.", 7) == 0 || strncmp(entity, "image.", 6) == 0) return HaKind::Camera;
    return HaKind::Light;
}

static const char *slot_domain(HaKind k, const char *entity = nullptr)
{
    switch (k) {
        case HaKind::Fan: return "fan";
        case HaKind::MediaPlayer: return "media_player";
        case HaKind::Switch: return "switch";
        case HaKind::Button: return (entity && strncmp(entity, "input_button.", 13) == 0) ? "input_button" : "button";
        case HaKind::InputBoolean: return "input_boolean";
        case HaKind::InputSelect: return "input_select";
        case HaKind::Script: return "script";
        case HaKind::Camera: return (entity && strncmp(entity, "image.", 6) == 0) ? "image" : "camera";
        default: return "light";
    }
}

static void copy_utf8_trunc(char *dst, size_t cap, const char *src)
{
    muse_eink_util::copy_utf8_safe(dst, cap, src);
}

struct HaSlot {
    char entity[64];
    char label[24];
    bool custom_entity;
    bool custom_label;
    bool valid;
    bool is_on;
    bool unavailable;
    int pct;        /* light brightness 0..100, fan speed 0..100, speaker vol 0..100 */
    int kelvin;     /* light color temp */
    int min_kelvin; /* dynamic min_color_temp_kelvin (default 2700) */
    int max_kelvin; /* dynamic max_color_temp_kelvin (default 6500) */
    bool extra_flg; /* fan oscillate or speaker muted */
    int8_t active_preset; /* light 8-preset index (-1 if custom) */
    uint16_t fan_timer_min; /* 0, 60, 120, 240 */
    char preset[24];      /* fan preset_mode */
    char preset_modes[2][24]; /* dynamic fan preset_modes[0..1] */
    uint8_t preset_mode_count;
    char cur_option[24];  /* input_select current state */
    char options[6][24];  /* input_select options[0..5] */
    uint8_t opt_count;
    char media_title[48]; /* speaker media_title */
};

struct HaCmd {
    bool pending;
    char domain[24];
    char service[32];
    char payload[160];
};

static constexpr int kCmdQueueCap = 6;
struct HaRuntime {
    char ha_url[128];
    char ha_token[256];
    HaSlot slots[kDevSlots];
    HaCmd cmd_q[kCmdQueueCap];
    int cmd_head;
    int cmd_tail;
    int cmd_count;
    char status_msg[64];
    int page;
    int subpage_dev; /* -1 = main 2x2 grid, 0..6 = Layer 2 subpage */

    int frame_page;
    bool frame_shuffle;
    uint8_t *cam_gray;
    int cam_w;
    int cam_h;
    int cam_slot;
    char cam_msg[48];
    char *http_buf;
};

static SemaphoreHandle_t s_mtx = nullptr;
static TaskHandle_t s_worker_task = nullptr;
static HaRuntime *s_rt = nullptr;
static std::atomic<bool> s_open{false};
static std::atomic<bool> s_dirty{false};
static std::atomic<bool> s_fetching{false};
static std::atomic<bool> s_poll_req{false};
static std::atomic<int64_t> s_last_poll_us{0};
static std::atomic<int> s_cam_req_slot{-1};
static std::atomic<int> s_cmd_pending{0};

static void ha_secure_zero(void *p, size_t n)
{
    muse_eink_util::secure_zero(p, n);
}

static void free_runtime_locked(void)
{
    if (!s_rt) return;
    if (s_rt->cam_gray) {
        free(s_rt->cam_gray);
        s_rt->cam_gray = nullptr;
    }
    s_rt->cam_w = 0;
    s_rt->cam_h = 0;
    s_rt->cam_slot = -1;
    if (s_rt->http_buf) {
        free(s_rt->http_buf);
        s_rt->http_buf = nullptr;
    }
    s_cmd_pending.store(0, std::memory_order_release);
    ha_secure_zero(s_rt->ha_token, sizeof(s_rt->ha_token));
    free(s_rt);
    s_rt = nullptr;
}

static bool wifi_connected(void)
{
    wifi_ap_record_t ap = {};
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
}

struct HttpBuf {
    char *data;
    size_t len;
    size_t cap;
    bool truncated;
};

static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        HttpBuf *b = static_cast<HttpBuf *>(evt->user_data);
        if (b && b->data && b->cap > 0) {
            size_t avail = (b->len < b->cap - 1) ? (b->cap - 1 - b->len) : 0;
            size_t chunk = (size_t)evt->data_len;
            if (chunk > avail) {
                if (avail > 0) {
                    memcpy(b->data + b->len, evt->data, avail);
                    b->len += avail;
                    b->data[b->len] = '\0';
                }
                b->truncated = true;
            } else {
                memcpy(b->data + b->len, evt->data, chunk);
                b->len += chunk;
                b->data[b->len] = '\0';
            }
        }
    }
    return ESP_OK;
}

static bool ha_valid_url_scheme(const char *u)
{
    if (!u || !u[0]) return false;
    const size_t scheme_len = (strncasecmp(u, "http://", 7) == 0) ? 7u
                            : (strncasecmp(u, "https://", 8) == 0) ? 8u : 0u;
    if (scheme_len == 0u || u[scheme_len] == '\0' || u[scheme_len] == '/') return false;
    for (const char *p = u + scheme_len; *p != '\0'; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c <= 0x20u || c == 0x7Fu || c == '\\') return false;
    }
    return true;
}

static bool ha_entity_id_safe(const char *e);
static bool ha_http_request(const char *base_url, const char *token, const char *path,
                            const char *post_body, char *buf, size_t cap, int *out_status)
{
    if (!ha_valid_url_scheme(base_url) || !token || !token[0] || !path || !buf || cap == 0) return false;

    char url[224];
    size_t blen = strlen(base_url);
    while (blen > 0 && base_url[blen - 1] == '/') blen--;
    int ulen = snprintf(url, sizeof(url), "%.*s%s", (int)blen, base_url, path);
    if (ulen < 0 || (size_t)ulen >= sizeof(url)) return false;

    char auth[280];
    int alen = snprintf(auth, sizeof(auth), "Bearer %s", token);
    if (alen < 0 || static_cast<size_t>(alen) >= sizeof(auth)) {
        ha_secure_zero(auth, sizeof(auth));
        return false;
    }

    HttpBuf hb{buf, 0, cap, false};
    buf[0] = '\0';

    esp_http_client_config_t cfg = muse_http_util::make_http_config(url, 2500, 2048, 1024);
    cfg.method = post_body ? HTTP_METHOD_POST : HTTP_METHOD_GET;
    cfg.event_handler = on_http_event;
    cfg.user_data = &hb;

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        ha_secure_zero(auth, sizeof(auth));
        return false;
    }

    esp_http_client_set_header(cli, "Authorization", auth);
    esp_http_client_set_header(cli, "Content-Type", "application/json");
    if (post_body) {
        esp_http_client_set_post_field(cli, post_body, (int)strlen(post_body));
    }

    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);
    ha_secure_zero(auth, sizeof(auth));

    if (out_status) *out_status = status;
    return (err == ESP_OK && !hb.truncated && status >= 200 && status < 300);
}

static void parse_entity_state(int idx, const char *json_str, size_t len, HaSlot &slot)
{
    cJSON *root = cJSON_ParseWithLength(json_str, len);
    if (!root) return;

    (void)idx;
    const HaKind kind = slot_kind(slot.entity);
    const cJSON *jst = cJSON_GetObjectItem(root, "state");
    if (cJSON_IsString(jst) && jst->valuestring) {
        slot.valid = true;
        if (strcmp(jst->valuestring, "unavailable") == 0 || strcmp(jst->valuestring, "unknown") == 0) {
            slot.unavailable = true;
            slot.is_on = false;
        } else {
            slot.unavailable = false;
            if (kind == HaKind::MediaPlayer) {
                slot.is_on = (strcmp(jst->valuestring, "playing") == 0);
            } else if (kind == HaKind::InputSelect) {
                slot.is_on = (jst->valuestring[0] != '\0');
                copy_utf8_trunc(slot.cur_option, sizeof(slot.cur_option), jst->valuestring);
            } else {
                slot.is_on = (strcmp(jst->valuestring, "on") == 0);
            }
        }
    }

    const cJSON *attr = cJSON_GetObjectItem(root, "attributes");
    if (attr) {
        if (!slot.custom_label) {
            const cJSON *jfn = cJSON_GetObjectItem(attr, "friendly_name");
            if (cJSON_IsString(jfn) && jfn->valuestring && jfn->valuestring[0]) {
                copy_utf8_trunc(slot.label, sizeof(slot.label), jfn->valuestring);
            }
        }
        if (kind == HaKind::Light) {
            const cJSON *jb = cJSON_GetObjectItem(attr, "brightness");
            if (cJSON_IsNumber(jb)) {
                slot.pct = std::clamp((int)std::lround(jb->valuedouble * 100.0 / 255.0), 1, 100);
            } else if (!slot.is_on) {
                slot.pct = 0;
            }
            const cJSON *jmink = cJSON_GetObjectItem(attr, "min_color_temp_kelvin");
            const cJSON *jmaxk = cJSON_GetObjectItem(attr, "max_color_temp_kelvin");
            if (cJSON_IsNumber(jmink) && jmink->valuedouble >= 1500 && jmink->valuedouble <= 6500) {
                slot.min_kelvin = (int)std::lround(jmink->valuedouble);
            }
            if (cJSON_IsNumber(jmaxk) && jmaxk->valuedouble >= 2000 && jmaxk->valuedouble <= 9000) {
                slot.max_kelvin = (int)std::lround(jmaxk->valuedouble);
            }
            int kmin = (slot.min_kelvin >= 1500) ? slot.min_kelvin : 2700;
            int kmax = (slot.max_kelvin >= kmin) ? slot.max_kelvin : 6500;
            const cJSON *jk = cJSON_GetObjectItem(attr, "color_temp_kelvin");
            if (cJSON_IsNumber(jk)) {
                slot.kelvin = std::clamp((int)std::lround(jk->valuedouble), kmin, kmax);
            }
        } else if (kind == HaKind::Fan) {
            const cJSON *jp = cJSON_GetObjectItem(attr, "percentage");
            if (cJSON_IsNumber(jp)) {
                slot.pct = std::clamp((int)std::lround(jp->valuedouble), 0, 100);
            }
            const cJSON *jo = cJSON_GetObjectItem(attr, "oscillating");
            if (cJSON_IsBool(jo)) slot.extra_flg = cJSON_IsTrue(jo);
            const cJSON *jpm = cJSON_GetObjectItem(attr, "preset_mode");
            if (cJSON_IsString(jpm) && jpm->valuestring) {
                copy_utf8_trunc(slot.preset, sizeof(slot.preset), jpm->valuestring);
            }
            const cJSON *jpms = cJSON_GetObjectItem(attr, "preset_modes");
            if (cJSON_IsArray(jpms)) {
                int n = cJSON_GetArraySize(jpms);
                slot.preset_mode_count = 0;
                for (int k = 0; k < n && slot.preset_mode_count < 2; ++k) {
                    const cJSON *it = cJSON_GetArrayItem(jpms, k);
                    if (cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
                        copy_utf8_trunc(slot.preset_modes[slot.preset_mode_count++], 24, it->valuestring);
                    }
                }
            }
        } else if (kind == HaKind::InputSelect) {
            const cJSON *jopts = cJSON_GetObjectItem(attr, "options");
            if (cJSON_IsArray(jopts)) {
                int n = cJSON_GetArraySize(jopts);
                slot.opt_count = 0;
                for (int k = 0; k < n && slot.opt_count < 6; ++k) {
                    const cJSON *it = cJSON_GetArrayItem(jopts, k);
                    if (cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
                        copy_utf8_trunc(slot.options[slot.opt_count++], 24, it->valuestring);
                    }
                }
            }
        } else if (kind == HaKind::MediaPlayer) {
            const cJSON *jv = cJSON_GetObjectItem(attr, "volume_level");
            if (cJSON_IsNumber(jv)) {
                slot.pct = std::clamp((int)std::lround(jv->valuedouble * 100.0), 0, 100);
            }
            const cJSON *jm = cJSON_GetObjectItem(attr, "is_volume_muted");
            if (cJSON_IsBool(jm)) slot.extra_flg = cJSON_IsTrue(jm);
            const cJSON *jt = cJSON_GetObjectItem(attr, "media_title");
            if (cJSON_IsString(jt) && jt->valuestring && strcmp(jt->valuestring, "None") != 0) {
                copy_utf8_trunc(slot.media_title, sizeof(slot.media_title), jt->valuestring);
            } else {
                slot.media_title[0] = '\0';
            }
        }
    }
    cJSON_Delete(root);
}


static constexpr size_t kCamHttpMaxBytes = 256 * 1024;
static constexpr int kCamMaxW = 240;
static constexpr int kCamMaxH = 180;

struct CamJpgMem {
    const uint8_t *data;
    size_t len;
    size_t pos;
    uint8_t *out;
    int out_w;
    int out_h;
};

static UINT cam_jpg_in(JDEC *jd, BYTE *buff, UINT nbyte)
{
    CamJpgMem *m = static_cast<CamJpgMem *>(jd->device);
    if (!m || m->pos >= m->len) return 0;
    size_t rem = m->len - m->pos;
    size_t n = (nbyte < rem) ? (size_t)nbyte : rem;
    if (buff && n > 0) memcpy(buff, m->data + m->pos, n);
    m->pos += n;
    return (UINT)n;
}

static UINT cam_jpg_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    CamJpgMem *m = static_cast<CamJpgMem *>(jd->device);
    if (!m || !m->out || !bitmap || !rect) return 0;
    const uint8_t *src = static_cast<const uint8_t *>(bitmap);
    const int rw = rect->right - rect->left + 1;
    const int rh = rect->bottom - rect->top + 1;
    static const uint8_t kBayer2x2[4] = {0, 42, 64, 21};
    for (int j = 0; j < rh; ++j) {
        int dy = rect->top + j;
        if (dy >= m->out_h) break;
        const uint8_t *row = src + j * rw * 3;
        for (int i = 0; i < rw; ++i) {
            int dx = rect->left + i;
            if (dx >= m->out_w) break;
            int r = row[i * 3 + 0];
            int g = row[i * 3 + 1];
            int b = row[i * 3 + 2];
            int lum = (r * 77 + g * 150 + b * 29) >> 8;
            int d = kBayer2x2[((dy & 1) << 1) | (dx & 1)];
            int v = lum + (d - 32) / 2;
            uint8_t q;
            if (v >= 192) q = 0;      /* White */
            else if (v >= 128) q = 1; /* LightGray */
            else if (v >= 64) q = 2;  /* DarkGray */
            else q = 3;               /* Black */
            m->out[dy * m->out_w + dx] = q;
        }
    }
    return 1;
}

static void clear_cam_buf_locked(HaRuntime *rt)
{
    if (!rt) return;
    if (rt->cam_gray) {
        free(rt->cam_gray);
        rt->cam_gray = nullptr;
    }
    rt->cam_w = 0;
    rt->cam_h = 0;
}

static void fetch_camera_proxy(const char *base_url, const char *token, int slot_idx, const char *entity)
{
    if (!ha_valid_url_scheme(base_url) || !token || !token[0] || !ha_entity_id_safe(entity)) return;
    char url[224];
    size_t blen = strlen(base_url);
    while (blen > 0 && base_url[blen - 1] == '/') blen--;
    int ulen = snprintf(url, sizeof(url), "%.*s/api/camera_proxy/%.63s", (int)blen, base_url, entity);
    if (ulen < 0 || (size_t)ulen >= sizeof(url)) return;

    auto set_msg = [&](const char *msg, bool clear_buf) {
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_rt) {
                if (clear_buf || s_rt->cam_slot != slot_idx) clear_cam_buf_locked(s_rt);
                s_rt->cam_slot = slot_idx;
                copy_utf8_trunc(s_rt->cam_msg, sizeof(s_rt->cam_msg), msg);
            }
            xSemaphoreGive(s_mtx);
        }
        s_dirty.store(true);
    };

    char auth[280];
    int alen = snprintf(auth, sizeof(auth), "Bearer %s", token);
    if (alen < 0 || static_cast<size_t>(alen) >= sizeof(auth)) {
        ha_secure_zero(auth, sizeof(auth));
        set_msg("Token 長度超限", true);
        return;
    }

    esp_http_client_config_t cfg = muse_http_util::make_http_config(url, 6000, 4096, 512);

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        ha_secure_zero(auth, sizeof(auth));
        set_msg("HTTP 初始化失敗", true);
        return;
    }
    esp_http_client_set_header(cli, "Authorization", auth);

    uint8_t *jpg = nullptr;
    size_t jpg_len = 0;
    int http_st = 0;
    int64_t expected_cl = -1;
    bool had_err = false;
    esp_err_t err = esp_http_client_open(cli, 0);
    if (err == ESP_OK) {
        int64_t cl = esp_http_client_fetch_headers(cli);
        expected_cl = cl;
        http_st = esp_http_client_get_status_code(cli);
        if (http_st >= 200 && http_st < 300) {
            if (cl > (int64_t)kCamHttpMaxBytes) {
                set_msg("影像過大 (>256KB)", true);
                had_err = true;
            } else {
                size_t cap = (cl > 0 && cl <= (int64_t)kCamHttpMaxBytes) ? (size_t)cl : kCamHttpMaxBytes;
                jpg = static_cast<uint8_t *>(muse_eink_util::psram_malloc(cap));
                if (!jpg) {
                    set_msg("PSRAM 不足", true);
                    had_err = true;
                } else {
                    while (jpg_len < cap && s_open.load()) {
                        int n = esp_http_client_read(cli, reinterpret_cast<char *>(jpg + jpg_len),
                                                     std::min<size_t>(4096, cap - jpg_len));
                        if (n <= 0) break;
                        jpg_len += (size_t)n;
                    }
                    if (cl <= 0 && jpg_len >= kCamHttpMaxBytes) {
                        char probe = 0;
                        if (esp_http_client_read(cli, &probe, 1) > 0) {
                            free(jpg);
                            jpg = nullptr;
                            jpg_len = 0;
                            set_msg("影像過大 (>256KB)", true);
                            had_err = true;
                        }
                    }
                }
            }
        } else {
            char em[48];
            snprintf(em, sizeof(em), "抓圖失敗 (HTTP %d)", http_st);
            set_msg(em, true);
            had_err = true;
        }
    } else {
        set_msg("Camera 連線逾時", true);
        had_err = true;
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    ha_secure_zero(auth, sizeof(auth));

    if (!jpg || jpg_len < 4) {
        if (jpg) free(jpg);
        if (!had_err) set_msg("影像內容為空", true);
        return;
    }
    if (expected_cl > 0 && jpg_len < (size_t)expected_cl) {
        free(jpg);
        set_msg("抓圖中斷 (不完整)", true);
        return;
    }

    if (!(jpg[0] == 0xFF && jpg[1] == 0xD8)) {
        bool is_png = (jpg_len >= 4 && jpg[0] == 0x89 && jpg[1] == 'P' && jpg[2] == 'N' && jpg[3] == 'G');
        free(jpg);
        set_msg(is_png ? "格式不支援 (PNG，需 JPEG)" : "格式非 JPEG 影像", true);
        return;
    }

    uint8_t *pool = static_cast<uint8_t *>(muse_eink_util::psram_malloc(4096));
    if (!pool) {
        free(jpg);
        set_msg("解碼記憶體不足", true);
        return;
    }

    JDEC jd = {};
    CamJpgMem ctx = {jpg, jpg_len, 0, nullptr, 0, 0};
    JRESULT jr = jd_prepare(&jd, cam_jpg_in, pool, 4096, &ctx);
    if (jr != JDR_OK || jd.width == 0 || jd.height == 0) {
        free(pool);
        free(jpg);
        set_msg("JPEG 解析失敗", true);
        return;
    }

    uint8_t scale = 0;
    while (scale < 3 && (((jd.width >> scale) > kCamMaxW) || ((jd.height >> scale) > kCamMaxH))) {
        scale++;
    }
    int dw = (int)(jd.width >> scale);
    int dh = (int)(jd.height >> scale);
    int cw = std::min(dw, kCamMaxW);
    int ch = std::min(dh, kCamMaxH);
    if (cw <= 0 || ch <= 0) {
        free(pool);
        free(jpg);
        set_msg("JPEG 尺寸無效", true);
        return;
    }

    uint8_t *gray = static_cast<uint8_t *>(muse_eink_util::psram_calloc((size_t)(cw * ch), 1));
    if (!gray) {
        free(pool);
        free(jpg);
        set_msg("預覽 PSRAM 不足", true);
        return;
    }
    ctx.out = gray;
    ctx.out_w = cw;
    ctx.out_h = ch;
    jr = jd_decomp(&jd, cam_jpg_out, scale);
    free(pool);
    free(jpg);
    if (jr != JDR_OK) {
        free(gray);
        set_msg("JPEG 解碼失敗", true);
        return;
    }

    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_rt) {
            if (s_rt->cam_gray) free(s_rt->cam_gray);
            s_rt->cam_gray = gray;
            s_rt->cam_w = cw;
            s_rt->cam_h = ch;
            s_rt->cam_slot = slot_idx;
            snprintf(s_rt->cam_msg, sizeof(s_rt->cam_msg), "已載入 %dx%d（點擊重抓）", cw, ch);
            gray = nullptr;
        }
        xSemaphoreGive(s_mtx);
    }
    if (gray) free(gray);
    s_dirty.store(true);
}

static void ha_worker_task(void *)
{
    for (;;) {
        while (s_open.load()) {
            if (!s_poll_req.load(std::memory_order_acquire) &&
                s_cam_req_slot.load(std::memory_order_acquire) < 0 &&
                s_cmd_pending.load(std::memory_order_acquire) <= 0) {
                vTaskDelay(pdMS_TO_TICKS(250));
                continue;
            }
        HaCmd cmd = {};
        char base_url[128] = {};
        char token[256] = {};
        char ents[kDevSlots][64] = {};
        char *buf = nullptr;
        bool do_poll = false;

        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (s_rt) {
                snprintf(base_url, sizeof(base_url), "%s", s_rt->ha_url);
                snprintf(token, sizeof(token), "%s", s_rt->ha_token);
                for (int i = 0; i < kDevSlots; ++i) {
                    snprintf(ents[i], sizeof(ents[i]), "%s", s_rt->slots[i].entity);
                }
                buf = s_rt->http_buf;
                if (s_rt->cmd_count > 0) {
                    cmd = s_rt->cmd_q[s_rt->cmd_head];
                    s_rt->cmd_q[s_rt->cmd_head].pending = false;
                    s_rt->cmd_head = (s_rt->cmd_head + 1) % kCmdQueueCap;
                    s_rt->cmd_count--;
                    s_cmd_pending.store(s_rt->cmd_count, std::memory_order_release);
                }
            }
            xSemaphoreGive(s_mtx);
        }

        if (!s_open.load()) { ha_secure_zero(token, sizeof(token)); break; }

        if (cmd.pending && buf && base_url[0] && token[0] && wifi_connected()) {
            char path[80];
            snprintf(path, sizeof(path), "/api/services/%s/%s", cmd.domain, cmd.service);
            int st = 0;
            bool ok = ha_http_request(base_url, token, path, cmd.payload, buf, kHttpBufCap, &st);
            if (!ok && (st == 400 || st == 500) &&
                strcmp(cmd.domain, "media_player") == 0 && strcmp(cmd.service, "media_stop") == 0) {
                snprintf(path, sizeof(path), "/api/services/media_player/media_pause");
                ok = ha_http_request(base_url, token, path, cmd.payload, buf, kHttpBufCap, &st);
            }
            if (!ok) {
                ESP_LOGW(TAG, "HA service %s/%s failed (%d)", cmd.domain, cmd.service, st);
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "HA 指令失敗 (%d)", st);
                    xSemaphoreGive(s_mtx);
                }
                s_dirty.store(true);
            }
            do_poll = true;
        } else if (s_poll_req.exchange(false)) {
            do_poll = true;
        }

        if (do_poll && s_open.load()) {
            if (!base_url[0] || !token[0]) {
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "請用序列埠 ha_url= / ha_token= 設定 HA");
                    xSemaphoreGive(s_mtx);
                }
                s_dirty.store(true);
            } else if (!wifi_connected()) {
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "Wi-Fi 未連線");
                    xSemaphoreGive(s_mtx);
                }
                s_dirty.store(true);
            } else if (buf) {
                s_fetching.store(true);
                int ok_cnt = 0;
                for (int i = 0; i < kDevSlots && s_open.load(); ++i) {
                    if (!ents[i][0] || !ha_entity_id_safe(ents[i])) continue;
                    char path[96];
                    snprintf(path, sizeof(path), "/api/states/%.63s", ents[i]);
                    int st = 0;
                    if (ha_http_request(base_url, token, path, nullptr, buf, kHttpBufCap, &st)) {
                        HaSlot updated = {};
                        bool got_slot = false;
                        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                            if (s_rt) {
                                updated = s_rt->slots[i];
                                got_slot = true;
                            }
                            xSemaphoreGive(s_mtx);
                        }
                        if (got_slot) {
                            parse_entity_state(i, buf, strlen(buf), updated);
                            if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                                if (s_rt && strcmp(s_rt->slots[i].entity, ents[i]) == 0) {
                                    s_rt->slots[i] = updated;
                                }
                                xSemaphoreGive(s_mtx);
                            }
                            ok_cnt++;
                        }
                    } else if (st == 0) {
                        /* Transport timeout / host unreachable: abort remaining slots to avoid 32s hang */
                        break;
                    }
                }
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) {
                        if (ok_cnt == kDevSlots) snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "區網連線正常");
                        else if (ok_cnt > 0) snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "部分連線 (%d/%d)", ok_cnt, kDevSlots);
                        else snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "HA 離線或 Token 錯誤");
                    }
                    xSemaphoreGive(s_mtx);
                }
                /* P1-21: exponential backoff (8s -> 24s -> 60s) when HA host is unreachable */
                if (ok_cnt > 0) {
                    s_poll_backoff_us.store(kPollIntervalUs, std::memory_order_relaxed);
                } else {
                    int64_t cur_bo = s_poll_backoff_us.load(std::memory_order_relaxed);
                    int64_t nxt_bo = (cur_bo < 24LL * 1000000LL) ? (24LL * 1000000LL) : (60LL * 1000000LL);
                    s_poll_backoff_us.store(nxt_bo, std::memory_order_relaxed);
                }
                s_last_poll_us.store(esp_timer_get_time(), std::memory_order_release);
                s_fetching.store(false);
                s_dirty.store(true);
            }
        }

        int cam_idx = s_cam_req_slot.exchange(-1);
        if (cam_idx >= 0 && cam_idx < kDevSlots && s_open.load() &&
            base_url[0] && token[0] && wifi_connected() && ents[cam_idx][0] &&
            slot_kind(ents[cam_idx]) == HaKind::Camera) {
            s_fetching.store(true);
            fetch_camera_proxy(base_url, token, cam_idx, ents[cam_idx]);
            s_fetching.store(false);
        }

            ha_secure_zero(token, sizeof(token));
            vTaskDelay(pdMS_TO_TICKS(100));
        }

        /* Unload all HA runtime buffers immediately on exit, unless re-opened before lock */
        if (s_mtx && xSemaphoreTake(s_mtx, portMAX_DELAY) == pdTRUE) {
            if (s_open.load()) {
                xSemaphoreGive(s_mtx);
                continue;
            }
            free_runtime_locked();
            s_fetching.store(false);
            s_worker_task = nullptr;
            xSemaphoreGive(s_mtx);
        } else {
            s_fetching.store(false);
        }
        break;
    }
    vTaskDelete(nullptr);
}

static void load_nvs_config(HaRuntime *rt, bool load_frames = true)
{
    for (int i = 0; i < kDevSlots; ++i) {
        snprintf(rt->slots[i].entity, sizeof(rt->slots[i].entity), "%s", kDefaultEntities[i]);
        snprintf(rt->slots[i].label, sizeof(rt->slots[i].label), "%s", kDefaultLabels[i]);
        rt->slots[i].pct = (i <= 3) ? 70 : 40;
        rt->slots[i].kelvin = 4000;
    }

    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) == ESP_OK) {
        size_t ulen = sizeof(rt->ha_url);
        if (nvs_get_str(h, "ha_url", rt->ha_url, &ulen) != ESP_OK) rt->ha_url[0] = '\0';
        size_t tlen = sizeof(rt->ha_token);
        if (nvs_get_str(h, "ha_token", rt->ha_token, &tlen) != ESP_OK) rt->ha_token[0] = '\0';
        for (int i = 0; i < kDevSlots; ++i) {
            char ek[8], lk[8];
            snprintf(ek, sizeof(ek), "e%d", i);
            snprintf(lk, sizeof(lk), "l%d", i);
            char ev[64] = {}, lv[24] = {};
            size_t el = sizeof(ev);
            if (nvs_get_str(h, ek, ev, &el) == ESP_OK && ev[0]) {
                snprintf(rt->slots[i].entity, sizeof(rt->slots[i].entity), "%s", ev);
                rt->slots[i].custom_entity = true;
                const char *dot = strchr(ev, '.');
                if (dot && dot[1]) {
                    copy_utf8_trunc(rt->slots[i].label, sizeof(rt->slots[i].label), dot + 1);
                }
                rt->slots[i].pct = (slot_kind(ev) == HaKind::Light) ? 70 : 40;
            }
            size_t ll = sizeof(lv);
            if (nvs_get_str(h, lk, lv, &ll) == ESP_OK && lv[0]) {
                copy_utf8_trunc(rt->slots[i].label, sizeof(rt->slots[i].label), lv);
                rt->slots[i].custom_label = true;
            }
        }
        nvs_close(h);
    }

    (void)load_frames;
}

void ha_open(void)
{
    static portMUX_TYPE s_ha_mux = portMUX_INITIALIZER_UNLOCKED;
    muse_eink_util::ensure_mutex(s_mtx, s_ha_mux);

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (!s_rt) {
        s_rt = static_cast<HaRuntime *>(muse_eink_util::psram_calloc(1, sizeof(HaRuntime)));
        if (!s_rt) s_rt = static_cast<HaRuntime *>(calloc(1, sizeof(HaRuntime)));
        if (s_rt) {
            s_rt->http_buf = static_cast<char *>(muse_eink_util::psram_malloc(kHttpBufCap));
            s_rt->subpage_dev = -1;
            s_rt->page = 0;
            snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "連線檢查中...");
            load_nvs_config(s_rt);
        }
    }
    if (s_rt && !s_rt->http_buf) {
        s_rt->http_buf = static_cast<char *>(muse_eink_util::psram_malloc(kHttpBufCap));
    }
    const bool buf_ready = (s_rt && s_rt->http_buf);
    s_open.store(true);
    s_dirty.store(false);
    s_poll_req.store(buf_ready);
    s_last_poll_us = 0;
    s_poll_backoff_us.store(kPollIntervalUs, std::memory_order_relaxed);
    if (!buf_ready) {
        if (s_rt) snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "記憶體不足，無法連線");
    } else if (!s_worker_task) {
        if (xTaskCreatePinnedToCore(ha_worker_task, "ha_rest", 10240, nullptr, 3, &s_worker_task, 1) != pdPASS) {
            s_worker_task = nullptr;
            if (s_rt) snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "背景任務啟動失敗");
        }
    }
    xSemaphoreGive(s_mtx);

    navigation_changed();
    request_draw();
}

void ha_close(void)
{
    s_open.store(false);
    s_poll_req.store(false);
    /* If worker task already exited or never started, free immediately */
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (!s_worker_task) {
            free_runtime_locked();
        }
        xSemaphoreGive(s_mtx);
    }
    navigation_changed();
    request_draw();
}

bool ha_is_open(void) { return s_open.load(); }

bool ha_has_token(void)
{
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = 0;
    esp_err_t e = nvs_get_str(h, "ha_token", nullptr, &len);
    nvs_close(h);
    return (e == ESP_OK && len > 1u);
}

static void queue_service(const char *domain, const char *service, const char *payload)
{
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
    if (s_rt) {
        if (s_rt->cmd_count < kCmdQueueCap) {
            HaCmd &slot = s_rt->cmd_q[s_rt->cmd_tail];
            snprintf(slot.domain, sizeof(slot.domain), "%s", domain);
            snprintf(slot.service, sizeof(slot.service), "%s", service);
            snprintf(slot.payload, sizeof(slot.payload), "%s", payload);
            slot.pending = true;
            s_rt->cmd_tail = (s_rt->cmd_tail + 1) % kCmdQueueCap;
            s_rt->cmd_count++;
            s_cmd_pending.store(s_rt->cmd_count, std::memory_order_release);
        } else {
            ESP_LOGW(TAG, "HA cmd queue full, dropping %s/%s", domain, service);
        }
    }
    xSemaphoreGive(s_mtx);
}

/* --- FreeInk Drawing Helpers (Taurus 2x2 Quadrant Layout) --- */
static constexpr int kHeaderH = 66;

static void draw_circle_ring(freeink::ui::DisplayTarget *t, int cx, int cy, int r, int thick, Color c)
{
    if (!t || r < 0 || thick <= 0) return;
    Paint p = Paint::solid(c);
    const int r2 = r * r;
    const int ri = r - thick;
    const int ri2 = (ri > 0) ? (ri * ri) : 0;
    for (int y = -r; y <= r; ++y) {
        const int y2 = y * y;
        int run_start = 0;
        bool in_run = false;
        for (int x = -r; x <= r + 1; ++x) {
            const bool hit = (x <= r) && ((x * x + y2) <= r2) && ((x * x + y2) >= ri2);
            if (hit && !in_run) {
                run_start = x;
                in_run = true;
            } else if (!hit && in_run) {
                t->fill(Rect{(int16_t)(cx + run_start), (int16_t)(cy + y), (int16_t)(x - run_start), 1}, p);
                in_run = false;
            }
        }
    }
}

struct HaLightPreset {
    const char *label;
    int kelvin;
    int pct;
    bool is_rgb;
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

static constexpr HaLightPreset kLightPresets[8] = {
    {"閱讀光", 4000, 80,  false, 0, 0, 0},
    {"日光白", 5800, 100, false, 0, 0, 0},
    {"柔暖黃", 2700, 65,  false, 0, 0, 0},
    {"微夜燈", 2700, 12,  false, 0, 0, 0},
    {"冰海藍", 6500, 60,  true, 60, 170, 255},
    {"暖琥紅", 2700, 45,  true, 255, 75, 55},
    {"森青綠", 4600, 60,  true, 55, 220, 110},
    {"薰衣紫", 3200, 35,  true, 185, 85, 255},
};

static void draw_ha_chevron_left(freeink::ui::DisplayTarget *t, int cx, int cy, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    t->line(freeink::ui::Point{(int16_t)(cx + 4), (int16_t)(cy - 7)},
            freeink::ui::Point{(int16_t)(cx - 4), (int16_t)cy}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx - 4), (int16_t)cy},
            freeink::ui::Point{(int16_t)(cx + 4), (int16_t)(cy + 7)}, 2, ink);
}

static void draw_ha_chevron_right(freeink::ui::DisplayTarget *t, int cx, int cy, Color col = Color::Black)
{
    if (!t) return;
    Paint ink = Paint::solid(col);
    t->line(freeink::ui::Point{(int16_t)(cx - 4), (int16_t)(cy - 7)},
            freeink::ui::Point{(int16_t)(cx + 4), (int16_t)cy}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx + 4), (int16_t)cy},
            freeink::ui::Point{(int16_t)(cx - 4), (int16_t)(cy + 7)}, 2, ink);
}

/* Shared circular liquid water-level gauge (used by Light, Fan, and Speaker). */
static void draw_circle_level_fill(freeink::ui::DisplayTarget *t, int cx, int cy, int r,
                                   int pct, bool dither_fill)
{
    Paint fill_p = dither_fill ? Paint::dither(Color::LightGray) : Paint::solid(Color::Black);
    Paint white = Paint::solid(Color::White);
    for (int py = -r; py <= r; ++py) {
        int dx = (int)sqrtf(std::max(0.0f, (float)(r * r - py * py)));
        t->fill(Rect{(int16_t)(cx - dx), (int16_t)(cy + py), (int16_t)(2 * dx + 1), 1}, white);
    }
    int clamped = std::clamp(pct, 0, 100);
    if (clamped > 0) {
        int fill_y = cy + r - ((2 * r * clamped) / 100);
        for (int py = std::max(cy - r, fill_y); py <= cy + r; ++py) {
            int dy = py - cy;
            int dx = (int)sqrtf(std::max(0.0f, (float)(r * r - dy * dy)));
            t->fill(Rect{(int16_t)(cx - dx), (int16_t)py, (int16_t)(2 * dx + 1), 1}, fill_p);
        }
    }
}

static void draw_level_badge_text(int cx, int cy, bool active_solid, int pct, const char *override_txt)
{
    char pbuf[16];
    if (override_txt) {
        snprintf(pbuf, sizeof(pbuf), "%s", override_txt);
    } else if (pct > 0) {
        snprintf(pbuf, sizeof(pbuf), "%d%%", std::clamp(pct, 0, 100));
    } else {
        snprintf(pbuf, sizeof(pbuf), "關");
    }
    /* High contrast at any liquid level: white text on deep fill (>=72%),
       white halo pill behind black text in the mid-zone (25..71%) so the fill edge never slices digits. */
    if (active_solid && pct >= 72) {
        draw_text_centered(cx, cy - 11, FONT_M20, pbuf, Color::White);
    } else if (active_solid && pct >= 25) {
        auto *t = target();
        if (t) {
            int tw = text_width(FONT_M20, pbuf);
            int pw = tw + 10;
            int ph = 24;
            t->fill(Rect{(int16_t)(cx - pw / 2), (int16_t)(cy - ph / 2), (int16_t)pw, (int16_t)ph},
                    Paint::solid(Color::White), 8);
        }
        draw_text_centered(cx, cy - 11, FONT_M20, pbuf, Color::Black);
    } else {
        draw_text_centered(cx, cy - 11, FONT_M20, pbuf, Color::Black);
    }
}

void draw_frame_icon(freeink::ui::DisplayTarget *t, int cx, int cy, int r)
{
    Paint ink = Paint::solid(Color::Black);
    Paint white = Paint::solid(Color::White);
    int w = r * 2 + 8;
    int h = (r * 3) / 2 + 6;
    int x0 = cx - w / 2;
    int y0 = cy - h / 2;
    t->fill(Rect{(int16_t)x0, (int16_t)y0, (int16_t)w, (int16_t)h}, white, 8);
    t->stroke(Rect{(int16_t)x0, (int16_t)y0, (int16_t)w, (int16_t)h}, ink, 3, 8);
    /* Minimal sun + mountain silhouette */
    draw_circle_ring(t, x0 + w / 4 + 2, y0 + h / 3, 5, 2, Color::Black);
    t->line(freeink::ui::Point{(int16_t)(x0 + 6), (int16_t)(y0 + h - 8)},
            freeink::ui::Point{(int16_t)(x0 + w / 2 - 4), (int16_t)(y0 + h / 2 - 2)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(x0 + w / 2 - 4), (int16_t)(y0 + h / 2 - 2)},
            freeink::ui::Point{(int16_t)(x0 + w - 20), (int16_t)(y0 + h - 8)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(x0 + w / 2 + 4), (int16_t)(y0 + h - 8)},
            freeink::ui::Point{(int16_t)(x0 + w - 16), (int16_t)(y0 + h / 2 + 2)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(x0 + w - 16), (int16_t)(y0 + h / 2 + 2)},
            freeink::ui::Point{(int16_t)(x0 + w - 6), (int16_t)(y0 + h - 8)}, 2, ink);
}

static void draw_bulb_icon(freeink::ui::DisplayTarget *t, int cx, int cy, int r, bool is_on, int pct)
{
    Paint ink = Paint::solid(Color::Black);
    int clamped = is_on ? std::clamp(pct, 1, 100) : 0;
    draw_circle_level_fill(t, cx, cy, r, clamped, false);
    draw_circle_ring(t, cx, cy, r, 3, Color::Black);
    t->fill(Rect{(int16_t)(cx - r / 3), (int16_t)(cy + r - 2), (int16_t)((r * 2) / 3), 8}, ink);
    t->fill(Rect{(int16_t)(cx - r / 4), (int16_t)(cy + r + 8), (int16_t)(r / 2), 4}, ink);
    t->fill(Rect{(int16_t)(cx - r / 5), (int16_t)(cy + r + 14), (int16_t)((r * 2) / 5), 3}, ink);
    draw_level_badge_text(cx, cy, is_on, clamped, is_on ? nullptr : "關");
}

static void draw_fan_icon(freeink::ui::DisplayTarget *t, int cx, int cy, int r, bool is_on, int pct, bool osc)
{
    Paint ink = Paint::solid(Color::Black);
    Paint white = Paint::solid(Color::White);
    int clamped = is_on ? std::clamp(pct, 1, 100) : 0;
    int rcy = cy - 6;
    int rr = r - 6;
    /* Clean outer ring with crisp 3-blade rotor inside */
    t->fill(Rect{(int16_t)(cx - rr), (int16_t)(rcy - rr), (int16_t)(2 * rr), (int16_t)(2 * rr)}, white, (int16_t)rr);
    draw_circle_ring(t, cx, rcy, rr, is_on ? 3 : 2, Color::Black);

    const float angs[3] = { -1.5708f, 0.5236f, 2.6180f };
    for (int i = 0; i < 3; ++i) {
        float a = angs[i];
        float perp = a + 1.5708f;
        /* Tapered blade lobe using 3 layered circles along the blade axis */
        int b1x = cx + (int)lroundf(cosf(a) * (rr * 0.34f));
        int b1y = rcy + (int)lroundf(sinf(a) * (rr * 0.34f));
        int b2x = cx + (int)lroundf(cosf(a) * (rr * 0.56f)) + (int)lroundf(cosf(perp) * 3.0f);
        int b2y = rcy + (int)lroundf(sinf(a) * (rr * 0.56f)) + (int)lroundf(sinf(perp) * 3.0f);
        int b3x = cx + (int)lroundf(cosf(a) * (rr * 0.72f)) + (int)lroundf(cosf(perp) * 1.5f);
        int b3y = rcy + (int)lroundf(sinf(a) * (rr * 0.72f)) + (int)lroundf(sinf(perp) * 1.5f);
        if (is_on) {
            t->fill(Rect{(int16_t)(b1x - 5), (int16_t)(b1y - 5), 10, 10}, ink, 5);
            t->fill(Rect{(int16_t)(b2x - 7), (int16_t)(b2y - 7), 14, 14}, ink, 7);
            t->fill(Rect{(int16_t)(b3x - 5), (int16_t)(b3y - 5), 10, 10}, ink, 5);
        } else {
            draw_circle_ring(t, b2x, b2y, 6, 2, Color::Black);
            t->line(freeink::ui::Point{(int16_t)cx, (int16_t)rcy},
                    freeink::ui::Point{(int16_t)b1x, (int16_t)b1y}, 2, ink);
        }
    }
    /* Rotor hub */
    t->fill(Rect{(int16_t)(cx - 5), (int16_t)(rcy - 5), 10, 10}, is_on ? ink : white, 5);
    if (is_on) t->fill(Rect{(int16_t)(cx - 2), (int16_t)(rcy - 2), 4, 4}, white, 2);
    else draw_circle_ring(t, cx, rcy, 5, 2, Color::Black);

    if (osc && is_on) {
        /* Oscillation arrow badge at top-right */
        t->fill(Rect{(int16_t)(cx + rr - 2), (int16_t)(rcy - rr + 2), 10, 2}, ink);
        t->fill(Rect{(int16_t)(cx + rr - 2), (int16_t)(rcy - rr), 2, 6}, ink);
        t->fill(Rect{(int16_t)(cx + rr + 6), (int16_t)(rcy - rr), 2, 6}, ink);
    }

    /* Wind-strength bars below the rotor (1=弱, 2=中, 3=強) */
    const int bar_y_base = rcy + rr + 14;
    int bars = 0;
    if (is_on) bars = (clamped <= 33) ? 1 : ((clamped <= 66) ? 2 : 3);
    const int bar_h[3] = { 6, 10, 14 };
    const int bar_w = 8;
    const int bar_gap = 4;
    int bx0 = cx - (3 * bar_w + 2 * bar_gap) / 2;
    if (!is_on) {
        draw_text_centered(cx, rcy + rr + 2, FONT_M16, "關", Color::Black);
    } else {
        for (int b = 0; b < 3; ++b) {
            int bx = bx0 + b * (bar_w + bar_gap);
            int by = bar_y_base - bar_h[b];
            Rect br{(int16_t)bx, (int16_t)by, (int16_t)bar_w, (int16_t)bar_h[b]};
            if (b < bars) t->fill(br, ink, 2);
            else t->stroke(br, ink, 1, 2);
        }
    }
}

static void draw_speaker_icon(freeink::ui::DisplayTarget *t, int cx, int cy, int r, bool is_on, int pct, bool online)
{
    Paint ink = Paint::solid(Color::Black);
    int clamped = std::clamp(pct, 0, 100);
    int sy = cy - 6;
    /* Bold speaker cone shifted slightly left to leave room for 1-3 volume wave arcs */
    int sx = cx - 12;
    /* Speaker cabinet */
    t->fill(Rect{(int16_t)(sx - 12), (int16_t)(sy - 8), 10, 16}, ink, 2);
    /* Speaker cone trapezoid built from vertical slices for crisp solid fill */
    for (int i = 0; i <= 12; ++i) {
        int half_h = 8 + (i * 10) / 12;
        t->fill(Rect{(int16_t)(sx - 2 + i), (int16_t)(sy - half_h), 2, (int16_t)(half_h * 2)}, ink);
    }
    /* Sound wave arcs or mute slash */
    if (!online || !is_on || clamped == 0) {
        int mx = sx + 22;
        t->line(freeink::ui::Point{(int16_t)(mx - 7), (int16_t)(sy - 7)},
                freeink::ui::Point{(int16_t)(mx + 7), (int16_t)(sy + 7)}, 3, ink);
        t->line(freeink::ui::Point{(int16_t)(mx + 7), (int16_t)(sy - 7)},
                freeink::ui::Point{(int16_t)(mx - 7), (int16_t)(sy + 7)}, 3, ink);
    } else {
        int waves = (clamped <= 33) ? 1 : ((clamped <= 66) ? 2 : 3);
        const int wr[3] = { 10, 18, 26 };
        const int ax = sx + 10;
        for (int w = 0; w < waves; ++w) {
            int rad = wr[w];
            int prev_x = 0, prev_y = 0;
            for (int deg = -50; deg <= 50; deg += 10) {
                float a = deg * 0.0174533f;
                int px = ax + (int)lroundf(cosf(a) * rad);
                int py = sy + (int)lroundf(sinf(a) * rad);
                if (deg > -50) {
                    t->line(freeink::ui::Point{(int16_t)prev_x, (int16_t)prev_y},
                            freeink::ui::Point{(int16_t)px, (int16_t)py}, 3, ink);
                }
                prev_x = px;
                prev_y = py;
            }
        }
    }
    /* NEW-UX-6: hide stale default "40%" when speaker is offline/unpolled */
    char vbuf[16];
    if (!online) snprintf(vbuf, sizeof(vbuf), "--");
    else if (clamped > 0) snprintf(vbuf, sizeof(vbuf), "%d%%", clamped);
    else snprintf(vbuf, sizeof(vbuf), "靜音");
    draw_text_centered(cx, cy + r - 12, FONT_M20, vbuf, Color::Black);
}

/* NEW-UX-6: dedicated push-button icon for input_button/button/script (not toggle switch) */
static void draw_button_icon(freeink::ui::DisplayTarget *t, int cx, int cy, int r)
{
    Paint ink = Paint::solid(Color::Black);
    int rr = std::max(18, r - 6);
    draw_circle_ring(t, cx, cy, rr, 3, Color::Black);
    draw_circle_ring(t, cx, cy, rr - 7, 2, Color::Black);
    /* Crisp centered play/trigger triangle */
    for (int dx = -6; dx <= 8; ++dx) {
        int hh = std::max(1, (8 - dx) * 9 / 14);
        t->fill(Rect{(int16_t)(cx + dx), (int16_t)(cy - hh), 1, (int16_t)(hh * 2 + 1)}, ink);
    }
}

/* NEW-UX-6: dedicated mode-list icon for input_select (not toggle switch) */
static void draw_mode_select_icon(freeink::ui::DisplayTarget *t, int cx, int cy, int r, const char *opt)
{
    Paint ink = Paint::solid(Color::Black);
    const int bw = std::max(54, r * 2);
    const int bh = 34;
    const int bx = cx - bw / 2;
    const int by = cy - bh / 2;
    t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh}, ink, 2, 8);
    if (opt && opt[0]) {
        char fit[24];
        fit_utf8_text(FONT_M16, opt, bw - 12, fit, sizeof(fit));
        draw_text_centered(cx, cy - line_height(FONT_M16) / 2, FONT_M16, fit, Color::Black);
    } else {
        /* 3 horizontal mode bars with dot bullets */
        for (int i = -1; i <= 1; ++i) {
            int ly = cy + i * 8;
            t->fill(Rect{(int16_t)(cx - 16), (int16_t)(ly - 1), 4, 3}, ink);
            t->fill(Rect{(int16_t)(cx - 8), (int16_t)(ly - 1), 24, 2}, ink);
        }
    }
}

static void draw_switch_icon(freeink::ui::DisplayTarget *t, int cx, int cy, bool is_on)
{
    Paint ink = Paint::solid(Color::Black);
    Paint white = Paint::solid(Color::White);
    const int pw = 56;
    const int ph = 28;
    const int px = cx - pw / 2;
    const int py = cy - ph / 2;
    if (is_on) {
        t->fill(Rect{(int16_t)px, (int16_t)py, (int16_t)pw, (int16_t)ph}, ink, 14);
        int kx = px + pw - 14;
        int ky = cy;
        for (int dy = -9; dy <= 9; ++dy) {
            int dx = (int)sqrtf(std::max(0.0f, (float)(81 - dy * dy)));
            t->fill(Rect{(int16_t)(kx - dx), (int16_t)(ky + dy), (int16_t)(2 * dx + 1), 1}, white);
        }
    } else {
        t->stroke(Rect{(int16_t)px, (int16_t)py, (int16_t)pw, (int16_t)ph}, ink, 3, 14);
        int kx = px + 14;
        int ky = cy;
        for (int dy = -8; dy <= 8; ++dy) {
            int dx = (int)sqrtf(std::max(0.0f, (float)(64 - dy * dy)));
            t->fill(Rect{(int16_t)(kx - dx), (int16_t)(ky + dy), (int16_t)(2 * dx + 1), 1}, ink);
        }
    }
}

static void draw_slider_icon(freeink::ui::DisplayTarget *t, int cx, int cy)
{
    Paint ink = Paint::solid(Color::Black);
    Paint white = Paint::solid(Color::White);
    for (int k = -1; k <= 1; ++k) {
        int ly = cy + k * 11;
        t->fill(Rect{(int16_t)(cx - 14), (int16_t)(ly - 1), 28, 2}, ink);
        int kx = cx + (k == -1 ? -5 : (k == 0 ? 6 : -1));
        t->fill(Rect{(int16_t)(kx - 4), (int16_t)(ly - 4), 8, 8}, white);
        t->stroke(Rect{(int16_t)(kx - 4), (int16_t)(ly - 4), 8, 8}, ink, 2, 3);
    }
}

static void draw_subpage(freeink::ui::DisplayTarget *t, int W, int H, const HaRuntime &rt)
{
    Paint ink = Paint::solid(Color::Black);
    const int dev = std::clamp(rt.subpage_dev, 0, kTotalSlots - 1);

    toolbox_kbd::draw_vec_back(t, 16, kHeaderH / 2, Color::Black);
    const char *title = rt.slots[dev].label;
    char title_fit[48];
    fit_utf8_text(FONT_M36, title, W - 220, title_fit, sizeof(title_fit));
    draw_text_centered(W / 2, 12, FONT_M36, title_fit);
    {
        const bool unavail = rt.slots[dev].unavailable;
        const HaKind hkind = slot_kind(rt.slots[dev].entity);
        const char *pwr = unavail ? "離線" : (hkind == HaKind::Camera ? "重抓" : (rt.slots[dev].is_on ? "開啟" : "關閉"));
        t->stroke(Rect{(int16_t)(W - 104), 12, 88, 42}, ink, 2, 8);
        if (!unavail && hkind != HaKind::Camera && rt.slots[dev].is_on) {
            t->fill(Rect{(int16_t)(W - 104), 12, 88, 42}, ink, 8);
        }
        draw_text_centered(W - 60, 12 + (42 - line_height(FONT_M20)) / 2, FONT_M20, pwr,
                           (!unavail && hkind != HaKind::Camera && rt.slots[dev].is_on) ? Color::White : Color::Black);
    }
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, ink);

    const HaSlot &s = rt.slots[dev];
    const HaKind kind = slot_kind(s.entity);
    char b1[64];
    if (kind == HaKind::Light) {
        snprintf(b1, sizeof(b1), "亮度：%d%%", s.pct);
        draw_text(28, kHeaderH + 16, FONT_M28, b1);
        t->stroke(Rect{28, (int16_t)(kHeaderH + 56), (int16_t)(W - 56), 34}, ink, 2, 8);
        int fw = std::max(8, ((W - 56) * std::clamp(s.pct, 5, 100)) / 100);
        t->fill(Rect{28, (int16_t)(kHeaderH + 56), (int16_t)fw, 34}, ink);

        snprintf(b1, sizeof(b1), "色溫：%d K", s.kelvin);
        draw_text(28, kHeaderH + 106, FONT_M28, b1);
        t->stroke(Rect{28, (int16_t)(kHeaderH + 146), (int16_t)(W - 56), 34}, ink, 2, 8);
        int kmin = (s.min_kelvin >= 1500 && s.min_kelvin <= 6500) ? s.min_kelvin : 2700;
        int kmax = (s.max_kelvin > kmin && s.max_kelvin <= 9000) ? s.max_kelvin : std::max(kmin + 1, 6500);
        int kpct = (s.kelvin - kmin) * 100 / (kmax - kmin);
        int kw = std::max(8, ((W - 56) * std::clamp(kpct, 5, 100)) / 100);
        t->fill(Rect{28, (int16_t)(kHeaderH + 146), (int16_t)kw, 34}, ink);

        draw_text(28, kHeaderH + 196, FONT_M20, "顏色與情境預設（色溫 / RGB）");
        int pw = (W - 72) / 2;
        int ph = (H - (kHeaderH + 232) - 24) / 4 - 8;
        ph = std::clamp(ph, 44, 72);
        for (int p = 0; p < 8; ++p) {
            int px = 28 + (p % 2) * (pw + 16);
            int py = kHeaderH + 230 + (p / 2) * (ph + 10);
            bool act = (s.active_preset == p);
            t->stroke(Rect{(int16_t)px, (int16_t)py, (int16_t)pw, (int16_t)ph}, ink, 2, 8);
            if (act) t->fill(Rect{(int16_t)px, (int16_t)py, (int16_t)pw, (int16_t)ph}, ink);
            draw_text_centered(px + pw / 2, py + (ph - 26) / 2, FONT_M28, kLightPresets[p].label,
                               act ? Color::White : Color::Black);
        }
    } else if (kind == HaKind::Fan) {
        snprintf(b1, sizeof(b1), "風速：%d%%（%s）", s.pct, s.preset[0] ? s.preset : "normal");
        draw_text(28, kHeaderH + 20, FONT_M28, b1);
        t->stroke(Rect{28, (int16_t)(kHeaderH + 62), (int16_t)(W - 56), 36}, ink, 2, 8);
        int fw = std::max(8, ((W - 56) * std::clamp(s.pct, 10, 100)) / 100);
        t->fill(Rect{28, (int16_t)(kHeaderH + 62), (int16_t)fw, 36}, ink);

        /* 4-tier fan speed quick buttons */
        static const int kFanSpd[4] = {25, 50, 75, 100};
        static const char *const kFanSpdLbl[4] = {"25% 弱", "50% 中", "75% 強", "100% 極"};
        int sw = (W - 56 - 24) / 4;
        for (int i = 0; i < 4; ++i) {
            int sx = 28 + i * (sw + 8);
            bool act = s.is_on && (abs(s.pct - kFanSpd[i]) <= 8);
            t->stroke(Rect{(int16_t)sx, (int16_t)(kHeaderH + 116), (int16_t)sw, 52}, ink, 2, 8);
            if (act) t->fill(Rect{(int16_t)sx, (int16_t)(kHeaderH + 116), (int16_t)sw, 52}, ink);
            draw_text_centered(sx + sw / 2, kHeaderH + 130, FONT_M20, kFanSpdLbl[i],
                               act ? Color::White : Color::Black);
        }

        /* 2x2 mode grid: Dynamic preset_modes[0..1], Oscillate, Refresh */
        const char *pm0 = (s.preset_mode_count >= 1) ? s.preset_modes[0] : "auto";
        const char *pm1 = (s.preset_mode_count >= 2) ? s.preset_modes[1] : "manual";
        bool is_pm0 = (strcasecmp(s.preset, pm0) == 0);
        bool is_pm1 = (strcasecmp(s.preset, pm1) == 0);
        char lbl0[32], lbl1[32];
        snprintf(lbl0, sizeof(lbl0), "模式：%s", (strcmp(pm0, "auto") == 0) ? "自動" : pm0);
        snprintf(lbl1, sizeof(lbl1), "模式：%s", (strcmp(pm1, "manual") == 0) ? "手動" : (strcmp(pm1, "sleep") == 0 ? "睡眠" : pm1));
        const char *m_lbl[4] = {
            lbl0,
            lbl1,
            s.extra_flg ? "擺頭：開啟" : "擺頭：固定",
            "定時：未綁定",
        };
        bool m_act[4] = {is_pm0, is_pm1, s.extra_flg, false};
        int mw = (W - 72) / 2;
        for (int m = 0; m < 4; ++m) {
            int mx = 28 + (m % 2) * (mw + 16);
            int my = kHeaderH + 190 + (m / 2) * 86;
            t->stroke(Rect{(int16_t)mx, (int16_t)my, (int16_t)mw, 70}, ink, 2, 10);
            if (m_act[m]) t->fill(Rect{(int16_t)mx, (int16_t)my, (int16_t)mw, 70}, ink);
            draw_text_centered(mx + mw / 2, my + 20, FONT_M28, m_lbl[m],
                               m_act[m] ? Color::White : Color::Black);
        }
    } else if (kind == HaKind::Switch || kind == HaKind::InputBoolean) {
        snprintf(b1, sizeof(b1), "開關狀態：%s", s.unavailable ? "離線" : (s.is_on ? "開啟" : "關閉"));
        draw_text(28, kHeaderH + 28, FONT_M28, b1);
        draw_text(28, kHeaderH + 74, FONT_M20, s.entity);
        t->stroke(Rect{28, (int16_t)(kHeaderH + 140), (int16_t)(W - 56), 96}, ink, 3, 12);
        if (s.is_on) t->fill(Rect{28, (int16_t)(kHeaderH + 140), (int16_t)(W - 56), 96}, ink);
        draw_text_centered(W / 2, kHeaderH + 174, FONT_M36, s.is_on ? "點擊關閉開關" : "點擊開啟開關",
                           s.is_on ? Color::White : Color::Black);
    } else if (kind == HaKind::InputSelect) {
        snprintf(b1, sizeof(b1), "目前選項：%s", s.unavailable ? "離線" : (s.cur_option[0] ? s.cur_option : "--"));
        draw_text(28, kHeaderH + 20, FONT_M28, b1);
        draw_text(28, kHeaderH + 58, FONT_M20, s.entity);
        int ow = (W - 72) / 2;
        int oh = 64;
        for (int i = 0; i < s.opt_count && i < 6; ++i) {
            int ox = 28 + (i % 2) * (ow + 16);
            int oy = kHeaderH + 104 + (i / 2) * (oh + 12);
            bool act = (strcmp(s.cur_option, s.options[i]) == 0);
            t->stroke(Rect{(int16_t)ox, (int16_t)oy, (int16_t)ow, (int16_t)oh}, ink, 2, 10);
            if (act) t->fill(Rect{(int16_t)ox, (int16_t)oy, (int16_t)ow, (int16_t)oh}, ink);
            draw_text_centered(ox + ow / 2, oy + 18, FONT_M20, s.options[i], act ? Color::White : Color::Black);
        }
    } else if (kind == HaKind::Button || kind == HaKind::Script || kind == HaKind::Camera) {
        const char *st_lbl = s.unavailable ? "離線" : (kind == HaKind::Camera ? "預覽待連線" : "就緒");
        snprintf(b1, sizeof(b1), "狀態：%s", st_lbl);
        draw_text(28, kHeaderH + 28, FONT_M28, b1);
        draw_text(28, kHeaderH + 74, FONT_M20, s.entity);
        if (kind != HaKind::Camera) {
            t->stroke(Rect{28, (int16_t)(kHeaderH + 140), (int16_t)(W - 56), 96}, ink, 3, 12);
            draw_text_centered(W / 2, kHeaderH + 174, FONT_M36,
                               kind == HaKind::Button ? "點擊觸發按鈕" : "點擊執行腳本", Color::Black);
        } else {
            const int box_x = 24;
            const int box_y = kHeaderH + 112;
            const int box_w = W - 48;
            const int box_h = H - box_y - 68;
            t->stroke(Rect{(int16_t)box_x, (int16_t)box_y, (int16_t)box_w, (int16_t)box_h}, ink, 2, 8);
            if (rt.cam_gray && rt.cam_slot == dev && rt.cam_w > 0 && rt.cam_h > 0) {
                int scale = std::min((box_w - 16) / rt.cam_w, (box_h - 16) / rt.cam_h);
                if (scale < 1) scale = 1;
                if (scale > 2) scale = 2;
                int dw = rt.cam_w * scale;
                int dh = rt.cam_h * scale;
                int ox = box_x + (box_w - dw) / 2;
                int oy = box_y + (box_h - dh) / 2;
                for (int r = 0; r < rt.cam_h; ++r) {
                    const uint8_t *row = rt.cam_gray + r * rt.cam_w;
                    int c = 0;
                    while (c < rt.cam_w) {
                        uint8_t q = row[c];
                        int c0 = c++;
                        while (c < rt.cam_w && row[c] == q) c++;
                        if (q == 0) continue; /* White background */
                        Color col = (q == 1) ? Color::LightGray : (q == 2) ? Color::DarkGray : Color::Black;
                        t->fill(Rect{(int16_t)(ox + c0 * scale), (int16_t)(oy + r * scale),
                                     (int16_t)((c - c0) * scale), (int16_t)scale}, Paint::solid(col));
                    }
                }
            } else {
                const char *cm = (rt.cam_slot == dev && rt.cam_msg[0]) ? rt.cam_msg : "點擊畫面或右上「重抓」載入預覽";
                draw_text_centered(W / 2, box_y + box_h / 2 - 12, FONT_M20, cm, Color::Black);
            }
            if (rt.cam_slot == dev && rt.cam_msg[0]) {
                draw_text_centered(W / 2, H - 46, FONT_M20, rt.cam_msg, Color::DarkGray);
            } else {
                draw_text_centered(W / 2, H - 46, FONT_M20, "點擊預覽區重新抓取 snapshot", Color::DarkGray);
            }
        }
    } else {
        /* Speaker Layer 2: Now playing + Transport (Prev / Play-Pause / Stop / Next) + Volume + Mute */
        char np[72], np_fit[48];
        snprintf(np, sizeof(np), "%s  %s", s.unavailable ? "離線" : (s.is_on ? "播放中" : "待命"),
                 s.media_title[0] ? s.media_title : "音響待命中");
        fit_utf8_text(FONT_M28, np, W - 56, np_fit, sizeof(np_fit));
        draw_text_centered(W / 2, kHeaderH + 20, FONT_M28, np_fit);

        int tw = (W - 56 - 24) / 4;
        const char *t_lbl[4] = {"<< 上首", s.is_on ? "暫停" : "播放", "停止", "下首 >>"};
        for (int i = 0; i < 4; ++i) {
            int tx = 28 + i * (tw + 8);
            bool act = (i == 1 && s.is_on);
            t->stroke(Rect{(int16_t)tx, (int16_t)(kHeaderH + 72), (int16_t)tw, 68}, ink, 2, 10);
            if (act) t->fill(Rect{(int16_t)tx, (int16_t)(kHeaderH + 72), (int16_t)tw, 68}, ink);
            draw_text_centered(tx + tw / 2, kHeaderH + 92, FONT_M20, t_lbl[i],
                               act ? Color::White : Color::Black);
        }

        snprintf(b1, sizeof(b1), "音量：%d%%", s.pct);
        draw_text(28, kHeaderH + 162, FONT_M28, b1);
        t->stroke(Rect{28, (int16_t)(kHeaderH + 204), (int16_t)(W - 56), 36}, ink, 2, 8);
        int fw = std::max(8, ((W - 56) * std::clamp(s.pct, 0, 100)) / 100);
        t->fill(Rect{28, (int16_t)(kHeaderH + 204), (int16_t)fw, 36}, ink);

        int vw = (W - 56 - 20) / 3;
        const char *v_lbl[3] = {"音量 -10%", s.extra_flg ? "已靜音" : "靜音", "音量 +10%"};
        for (int i = 0; i < 3; ++i) {
            int vx = 28 + i * (vw + 10);
            bool act = (i == 1 && s.extra_flg);
            t->stroke(Rect{(int16_t)vx, (int16_t)(kHeaderH + 264), (int16_t)vw, 60}, ink, 2, 10);
            if (act) t->fill(Rect{(int16_t)vx, (int16_t)(kHeaderH + 264), (int16_t)vw, 60}, ink);
            draw_text_centered(vx + vw / 2, kHeaderH + 280, FONT_M20, v_lbl[i],
                               act ? Color::White : Color::Black);
        }
    }
}

void ha_screen(Screen &screen)
{
    (void)screen;
    auto *t = target();
    if (!t) return;
    const int W = g_w, H = g_h;
    Paint ink = Paint::solid(Color::Black);

    /* Allocate scratch snapshot off-stack (avoids ~6.2 KB HaRuntime stack copy) and never copy ha_token/cmd_q/frame_paths */
    auto *snap_ptr = static_cast<HaRuntime *>(muse_eink_util::psram_calloc(1, sizeof(HaRuntime)));
    if (!snap_ptr) snap_ptr = static_cast<HaRuntime *>(calloc(1, sizeof(HaRuntime)));
    if (!snap_ptr) return;
    struct SnapGuard {
        HaRuntime *rt;
        uint8_t *cam_copy;
        ~SnapGuard() {
            if (cam_copy) free(cam_copy);
            if (rt) free(rt);
        }
    } guard{snap_ptr, nullptr};
    HaRuntime &snap = *snap_ptr;
    snap.subpage_dev = -1;
    snap.cam_slot = -1;

    bool got_snap = false;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_rt) {
            memcpy(snap.slots, s_rt->slots, sizeof(snap.slots));
            memcpy(snap.status_msg, s_rt->status_msg, sizeof(snap.status_msg));
            snap.page = s_rt->page;
            snap.subpage_dev = s_rt->subpage_dev;
            snap.cam_slot = s_rt->cam_slot;
            memcpy(snap.cam_msg, s_rt->cam_msg, sizeof(snap.cam_msg));
            /* Copy cam_gray bytes while holding s_mtx to prevent UAF if background task frees s_rt->cam_gray */
            if (s_rt->subpage_dev >= 0 && s_rt->subpage_dev < kDevSlots &&
                s_rt->cam_gray && s_rt->cam_slot == s_rt->subpage_dev &&
                s_rt->cam_w > 0 && s_rt->cam_h > 0 &&
                s_rt->cam_w <= 512 && s_rt->cam_h <= 512) {
                const size_t cam_bytes = (size_t)s_rt->cam_w * (size_t)s_rt->cam_h;
                auto *cc = static_cast<uint8_t *>(muse_eink_util::psram_malloc(cam_bytes));
                if (cc) {
                    memcpy(cc, s_rt->cam_gray, cam_bytes);
                    guard.cam_copy = cc;
                    snap.cam_gray = cc;
                    snap.cam_w = s_rt->cam_w;
                    snap.cam_h = s_rt->cam_h;
                }
            }
            got_snap = true;
        }
        xSemaphoreGive(s_mtx);
    }
    if (!got_snap) return;  /* preserve last valid e-ink frame instead of flashing blank tiles */
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    if (snap.subpage_dev >= 0) {
        draw_subpage(t, W, H, snap);
        return;
    }

    /* Main 2x2 Quadrant Layout: clean top bar (Back + Title + Refresh only) */
    toolbox_kbd::draw_vec_back(t, 16, kHeaderH / 2, Color::Black);
    draw_text_centered(W / 2, 12, FONT_M36, "家電");
    if (s_fetching.load()) {
        draw_text(W - 56, 20, FONT_M20, "...");
    } else {
        draw_vec_refresh(t, W - 36, kHeaderH / 2, 11);
    }
    if (snap.status_msg[0] && strcmp(snap.status_msg, "區網連線正常") != 0) {
        draw_wifi_badge(W - 78, kHeaderH / 2, 16, WifiBadgeState::Disconnected, Color::Black);
    }
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, ink);

    const bool land = (W >= 600);
    const int grid_top = kHeaderH + 4;
    const int grid_bot = H - 56;
    const int mid_y = grid_top + (grid_bot - grid_top) / 2;

    t->fill(Rect{(int16_t)(W / 2), (int16_t)grid_top, 1, (int16_t)(grid_bot - grid_top)}, ink);
    t->fill(Rect{16, (int16_t)mid_y, (int16_t)(W - 32), 1}, ink);

    const int base = snap.page * kPerPage;
    for (int k = 0; k < kPerPage; ++k) {
        const int idx = base + k;
        if (idx >= kTotalSlots) continue;
        const int col = k % 2;
        const int row = k / 2;
        const int bx = col * (W / 2);
        const int by = grid_top + row * ((grid_bot - grid_top) / 2);
        const int bw = W / 2;
        const int bh = (grid_bot - grid_top) / 2;

        const HaSlot &s = snap.slots[idx];
        const int main_w = land ? (bw * 3) / 4 : bw;
        const int main_h = land ? bh : (bh * 3) / 4;
        const HaKind ckind = slot_kind(s.entity);
        auto draw_unified_icon = [&](int icx, int icy, int ir) {
            const bool online = (s.valid && !s.unavailable);
            if (ckind == HaKind::Light) draw_bulb_icon(t, icx, icy, ir, s.is_on, s.pct);
            else if (ckind == HaKind::Fan) draw_fan_icon(t, icx, icy, ir, s.is_on, s.pct, s.extra_flg != 0);
            else if (ckind == HaKind::Switch || ckind == HaKind::InputBoolean) draw_switch_icon(t, icx, icy, s.is_on);
            else if (ckind == HaKind::Camera) draw_frame_icon(t, icx, icy, ir > 4 ? ir - 4 : ir);
            else if (ckind == HaKind::Button || ckind == HaKind::Script) draw_button_icon(t, icx, icy, ir);
            else if (ckind == HaKind::InputSelect) draw_mode_select_icon(t, icx, icy, ir, online ? s.cur_option : "");
            else draw_speaker_icon(t, icx, icy, ir, s.is_on, s.pct, online);
        };
        char short_lbl[24];
        ha_short_label_2chars(s.label, short_lbl, sizeof(short_lbl));
        if (land) {
            draw_unified_icon(bx + 52, by + bh / 2 - 4, 30);
            const uint16_t lpx = 46;
            draw_text_centered_sized(bx + 88 + (main_w - 96) / 2, by + (bh - line_height_sized(lpx)) / 2,
                                     lpx, short_lbl, Color::Black);
        } else {
            draw_unified_icon(bx + bw / 2, by + 60, 34);
            const uint16_t lpx = 56;
            draw_text_centered_sized(bx + bw / 2, by + 168 - line_height_sized(lpx) / 2,
                                     lpx, short_lbl, Color::Black);
        }

        if (land) {
            t->fill(Rect{(int16_t)(bx + main_w), (int16_t)(by + 16), 1, (int16_t)(bh - 32)}, ink);
            draw_slider_icon(t, bx + main_w + (bw - main_w) / 2, by + bh / 2);
        } else {
            t->fill(Rect{(int16_t)(bx + 14), (int16_t)(by + main_h), (int16_t)(bw - 28), 1}, ink);
            draw_slider_icon(t, bx + bw / 2, by + main_h + (bh - main_h) / 2);
        }
    }

    /* Bottom Pagination Switcher: clean underline tab matching Stocks UI (no heavy black block flash) */
    t->fill(Rect{0, (int16_t)grid_bot, (int16_t)W, 1}, ink);
    const int half_w = W / 2;
    const int tab_pad = 36;
    if (snap.page == 0) {
        draw_text_centered(half_w / 2, grid_bot + 12, FONT_M28, "第 1 頁", Color::Black);
        t->fill(Rect{(int16_t)tab_pad, (int16_t)(H - 6), (int16_t)(half_w - tab_pad * 2), 4}, ink);
        draw_text_centered(half_w + half_w / 2 - 8, grid_bot + 12, FONT_M28, "第 2 頁", Color::DarkGray);
        draw_ha_chevron_right(t, half_w + half_w / 2 + 54, grid_bot + 26, Color::DarkGray);
    } else {
        draw_ha_chevron_left(t, half_w / 2 - 54, grid_bot + 26, Color::DarkGray);
        draw_text_centered(half_w / 2 + 8, grid_bot + 12, FONT_M28, "第 1 頁", Color::DarkGray);
        draw_text_centered(half_w + half_w / 2, grid_bot + 12, FONT_M28, "第 2 頁", Color::Black);
        t->fill(Rect{(int16_t)(half_w + tab_pad), (int16_t)(H - 6), (int16_t)(W - half_w - tab_pad * 2), 4}, ink);
    }
}

static void queue_service_obj(const char *domain, const char *service, cJSON *obj)
{
    if (!obj) return;
    char *s = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!s) return;
    if (strlen(s) < sizeof(HaCmd::payload)) {
        queue_service(domain, service, s);
    }
    cJSON_free(s);
}

static void queue_entity_service(const char *domain, const char *service, const char *entity)
{
    if (!entity || !entity[0]) return;
    cJSON *obj = cJSON_CreateObject();
    if (!obj) return;
    cJSON_AddStringToObject(obj, "entity_id", entity);
    queue_service_obj(domain, service, obj);
}

bool ha_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    (void)now_us;
    if (!down || is_move) return true;
    const int W = g_w, H = g_h;
    const bool land = (W >= 600);

    int sub = -1;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_rt) sub = s_rt->subpage_dev;
        xSemaphoreGive(s_mtx);
    }

    if (sub >= 0) {
        if (toolbox_kbd::hit_header_back(x, y, kHeaderH)) {
            if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (s_rt) s_rt->subpage_dev = -1;
                xSemaphoreGive(s_mtx);
            }
            request_draw();
            return true;
        }
        char ent[64] = {};
        if (y <= kHeaderH && x >= W - 110) {
            if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (s_rt) {
                    snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    const HaKind hk = slot_kind(ent);
                    if (hk != HaKind::Camera && hk != HaKind::Button && hk != HaKind::Script && hk != HaKind::InputSelect) {
                        s_rt->slots[sub].is_on = !s_rt->slots[sub].is_on;
                    }
                }
                xSemaphoreGive(s_mtx);
            }
            if (ent[0]) {
                const HaKind skind = slot_kind(ent);
                if (skind == HaKind::Camera) {
                    s_cam_req_slot.store(sub);
                } else if (skind != HaKind::InputSelect) {
                    const char *ssvc = (skind == HaKind::MediaPlayer) ? "media_play_pause"
                                     : (skind == HaKind::Button) ? "press"
                                     : (skind == HaKind::Script) ? "turn_on" : "toggle";
                    queue_entity_service(slot_domain(skind, ent), ssvc, ent);
                }
            }
            request_draw();
            return true;
        }

        HaKind sub_kind = HaKind::Light;
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_rt) sub_kind = slot_kind(s_rt->slots[sub].entity);
            xSemaphoreGive(s_mtx);
        }
        if (sub_kind == HaKind::Light) {
            if (y >= kHeaderH + 48 && y <= kHeaderH + 98 && x >= 24 && x <= W - 24) {
                int pct = std::clamp((x - 28) * 100 / std::max(1, W - 56), 5, 100);
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) {
                        s_rt->slots[sub].pct = pct;
                        s_rt->slots[sub].is_on = true;
                        s_rt->slots[sub].active_preset = -1;
                        snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    }
                    xSemaphoreGive(s_mtx);
                }
                if (ent[0]) {
                    cJSON *obj = cJSON_CreateObject();
                    if (obj) {
                        cJSON_AddStringToObject(obj, "entity_id", ent);
                        cJSON_AddNumberToObject(obj, "brightness_pct", pct);
                        queue_service_obj("light", "turn_on", obj);
                    }
                }
                request_draw();
                return true;
            }
            if (y >= kHeaderH + 138 && y <= kHeaderH + 188 && x >= 24 && x <= W - 24) {
                int kpct = std::clamp((x - 28) * 100 / std::max(1, W - 56), 0, 100);
                int kelvin = 2700 + (6500 - 2700) * kpct / 100;
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) {
                        int kmin = (s_rt->slots[sub].min_kelvin >= 1500 && s_rt->slots[sub].min_kelvin <= 6500) ? s_rt->slots[sub].min_kelvin : 2700;
                        int kmax = (s_rt->slots[sub].max_kelvin > kmin && s_rt->slots[sub].max_kelvin <= 9000) ? s_rt->slots[sub].max_kelvin : std::max(kmin + 1, 6500);
                        kelvin = kmin + (kmax - kmin) * kpct / 100;
                        s_rt->slots[sub].kelvin = kelvin;
                        s_rt->slots[sub].is_on = true;
                        s_rt->slots[sub].active_preset = -1;
                        snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    }
                    xSemaphoreGive(s_mtx);
                }
                if (ent[0]) {
                    cJSON *obj = cJSON_CreateObject();
                    if (obj) {
                        cJSON_AddStringToObject(obj, "entity_id", ent);
                        cJSON_AddNumberToObject(obj, "color_temp_kelvin", kelvin);
                        queue_service_obj("light", "turn_on", obj);
                    }
                }
                request_draw();
                return true;
            }
            int ph = (H - (kHeaderH + 232) - 24) / 4 - 8;
            ph = std::clamp(ph, 44, 72);
            if (y >= kHeaderH + 228 && y <= kHeaderH + 230 + 4 * (ph + 10)) {
                int col = (x >= W / 2) ? 1 : 0;
                int row = std::clamp((y - (kHeaderH + 230)) / (ph + 10), 0, 3);
                int p = row * 2 + col;
                const auto &pr = kLightPresets[p];
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) {
                        s_rt->slots[sub].pct = pr.pct;
                        s_rt->slots[sub].kelvin = pr.kelvin;
                        s_rt->slots[sub].is_on = true;
                        s_rt->slots[sub].active_preset = (int8_t)p;
                        snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    }
                    xSemaphoreGive(s_mtx);
                }
                if (ent[0]) {
                    cJSON *obj = cJSON_CreateObject();
                    if (obj) {
                        cJSON_AddStringToObject(obj, "entity_id", ent);
                        cJSON_AddNumberToObject(obj, "brightness_pct", pr.pct);
                        if (pr.is_rgb) {
                            int rgb[3] = {(int)pr.r, (int)pr.g, (int)pr.b};
                            cJSON_AddItemToObject(obj, "rgb_color", cJSON_CreateIntArray(rgb, 3));
                        } else {
                            cJSON_AddNumberToObject(obj, "color_temp_kelvin", pr.kelvin);
                        }
                        queue_service_obj("light", "turn_on", obj);
                    }
                }
                request_draw();
                return true;
            }
            return true;
        }

        if (sub_kind == HaKind::Fan) {
            if (y >= kHeaderH + 54 && y <= kHeaderH + 104 && x >= 24 && x <= W - 24) {
                int pct = std::clamp((x - 28) * 100 / std::max(1, W - 56), 10, 100);
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) {
                        s_rt->slots[sub].pct = pct;
                        s_rt->slots[sub].is_on = true;
                        snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    }
                    xSemaphoreGive(s_mtx);
                }
                if (ent[0]) {
                    cJSON *obj = cJSON_CreateObject();
                    if (obj) {
                        cJSON_AddStringToObject(obj, "entity_id", ent);
                        cJSON_AddNumberToObject(obj, "percentage", pct);
                        queue_service_obj("fan", "set_percentage", obj);
                    }
                }
                request_draw();
                return true;
            }
            if (y >= kHeaderH + 112 && y <= kHeaderH + 174) {
                static const int kFanSpd[4] = {25, 50, 75, 100};
                int sw = std::max(1, (W - 56 - 24) / 4);
                int i = std::clamp((x - 28) / (sw + 8), 0, 3);
                int pct = kFanSpd[i];
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) {
                        s_rt->slots[sub].pct = pct;
                        s_rt->slots[sub].is_on = true;
                        snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    }
                    xSemaphoreGive(s_mtx);
                }
                if (ent[0]) {
                    cJSON *obj = cJSON_CreateObject();
                    if (obj) {
                        cJSON_AddStringToObject(obj, "entity_id", ent);
                        cJSON_AddNumberToObject(obj, "percentage", pct);
                        queue_service_obj("fan", "set_percentage", obj);
                    }
                }
                request_draw();
                return true;
            }
            if (y >= kHeaderH + 188 && y <= kHeaderH + 356) {
                int col = (x >= W / 2) ? 1 : 0;
                int row = (y >= kHeaderH + 270) ? 1 : 0;
                int m = row * 2 + col;
                bool osc = false;
                char chosen_pm[24] = {};
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) {
                        HaSlot &fs = s_rt->slots[sub];
                        snprintf(ent, sizeof(ent), "%s", fs.entity);
                        if (m == 0) {
                            snprintf(chosen_pm, sizeof(chosen_pm), "%s", (fs.preset_mode_count >= 1) ? fs.preset_modes[0] : "auto");
                            snprintf(fs.preset, sizeof(fs.preset), "%s", chosen_pm);
                        } else if (m == 1) {
                            snprintf(chosen_pm, sizeof(chosen_pm), "%s", (fs.preset_mode_count >= 2) ? fs.preset_modes[1] : "manual");
                            snprintf(fs.preset, sizeof(fs.preset), "%s", chosen_pm);
                        } else if (m == 2) {
                            fs.extra_flg = !fs.extra_flg;
                            osc = fs.extra_flg;
                        }
                    }
                    xSemaphoreGive(s_mtx);
                }
                if (ent[0]) {
                    if ((m == 0 || m == 1) && chosen_pm[0]) {
                        cJSON *obj = cJSON_CreateObject();
                        if (obj) {
                            cJSON_AddStringToObject(obj, "entity_id", ent);
                            cJSON_AddStringToObject(obj, "preset_mode", chosen_pm);
                            queue_service_obj("fan", "set_preset_mode", obj);
                        }
                    } else if (m == 2) {
                        cJSON *obj = cJSON_CreateObject();
                        if (obj) {
                            cJSON_AddStringToObject(obj, "entity_id", ent);
                            cJSON_AddBoolToObject(obj, "oscillating", osc);
                            queue_service_obj("fan", "oscillate", obj);
                        }
                    }
                }
                request_draw();
                return true;
            }
            return true;
        }

        if (sub_kind == HaKind::Switch || sub_kind == HaKind::InputBoolean) {
            if (y >= kHeaderH + 132 && y <= kHeaderH + 244 && x >= 24 && x <= W - 24) {
                char sw_ent[64] = {};
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) {
                        s_rt->slots[sub].is_on = !s_rt->slots[sub].is_on;
                        snprintf(sw_ent, sizeof(sw_ent), "%s", s_rt->slots[sub].entity);
                    }
                    xSemaphoreGive(s_mtx);
                }
                if (sw_ent[0]) {
                    queue_entity_service(slot_domain(sub_kind, sw_ent), "toggle", sw_ent);
                }
                request_draw();
            }
            return true;
        }
        /* MediaPlayer controls */
        if (sub_kind == HaKind::InputSelect) {
            int ow = (W - 72) / 2;
            int oh = 64;
            char chosen[24] = {};
            if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (s_rt) {
                    HaSlot &is = s_rt->slots[sub];
                    snprintf(ent, sizeof(ent), "%s", is.entity);
                    for (int i = 0; i < is.opt_count && i < 6; ++i) {
                        int ox = 28 + (i % 2) * (ow + 16);
                        int oy = kHeaderH + 104 + (i / 2) * (oh + 12);
                        if (x >= ox && x <= ox + ow && y >= oy && y <= oy + oh) {
                            snprintf(chosen, sizeof(chosen), "%s", is.options[i]);
                            snprintf(is.cur_option, sizeof(is.cur_option), "%s", chosen);
                            break;
                        }
                    }
                }
                xSemaphoreGive(s_mtx);
            }
            if (ent[0] && chosen[0]) {
                cJSON *obj = cJSON_CreateObject();
                if (obj) {
                    cJSON_AddStringToObject(obj, "entity_id", ent);
                    cJSON_AddStringToObject(obj, "option", chosen);
                    queue_service_obj("input_select", "select_option", obj);
                }
                request_draw();
            }
            return true;
        }
        if (sub_kind == HaKind::Button || sub_kind == HaKind::Script || sub_kind == HaKind::Camera) {
            if (sub_kind == HaKind::Camera) {
                if (y >= kHeaderH + 104 && y <= H - 20) {
                    s_cam_req_slot.store(sub);
                    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                        if (s_rt) {
                            s_rt->cam_slot = sub;
                            snprintf(s_rt->cam_msg, sizeof(s_rt->cam_msg), "Camera 抓圖中...");
                        }
                        xSemaphoreGive(s_mtx);
                    }
                    request_draw();
                }
                return true;
            }
            if (y >= kHeaderH + 132 && y <= kHeaderH + 244 && x >= 24 && x <= W - 24) {
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (s_rt) snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    xSemaphoreGive(s_mtx);
                }
                if (ent[0]) {
                    queue_entity_service(slot_domain(sub_kind, ent), sub_kind == HaKind::Button ? "press" : "turn_on", ent);
                }
                request_draw();
            }
            return true;
        }
        if (y >= kHeaderH + 68 && y <= kHeaderH + 144) {
            int tw = std::max(1, (W - 56 - 24) / 4);
            int i = std::clamp((x - 28) / (tw + 8), 0, 3);
            if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (s_rt) {
                    snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    if (i == 1) s_rt->slots[sub].is_on = !s_rt->slots[sub].is_on;
                }
                xSemaphoreGive(s_mtx);
            }
            if (ent[0]) {
                const char *tsvc = (i == 0) ? "media_previous_track"
                                 : (i == 1) ? "media_play_pause"
                                 : (i == 2) ? "media_stop" : "media_next_track";
                queue_entity_service("media_player", tsvc, ent);
            }
            request_draw();
            return true;
        }
        if (y >= kHeaderH + 196 && y <= kHeaderH + 246 && x >= 24 && x <= W - 24) {
            int pct = std::clamp((x - 28) * 100 / std::max(1, W - 56), 0, 100);
            if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (s_rt) {
                    s_rt->slots[sub].pct = pct;
                    snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                }
                xSemaphoreGive(s_mtx);
            }
            if (ent[0]) {
                cJSON *obj = cJSON_CreateObject();
                if (obj) {
                    cJSON_AddStringToObject(obj, "entity_id", ent);
                    cJSON_AddNumberToObject(obj, "volume_level", pct / 100.0);
                    queue_service_obj("media_player", "volume_set", obj);
                }
            }
            request_draw();
            return true;
        }
        if (y >= kHeaderH + 260 && y <= kHeaderH + 328) {
            int vw = std::max(1, (W - 56 - 20) / 3);
            int i = std::clamp((x - 28) / (vw + 10), 0, 2);
            int pct = 0;
            bool muted = false;
            if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (s_rt) {
                    snprintf(ent, sizeof(ent), "%s", s_rt->slots[sub].entity);
                    if (i == 0) s_rt->slots[sub].pct = std::max(0, s_rt->slots[sub].pct - 10);
                    else if (i == 2) s_rt->slots[sub].pct = std::min(100, s_rt->slots[sub].pct + 10);
                    else s_rt->slots[sub].extra_flg = !s_rt->slots[sub].extra_flg;
                    pct = s_rt->slots[sub].pct;
                    muted = s_rt->slots[sub].extra_flg;
                }
                xSemaphoreGive(s_mtx);
            }
            if (ent[0]) {
                cJSON *obj = cJSON_CreateObject();
                if (obj) {
                    cJSON_AddStringToObject(obj, "entity_id", ent);
                    if (i == 1) {
                        cJSON_AddBoolToObject(obj, "is_volume_muted", muted);
                        queue_service_obj("media_player", "volume_mute", obj);
                    } else {
                        cJSON_AddNumberToObject(obj, "volume_level", pct / 100.0);
                        queue_service_obj("media_player", "volume_set", obj);
                    }
                }
            }
            request_draw();
            return true;
        }
        return true;
    }

    /* Main 2x2 Grid Touch */
    if (toolbox_kbd::hit_header_back(x, y, kHeaderH)) {
        ha_close();
        return true;
    }
    if (y <= kHeaderH && x >= W - 110) {
        s_poll_req.store(true);
        request_draw();
        return true;
    }

    const int grid_top = kHeaderH + 4;
    const int grid_bot = H - 56;
    if (y >= grid_bot) {
        int target_page = (x < W / 2) ? 0 : 1;
        bool changed = false;
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_rt && s_rt->page != target_page) {
                s_rt->page = target_page;
                changed = true;
            }
            xSemaphoreGive(s_mtx);
        }
        (void)changed;
        request_draw();
        return true;
    }
    if (y < grid_top) return true;

    const int col = (x >= W / 2) ? 1 : 0;
    const int row = (y >= grid_top + (grid_bot - grid_top) / 2) ? 1 : 0;
    const int k = row * 2 + col;

    int page = 0;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_rt) page = s_rt->page;
        xSemaphoreGive(s_mtx);
    }
    const int idx = page * kPerPage + k;
    if (idx >= kTotalSlots) return true;

    const int bx = col * (W / 2);
    const int by = grid_top + row * ((grid_bot - grid_top) / 2);
    const int bw = W / 2;
    const int bh = (grid_bot - grid_top) / 2;
    const bool hit_adv = land ? (x >= bx + (bw * 3) / 4) : (y >= by + (bh * 3) / 4);

    if (hit_adv) {
        bool is_cam = false;
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_rt) {
                s_rt->subpage_dev = idx;
                if (slot_kind(s_rt->slots[idx].entity) == HaKind::Camera) {
                    is_cam = true;
                    if (s_rt->cam_slot != idx) clear_cam_buf_locked(s_rt);
                    s_rt->cam_slot = idx;
                    if (!s_rt->cam_gray) snprintf(s_rt->cam_msg, sizeof(s_rt->cam_msg), "Camera 抓圖中...");
                }
            }
            xSemaphoreGive(s_mtx);
        }
        if (is_cam) s_cam_req_slot.store(idx);
        request_draw();
        return true;
    }

    char ent[64] = {};
    bool configured = false;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_rt) {
            configured = (s_rt->ha_url[0] != '\0' && s_rt->ha_token[0] != '\0');
            if (configured) {
                snprintf(ent, sizeof(ent), "%s", s_rt->slots[idx].entity);
                const HaKind k_tap = slot_kind(ent);
                if (k_tap != HaKind::Camera && k_tap != HaKind::Button &&
                    k_tap != HaKind::Script && k_tap != HaKind::InputSelect) {
                    s_rt->slots[idx].is_on = !s_rt->slots[idx].is_on;
                }
            } else {
                snprintf(s_rt->status_msg, sizeof(s_rt->status_msg), "請先設定 ha_url= 與 ha_token=");
            }
        }
        xSemaphoreGive(s_mtx);
    }
    if (!configured || !ent[0]) {
        request_draw();
        return true;
    }
    const HaKind mkind = slot_kind(ent);
    if (mkind == HaKind::Camera) {
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_rt) {
                s_rt->subpage_dev = idx;
                if (s_rt->cam_slot != idx) clear_cam_buf_locked(s_rt);
                s_rt->cam_slot = idx;
                snprintf(s_rt->cam_msg, sizeof(s_rt->cam_msg), "Camera 抓圖中...");
            }
            xSemaphoreGive(s_mtx);
        }
        s_cam_req_slot.store(idx);
    } else if (mkind == HaKind::InputSelect) {
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_rt) s_rt->subpage_dev = idx;
            xSemaphoreGive(s_mtx);
        }
    } else {
        const char *msvc = (mkind == HaKind::MediaPlayer) ? "media_play_pause"
                         : (mkind == HaKind::Button) ? "press"
                         : (mkind == HaKind::Script) ? "turn_on" : "toggle";
        queue_entity_service(slot_domain(mkind, ent), msvc, ent);
    }
    request_draw();
    return true;
}

bool ha_tick(void)
{
    if (!s_open.load()) return false;
    if (!s_fetching.load()) {
        int64_t lp = s_last_poll_us.load(std::memory_order_acquire);
        if (lp > 0 && esp_timer_get_time() - lp >= s_poll_backoff_us.load(std::memory_order_relaxed)) {
            s_poll_req.store(true);
        }
    }
    if (s_dirty.exchange(false)) return true;
    return false;
}

static bool ha_entity_id_safe(const char *e)
{
    if (!e || e[0] == '\0') return false;
    size_t dot_count = 0;
    size_t dot_pos = 0;
    size_t len = 0;
    for (; e[len] != '\0'; ++len) {
        const unsigned char c = static_cast<unsigned char>(e[len]);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
        if (c == '.') {
            if (++dot_count > 1) return false;
            dot_pos = len;
        }
    }
    return dot_count == 1 && dot_pos > 0 && (dot_pos + 1) < len;
}

static size_t ha_utf8_trim_tail(const char *buf, size_t len, size_t floor_len)
{
    if (len <= floor_len) return len;
    const unsigned char last = static_cast<unsigned char>(buf[len - 1]);
    if (last < 0x80) return len;
    size_t back = len - 1;
    while (back > floor_len && (static_cast<unsigned char>(buf[back]) & 0xC0) == 0x80) --back;
    const unsigned char lead = static_cast<unsigned char>(buf[back]);
    const size_t expected = ((lead & 0xE0) == 0xC0) ? 2 :
                            ((lead & 0xF0) == 0xE0) ? 3 :
                            ((lead & 0xF8) == 0xF0) ? 4 : 1;
    if (expected > 1 && len - back < expected) return back;
    return len;
}

static size_t ha_csv_escape_field(const char *src, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0) return 0;
    dst[0] = '\0';
    if (!src) return 0;

    bool needs_quote = false;
    char clean[64] = {};
    size_t clen = 0;
    for (size_t i = 0; src[i] != '\0' && clen + 1 < sizeof(clean); ++i) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        if (c == '\r' || c == '\n' || c == '\t') {
            clean[clen++] = ' ';
        } else if (c < 0x20 || c == 0x7F) {
            continue;
        } else {
            if (c == ',' || c == '"') needs_quote = true;
            clean[clen++] = static_cast<char>(c);
        }
    }
    clen = ha_utf8_trim_tail(clean, clen, 0);
    clean[clen] = '\0';

    size_t out = 0;
    if (!needs_quote) {
        for (size_t i = 0; i < clen && out + 1 < dst_cap; ++i) {
            dst[out++] = clean[i];
        }
        out = ha_utf8_trim_tail(dst, out, 0);
        dst[out] = '\0';
        return out;
    }

    if (dst_cap < 3) return 0;
    dst[out++] = '"';
    for (size_t i = 0; i < clen; ++i) {
        const char ch = clean[i];
        const size_t need = (ch == '"') ? 2 : 1;
        if (out + need + 1 >= dst_cap) break;
        if (ch == '"') dst[out++] = '"';
        dst[out++] = ch;
    }
    out = ha_utf8_trim_tail(dst, out, 1);
    dst[out++] = '"';
    dst[out] = '\0';
    return out;
}

}  // namespace muse_eink

extern "C" cJSON *muse_eink_ha_list_json_opts(bool compact)
{
    using namespace muse_eink;
    auto *tmp = static_cast<HaRuntime *>(muse_eink_util::psram_calloc(1, sizeof(HaRuntime)));
    if (!tmp) tmp = static_cast<HaRuntime *>(calloc(1, sizeof(HaRuntime)));
    if (!tmp) return nullptr;
    load_nvs_config(tmp, false);

    cJSON *out = cJSON_CreateObject();
    if (!out) { ha_secure_zero(tmp->ha_token, sizeof(tmp->ha_token)); free(tmp); return nullptr; }
    const bool cfg = (tmp->ha_url[0] != '\0' && tmp->ha_token[0] != '\0');
    cJSON_AddNumberToObject(out, "cfg", cfg ? 1 : 0);

    char *hbuf = nullptr;
    if (cfg) {
        hbuf = static_cast<char *>(muse_eink_util::psram_malloc(kHttpBufCap));
    }

    static constexpr int64_t kHaListBudgetUs = 6500000LL; // stay under 10s Link Session RPC deadline
    const int64_t t_start_us = esp_timer_get_time();
    bool ha_reachable = true;
    bool ha_budget_exhausted = false;
    bool csv_truncated = false;
    /* Ultra-compact CSV-like table to minimize LLM token overhead:
     * i=slot,k=kind,n=label,o=on(0/1),p=pct,K=kelvin(lights only) */
    cJSON *cols = nullptr;
    cJSON *rows = nullptr;
    if (compact) {
        static const char *const kCols[] = {"i", "k", "n", "o", "p", "K"};
        cols = cJSON_CreateArray();
        if (cols) {
            for (const char *col : kCols) {
                cJSON *cs = cJSON_CreateString(col);
                if (cs && !cJSON_AddItemToArray(cols, cs)) cJSON_Delete(cs);
            }
        }
        rows = cJSON_CreateArray();
    }
    char csv[768];
    csv[0] = '\0';
    size_t pos = 0;
    int hdr = snprintf(csv, sizeof(csv), "i,k,n,o,p,K");
    if (hdr > 0 && static_cast<size_t>(hdr) < sizeof(csv)) pos = static_cast<size_t>(hdr);
    for (int i = 0; i < kDevSlots; ++i) {
        HaSlot slot = tmp->slots[i];
        if (cfg && hbuf && ha_reachable && !ha_budget_exhausted && ha_entity_id_safe(slot.entity)) {
            if ((esp_timer_get_time() - t_start_us) >= kHaListBudgetUs) {
                ha_budget_exhausted = true;
            } else {
                char path[128];
                snprintf(path, sizeof(path), "/api/states/%s", slot.entity);
                int st = 0;
                if (ha_http_request(tmp->ha_url, tmp->ha_token, path, nullptr, hbuf, kHttpBufCap, &st)) {
                    parse_entity_state(i, hbuf, strlen(hbuf), slot);
                } else if (st == 0) {
                    ha_reachable = false;
                }
            }
        }
        if (compact) {
            if (rows) {
                cJSON *jr = cJSON_CreateArray();
                if (jr) {
                    auto push_item = [jr](cJSON *it) {
                        if (it && !cJSON_AddItemToArray(jr, it)) cJSON_Delete(it);
                    };
                    push_item(cJSON_CreateNumber(i));
                    push_item(cJSON_CreateString(slot_domain(slot_kind(slot.entity), slot.entity)));
                    push_item(cJSON_CreateString(slot.label));
                    push_item(cJSON_CreateNumber(slot.is_on ? 1 : 0));
                    push_item(cJSON_CreateNumber(slot.pct));
                    if (slot_kind(slot.entity) == HaKind::Light)
                        push_item(cJSON_CreateNumber(slot.kelvin));
                    else
                        push_item(cJSON_CreateNull());
                    if (!cJSON_AddItemToArray(rows, jr)) cJSON_Delete(jr);
                }
            }
        } else {
            char esc_label[64];
            ha_csv_escape_field(slot.label, esc_label, sizeof(esc_label));
            char row[160];
            int n = 0;
            if (slot_kind(slot.entity) == HaKind::Light) {
                n = snprintf(row, sizeof(row), "\n%d,%s,%s,%d,%d,%d",
                             i, slot_domain(slot_kind(slot.entity), slot.entity), esc_label,
                             slot.is_on ? 1 : 0, slot.pct, slot.kelvin);
            } else {
                n = snprintf(row, sizeof(row), "\n%d,%s,%s,%d,%d,",
                             i, slot_domain(slot_kind(slot.entity), slot.entity), esc_label,
                             slot.is_on ? 1 : 0, slot.pct);
            }
            if (n > 0 && static_cast<size_t>(n) < sizeof(row) && pos + static_cast<size_t>(n) < sizeof(csv)) {
                memcpy(csv + pos, row, static_cast<size_t>(n) + 1);
                pos += static_cast<size_t>(n);
            } else if (n > 0) {
                csv_truncated = true;
            }
        }
    }
    cJSON_AddNumberToObject(out, "ok", (cfg && ha_reachable) ? 1 : 0);
    if (csv_truncated || ha_budget_exhausted) cJSON_AddNumberToObject(out, "tr", 1);
    if (compact) {
        if (cols && !cJSON_AddItemToObject(out, "c", cols)) cJSON_Delete(cols);
        if (rows && !cJSON_AddItemToObject(out, "r", rows)) cJSON_Delete(rows);
    } else {
        csv[pos] = '\0';
        cJSON_AddStringToObject(out, "csv", csv);
    }
    if (hbuf) free(hbuf);
    ha_secure_zero(tmp->ha_token, sizeof(tmp->ha_token));
    free(tmp);
    return out;
}

extern "C" cJSON *muse_eink_ha_list_json(void)
{
    return muse_eink_ha_list_json_opts(false);
}

extern "C" cJSON *muse_eink_ha_control_json(const char *target, const char *op, int pct, int kelvin,
                                            char *err_code, size_t err_cap)
{
    using namespace muse_eink;
    auto set_err = [&](const char *code) {
        if (err_code && err_cap) snprintf(err_code, err_cap, "%s", code);
    };
    if (!target || !target[0]) {
        set_err("missing_param");
        return nullptr;
    }

    auto *tmp = static_cast<HaRuntime *>(muse_eink_util::psram_calloc(1, sizeof(HaRuntime)));
    if (!tmp) tmp = static_cast<HaRuntime *>(calloc(1, sizeof(HaRuntime)));
    if (!tmp) { set_err("oom"); return nullptr; }
    load_nvs_config(tmp, false);
    if (s_open.load() && s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_rt) {
            for (int i = 0; i < kDevSlots; ++i) {
                if (!tmp->slots[i].custom_label && s_rt->slots[i].label[0] != '\0') {
                    copy_utf8_trunc(tmp->slots[i].label, sizeof(tmp->slots[i].label), s_rt->slots[i].label);
                }
            }
        }
        xSemaphoreGive(s_mtx);
    }

    if (tmp->ha_url[0] == '\0' || tmp->ha_token[0] == '\0') {
        ha_secure_zero(tmp->ha_token, sizeof(tmp->ha_token));
        free(tmp);
        set_err("unconfigured");
        return nullptr;
    }

    int match = -1;
    if (strlen(target) == 1 && target[0] >= '0' && target[0] < '0' + kDevSlots) {
        match = target[0] - '0';
    }
    for (int i = 0; i < kDevSlots && match < 0; ++i) {
        if (strcmp(tmp->slots[i].entity, target) == 0 || strcmp(tmp->slots[i].label, target) == 0) {
            match = i;
        }
    }
    for (int i = 0; i < kDevSlots && match < 0; ++i) {
        if (strstr(tmp->slots[i].label, target) != nullptr || strstr(tmp->slots[i].entity, target) != nullptr) {
            match = i;
        }
    }
    if (match < 0) {
        ha_secure_zero(tmp->ha_token, sizeof(tmp->ha_token));
        free(tmp);
        set_err("not_found");
        return nullptr;
    }

    const HaSlot &slot = tmp->slots[match];
    if (!ha_entity_id_safe(slot.entity)) {
        ha_secure_zero(tmp->ha_token, sizeof(tmp->ha_token));
        free(tmp);
        set_err("invalid_entity");
        return nullptr;
    }
    const HaKind kind = slot_kind(slot.entity);
    const char *domain = slot_domain(kind, slot.entity);
    const int k_min = (slot.min_kelvin >= 1500 && slot.min_kelvin <= 6500) ? slot.min_kelvin : 2700;
    const int k_max = (slot.max_kelvin >= k_min && slot.max_kelvin <= 9000) ? slot.max_kelvin : 6500;
    const char *svc = (kind == HaKind::MediaPlayer) ? "media_play_pause"
                    : (kind == HaKind::Button) ? "press"
                    : (kind == HaKind::Script) ? "turn_on"
                    : (kind == HaKind::InputSelect) ? "select_next"
                    : "toggle";
    if (op && op[0]) {
        if (strcmp(op, "on") == 0 || strcmp(op, "turn_on") == 0) svc = "turn_on";
        else if (strcmp(op, "off") == 0 || strcmp(op, "turn_off") == 0) svc = "turn_off";
        else if (strcmp(op, "press") == 0) svc = "press";
        else if (strcmp(op, "stop") == 0 && kind == HaKind::MediaPlayer) svc = "media_stop";
        else if (strcmp(op, "toggle") == 0) {
            svc = (kind == HaKind::MediaPlayer) ? "media_play_pause"
                : (kind == HaKind::InputSelect) ? "select_next"
                : "toggle";
        } else if (strcmp(op, "set") == 0) {
            if (kind == HaKind::Fan) svc = "set_percentage";
            else if (kind == HaKind::MediaPlayer) svc = "volume_set";
            else svc = "turn_on";
        } else {
            ha_secure_zero(tmp->ha_token, sizeof(tmp->ha_token));
            free(tmp);
            set_err("invalid_op");
            return nullptr;
        }
    } else if (pct >= 0 || kelvin >= k_min) {
        if (kind == HaKind::Fan) svc = "set_percentage";
        else if (kind == HaKind::MediaPlayer) svc = "volume_set";
        else svc = "turn_on";
    }

    cJSON *pl_obj = cJSON_CreateObject();
    if (!pl_obj) {
        ha_secure_zero(tmp->ha_token, sizeof(tmp->ha_token));
        free(tmp);
        set_err("out_of_memory");
        return nullptr;
    }
    cJSON_AddStringToObject(pl_obj, "entity_id", slot.entity);
    if (kind == HaKind::Light && strcmp(svc, "turn_on") == 0) {
        if (pct >= 0) cJSON_AddNumberToObject(pl_obj, "brightness_pct", std::clamp(pct, 1, 100));
        if (kelvin >= k_min && kelvin <= k_max) cJSON_AddNumberToObject(pl_obj, "color_temp_kelvin", kelvin);
    } else if (kind == HaKind::Fan && pct >= 0 && strcmp(svc, "turn_off") != 0) {
        cJSON_AddNumberToObject(pl_obj, "percentage", std::clamp(pct, 0, 100));
    } else if (kind == HaKind::MediaPlayer && pct >= 0 && strcmp(svc, "volume_set") == 0) {
        cJSON_AddNumberToObject(pl_obj, "volume_level", std::clamp(pct, 0, 100) / 100.0);
    }
    char *pl_str = cJSON_PrintUnformatted(pl_obj);
    cJSON_Delete(pl_obj);

    char path[128];
    snprintf(path, sizeof(path), "/api/services/%s/%s", domain, svc);
    char *hbuf = static_cast<char *>(muse_eink_util::psram_malloc(kHttpBufCap));
    if (!hbuf) hbuf = static_cast<char *>(malloc(kHttpBufCap));
    int http_st = 0;
    bool ok = (pl_str && hbuf) && ha_http_request(tmp->ha_url, tmp->ha_token, path, pl_str, hbuf, kHttpBufCap, &http_st);
    if (!ok && pl_str && hbuf && (http_st == 400 || http_st == 500) &&
        strcmp(domain, "media_player") == 0 && strcmp(svc, "media_stop") == 0) {
        snprintf(path, sizeof(path), "/api/services/media_player/media_pause");
        ok = ha_http_request(tmp->ha_url, tmp->ha_token, path, pl_str, hbuf, kHttpBufCap, &http_st);
    }
    if (pl_str) cJSON_free(pl_str);
    if (hbuf) free(hbuf);

    if (ok && s_open.load() && s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_rt) {
            if (strcmp(svc, "turn_on") == 0 || strcmp(svc, "set_percentage") == 0) s_rt->slots[match].is_on = true;
            else if (strcmp(svc, "turn_off") == 0) s_rt->slots[match].is_on = false;
            else if (strcmp(svc, "toggle") == 0) s_rt->slots[match].is_on = !s_rt->slots[match].is_on;
            if (pct >= 0) s_rt->slots[match].pct = std::clamp(pct, 0, 100);
            if (kelvin >= k_min && kelvin <= k_max) s_rt->slots[match].kelvin = kelvin;
        }
        xSemaphoreGive(s_mtx);
        s_poll_req.store(true);
        request_draw();
    }

    cJSON *res = nullptr;
    if (ok) {
        res = cJSON_CreateObject();
        if (res) {
            cJSON_AddBoolToObject(res, "ok", true);
            cJSON_AddNumberToObject(res, "slot", match);
            cJSON_AddStringToObject(res, "entity", slot.entity);
            cJSON_AddStringToObject(res, "label", slot.label);
            cJSON_AddStringToObject(res, "service", svc);
        } else {
            set_err("oom");
        }
    } else {
        set_err("ha_http_error");
    }
    ha_secure_zero(tmp->ha_token, sizeof(tmp->ha_token));
    free(tmp);
    return res;
}
