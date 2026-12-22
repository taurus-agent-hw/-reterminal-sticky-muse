/* Muse Native Minimalist Weather App (v2.9.35)
 * Taurus-style Clock Header + Auto Wi-Fi/IP Geolocation or Custom City (StickyKeyboard) +
 * Live Outdoor Weather + Every-2-Hours Forecast + 3-Day Forecast + SHT40 Indoor Sensor.
 */
#include "muse_eink_weather.h"
#include "muse_clock.h"
#include "taurus/sticky_toolbox_kbd.h"

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

extern "C" bool sticky_sht40_get_cached(float *temp_c, float *rh_pct, bool force_refresh);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
extern "C" void sticky_ds_weather_set(const char *summary);
extern "C" bool sticky_ds_weather_get(char *out, size_t cap);
#endif

namespace muse_eink {
namespace {

static constexpr const char *kNvsNs = "sticky_wx";

struct CityPreset {
    const char *zh;
    const char *en;
    double lat;
    double lon;
};

static constexpr CityPreset kCityPresets[] = {
    {"台北市", "Taipei", 25.0330, 121.5654},
    {"新北市", "New Taipei", 25.0120, 121.4657},
    {"板橋區", "Banqiao", 25.0120, 121.4657},
    {"桃園市", "Taoyuan", 24.9936, 121.3010},
    {"新竹市", "Hsinchu", 24.8138, 120.9675},
    {"台中市", "Taichung", 24.1477, 120.6736},
    {"台南市", "Tainan", 22.9999, 120.2269},
    {"高雄市", "Kaohsiung", 22.6273, 120.3014},
    {"基隆市", "Keelung", 25.1276, 121.7392},
    {"宜蘭縣", "Yilan", 24.7570, 121.7530},
    {"花蓮縣", "Hualien", 23.9872, 121.6016},
    {"台東縣", "Taitung", 22.7583, 121.1444},
    {"嘉義市", "Chiayi", 23.4801, 120.4491},
    {"屏東縣", "Pingtung", 22.6762, 120.4929},
    {"彰化縣", "Changhua", 24.0518, 120.5161},
    {"苗栗縣", "Miaoli", 24.5602, 120.8214},
    {"南投縣", "Nantou", 23.9610, 120.9719},
    {"雲林縣", "Yunlin", 23.7092, 120.4313},
    {"澎湖縣", "Penghu", 23.5712, 119.5793},
    {"金門縣", "Kinmen", 24.4493, 118.3767},
    {"東京", "Tokyo", 35.6762, 139.6503},
    {"大阪", "Osaka", 34.6937, 135.5023},
    {"首爾", "Seoul", 37.5665, 126.9780},
    {"新加坡", "Singapore", 1.3521, 103.8198},
    {"香港", "Hong Kong", 22.3193, 114.1694},
};

struct HourSlot {
    bool valid;
    char hhmm[8];
    int wmo_code;
    float temp_c;
    int rain_pct;
};

struct DayForecast {
    bool valid;
    char date[8];
    int wmo_code;
    float t_max;
    float t_min;
    int rain_pct;
};

struct WeatherData {
    bool valid;
    bool ok;
    float temp_c;
    float feels_c;
    int humidity;
    float wind_kmh;
    int wmo_code;
    char updated[16];
    HourSlot hours[6];
    DayForecast days[3];
};

static bool s_open = false;
static bool s_loc_loaded = false;
static bool s_auto_loc = true;
static char s_city_name[48] = "自動定位";
static double s_lat = 25.0120;
static double s_lon = 121.4657;
static char s_pending_city_query[48] = "";

static std::atomic<bool> s_fetching{false};
static std::atomic<bool> s_dirty{false};
static std::atomic<bool> s_pending_save_loc{false};
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
static std::atomic<bool> s_pending_save_wx{false};
static char s_pending_wx_summary[72] = "";
#endif
static SemaphoreHandle_t s_mtx = nullptr;
static WeatherData s_wx{};
static int64_t s_last_fetch_us = 0;

static void ensure_mtx(void)
{
    if (!s_mtx) s_mtx = xSemaphoreCreateMutex();
}

static const char *wmo_to_tc(int code)
{
    if (code == 0) return "晴朗";
    if (code <= 2) return "多雲時晴";
    if (code == 3) return "陰天";
    if (code == 45 || code == 48) return "有霧";
    if (code >= 51 && code <= 57) return "毛毛雨";
    if (code >= 61 && code <= 67) return "陣雨";
    if (code >= 80 && code <= 82) return "短暫雨";
    if (code >= 95) return "雷陣雨";
    return "多雲";
}

static void draw_circle_outline(freeink::ui::DisplayTarget *t, int cx, int cy, int r, int thick)
{
    const int steps = r * 6 + 24;
    for (int i = 0; i < steps; ++i) {
        float a = (float)i * 6.2831853f / (float)steps;
        int x = cx + (int)lroundf((float)r * cosf(a));
        int y = cy + (int)lroundf((float)r * sinf(a));
        t->fill(Rect{(int16_t)(x - thick / 2), (int16_t)(y - thick / 2),
                     (int16_t)thick, (int16_t)thick}, Paint::solid(Color::Black));
    }
}

static void draw_vec_refresh(freeink::ui::DisplayTarget *t, int cx, int cy, int r)
{
    Paint ink = Paint::solid(Color::Black);
    const int steps = 36;
    for (int i = 0; i < steps; ++i) {
        float a = -0.35f + (float)i * 4.85f / (float)steps;
        int x = cx + (int)lroundf((float)r * cosf(a));
        int y = cy + (int)lroundf((float)r * sinf(a));
        t->fill(Rect{(int16_t)(x - 1), (int16_t)(y - 1), 2, 2}, ink);
    }
    /* Arrowhead at top-right */
    t->line(freeink::ui::Point{(int16_t)(cx + r - 2), (int16_t)(cy - 9)},
            freeink::ui::Point{(int16_t)(cx + r + 1), (int16_t)(cy - 2)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx + r + 1), (int16_t)(cy - 2)},
            freeink::ui::Point{(int16_t)(cx + r - 7), (int16_t)(cy - 2)}, 2, ink);
}

static void draw_wmo_icon(freeink::ui::DisplayTarget *t, int code, int cx, int cy, bool large)
{
    Paint ink = Paint::solid(Color::Black);
    Paint wht = Paint::solid(Color::White);
    const int s = large ? 2 : 1;
    if (code == 0) {
        draw_circle_outline(t, cx, cy, 10 * s, s + 1);
        t->fill(Rect{(int16_t)(cx - 1), (int16_t)(cy - 16 * s), (int16_t)(s + 1), (int16_t)(4 * s)}, ink);
        t->fill(Rect{(int16_t)(cx - 1), (int16_t)(cy + 12 * s), (int16_t)(s + 1), (int16_t)(4 * s)}, ink);
        t->fill(Rect{(int16_t)(cx - 16 * s), (int16_t)(cy - 1), (int16_t)(4 * s), (int16_t)(s + 1)}, ink);
        t->fill(Rect{(int16_t)(cx + 12 * s), (int16_t)(cy - 1), (int16_t)(4 * s), (int16_t)(s + 1)}, ink);
    } else if (code <= 2) {
        draw_circle_outline(t, cx + 6 * s, cy - 6 * s, 6 * s, s + 1);
        t->fill(Rect{(int16_t)(cx - 12 * s), (int16_t)(cy - 1 * s), (int16_t)(22 * s), (int16_t)(12 * s)}, wht, (uint8_t)(6 * s));
        t->stroke(Rect{(int16_t)(cx - 13 * s), (int16_t)(cy - 1 * s), (int16_t)(24 * s), (int16_t)(13 * s)}, ink, s + 1, (uint8_t)(6 * s));
        draw_circle_outline(t, cx - 1 * s, cy - 2 * s, 7 * s, s + 1);
        t->fill(Rect{(int16_t)(cx - 10 * s), (int16_t)(cy + 1 * s), (int16_t)(18 * s), (int16_t)(9 * s)}, wht);
    } else {
        t->stroke(Rect{(int16_t)(cx - 13 * s), (int16_t)(cy - 4 * s), (int16_t)(26 * s), (int16_t)(12 * s)}, ink, s + 1, (uint8_t)(6 * s));
        draw_circle_outline(t, cx - 1 * s, cy - 6 * s, 7 * s, s + 1);
        t->fill(Rect{(int16_t)(cx - 10 * s), (int16_t)(cy - 2 * s), (int16_t)(20 * s), (int16_t)(8 * s)}, wht);
        if (code >= 51) {
            for (int k = -1; k <= 1; ++k) {
                t->fill(Rect{(int16_t)(cx + k * 7 * s - 1), (int16_t)(cy + 10 * s),
                             (int16_t)(s + 1), (int16_t)(5 * s)}, ink);
            }
        }
    }
}

struct HttpBuf {
    char *data;
    size_t len;
    size_t cap;
    bool truncated;
};

static esp_err_t wx_http_evt(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        auto *hb = static_cast<HttpBuf *>(evt->user_data);
        if (hb && hb->data && hb->cap > 0) {
            size_t avail = (hb->len < hb->cap - 1) ? (hb->cap - 1 - hb->len) : 0;
            size_t chunk = (size_t)evt->data_len;
            if (chunk > avail) {
                if (avail > 0) {
                    memcpy(hb->data + hb->len, evt->data, avail);
                    hb->len += avail;
                    hb->data[hb->len] = '\0';
                }
                hb->truncated = true;
            } else {
                memcpy(hb->data + hb->len, evt->data, chunk);
                hb->len += chunk;
                hb->data[hb->len] = '\0';
            }
        }
    }
    return ESP_OK;
}

static bool http_get_json(const char *url, char *buf, size_t cap, size_t *out_len)
{
    if (!url || !url[0] || !buf || cap == 0) {
        if (out_len) *out_len = 0;
        return false;
    }
    buf[0] = '\0';
    HttpBuf hb{buf, 0, cap, false};
    esp_http_client_config_t cfg{};
    cfg.url = url;
    cfg.timeout_ms = 7000;
    cfg.event_handler = wx_http_evt;
    cfg.user_data = &hb;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    esp_http_client_handle_t cl = esp_http_client_init(&cfg);
    if (!cl) return false;
    if (strstr(url, "nominatim.openstreetmap.org") != nullptr) {
        esp_http_client_set_header(cl, "User-Agent", "MuseSticky/2.9.66 (reTerminal-Sticky-ESP32S3)");
    }
    esp_err_t err = esp_http_client_perform(cl);
    int status = esp_http_client_get_status_code(cl);
    esp_http_client_cleanup(cl);
    if (out_len) *out_len = hb.len;
    return (err == ESP_OK && status == 200 && !hb.truncated && hb.len > 10);
}

static void copy_utf8_safe_wx(char *dst, size_t cap, const char *src, size_t max_bytes);

static void copy_utf8_safe_wx(char *dst, size_t cap, const char *src)
{
    copy_utf8_safe_wx(dst, cap, src, cap > 0 ? (cap - 1) : 0);
}

static bool is_valid_latlon(double la, double lo)
{
    return std::isfinite(la) && std::isfinite(lo) &&
           la >= -90.0 && la <= 90.0 && lo >= -180.0 && lo <= 180.0;
}

static const char *json_str(const cJSON *item)
{
    return (cJSON_IsString(item) && item->valuestring) ? item->valuestring : nullptr;
}

static void url_encode_utf8(const char *in, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!in || !in[0]) return;
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 4 < cap; ++i) {
        unsigned char c = (unsigned char)in[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out[j++] = (char)c;
        } else if (c == ' ') {
            out[j++] = '+';
        } else {
            out[j++] = '%';
            out[j++] = hex[(c >> 4) & 0xF];
            out[j++] = hex[c & 0xF];
        }
    }
    out[j] = '\0';
}

static const char *map_en_city_to_zh(const char *en)
{
    if (!en || !en[0]) return nullptr;
    for (const auto &p : kCityPresets) {
        if (strcasestr(en, p.en) != nullptr) return p.zh;
    }
    return nullptr;
}

static void copy_utf8_safe_wx(char *dst, size_t cap, const char *src, size_t max_bytes)
{
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t limit = cap - 1;
    if (max_bytes < limit) limit = max_bytes;
    size_t n = 0;
    while (src[n] != '\0' && n < limit) {
        unsigned char c = static_cast<unsigned char>(src[n]);
        size_t clen = 1;
        if ((c & 0xE0) == 0xC0) clen = 2;
        else if ((c & 0xF0) == 0xE0) clen = 3;
        else if ((c & 0xF8) == 0xF0) clen = 4;
        if (n + clen > limit) break;
        bool valid = true;
        for (size_t k = 1; k < clen; ++k) {
            if (src[n + k] == '\0' || (static_cast<unsigned char>(src[n + k]) & 0xC0) != 0x80) {
                valid = false;
                break;
            }
        }
        if (!valid) break;
        n += clen;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void load_loc_nvs(void)
{
    if (s_loc_loaded) return;
    s_loc_loaded = true;
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &nh) == ESP_OK) {
        uint8_t mode = 0;
        if (nvs_get_u8(nh, "auto", &mode) == ESP_OK) {
            s_auto_loc = (mode != 0);
        } else {
            s_auto_loc = true;
        }
        char cname[48] = {};
        size_t clen = sizeof(cname);
        if (nvs_get_str(nh, "cname", cname, &clen) == ESP_OK && cname[0]) {
            copy_utf8_safe_wx(s_city_name, sizeof(s_city_name), cname, sizeof(s_city_name) - 1);
        }
        char slat[24] = {}, slon[24] = {};
        size_t l1 = sizeof(slat), l2 = sizeof(slon);
        if (nvs_get_str(nh, "lat", slat, &l1) == ESP_OK &&
            nvs_get_str(nh, "lon", slon, &l2) == ESP_OK && slat[0] && slon[0]) {
            char *e1 = nullptr, *e2 = nullptr;
            const double la = std::strtod(slat, &e1);
            const double lo = std::strtod(slon, &e2);
            const bool parsed_lat = (e1 != nullptr && e1 != slat);
            const bool parsed_lon = (e2 != nullptr && e2 != slon);
            while (parsed_lat && (*e1 == ' ' || *e1 == '\t')) ++e1;
            while (parsed_lon && (*e2 == ' ' || *e2 == '\t')) ++e2;
            if (parsed_lat && *e1 == '\0' &&
                parsed_lon && *e2 == '\0' &&
                std::isfinite(la) && std::isfinite(lo) &&
                la >= -90.0 && la <= 90.0 && lo >= -180.0 && lo <= 180.0) {
                s_lat = la;
                s_lon = lo;
            }
        }
        nvs_close(nh);
    }
}

static void save_loc_nvs(void)
{
    nvs_handle_t nh = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &nh) == ESP_OK) {
        nvs_set_u8(nh, "auto", s_auto_loc ? 1 : 0);
        nvs_set_str(nh, "cname", s_city_name);
        char slat[24], slon[24];
        snprintf(slat, sizeof(slat), "%.4f", s_lat);
        snprintf(slon, sizeof(slon), "%.4f", s_lon);
        nvs_set_str(nh, "lat", slat);
        nvs_set_str(nh, "lon", slon);
        nvs_commit(nh);
        nvs_close(nh);
    }
}

static bool resolve_city_query(const char *query, char *buf, size_t cap)
{
    if (!query || !query[0]) return false;
    /* 1. Check built-in presets first */
    for (const auto &p : kCityPresets) {
        if (strstr(p.zh, query) != nullptr || strstr(query, p.zh) != nullptr ||
            strcasecmp(p.en, query) == 0) {
            s_lat = p.lat;
            s_lon = p.lon;
            copy_utf8_safe_wx(s_city_name, sizeof(s_city_name), p.zh, sizeof(s_city_name) - 1);
            return true;
        }
    }
    /* 2. Query Open-Meteo Geocoding API */
    char enc[128];
    url_encode_utf8(query, enc, sizeof(enc));
    char url[256];
    snprintf(url, sizeof(url),
             "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=1&language=zh&format=json",
             enc);
    if (http_get_json(url, buf, cap, nullptr)) {
        cJSON *root = cJSON_Parse(buf);
        if (root) {
            cJSON *res = cJSON_GetObjectItem(root, "results");
            cJSON *r0 = (cJSON_IsArray(res) && cJSON_GetArraySize(res) > 0) ? cJSON_GetArrayItem(res, 0) : nullptr;
            if (r0) {
                cJSON *jlat = cJSON_GetObjectItem(r0, "latitude");
                cJSON *jlon = cJSON_GetObjectItem(r0, "longitude");
                cJSON *jname = cJSON_GetObjectItem(r0, "name");
                if (cJSON_IsNumber(jlat) && cJSON_IsNumber(jlon) &&
                    is_valid_latlon(jlat->valuedouble, jlon->valuedouble)) {
                    s_lat = jlat->valuedouble;
                    s_lon = jlon->valuedouble;
                    const char *gname = json_str(jname);
                    copy_utf8_safe_wx(s_city_name, sizeof(s_city_name),
                                      (gname && gname[0]) ? gname : query);
                    cJSON_Delete(root);
                    return true;
                }
            }
            cJSON_Delete(root);
        }
    }
    return false;
}

static bool reverse_geocode_district(double lat, double lon, char *buf, size_t cap, char *out_name, size_t out_cap)
{
    if (!out_name || out_cap == 0 || !is_valid_latlon(lat, lon)) return false;
    out_name[0] = '\0';
    char url[192];
    snprintf(url, sizeof(url),
             "https://nominatim.openstreetmap.org/reverse?format=jsonv2&lat=%.4f&lon=%.4f&zoom=14&accept-language=zh-TW",
             lat, lon);
    if (!http_get_json(url, buf, cap, nullptr)) return false;
    cJSON *root = cJSON_Parse(buf);
    if (!root) return false;
    cJSON *addr = cJSON_GetObjectItem(root, "address");
    bool ok = false;
    if (cJSON_IsObject(addr)) {
        const char *dist = json_str(cJSON_GetObjectItem(addr, "city_district"));
        if (!dist || !dist[0]) dist = json_str(cJSON_GetObjectItem(addr, "suburb"));
        if (!dist || !dist[0]) dist = json_str(cJSON_GetObjectItem(addr, "town"));
        if (!dist || !dist[0]) dist = json_str(cJSON_GetObjectItem(addr, "district"));
        const char *city = json_str(cJSON_GetObjectItem(addr, "city"));
        if (!city || !city[0]) city = json_str(cJSON_GetObjectItem(addr, "county"));
        if (dist && dist[0]) {
            if (city && city[0] && strstr(city, dist) == nullptr && strstr(dist, city) == nullptr) {
                char merged[64];
                /* Shorten e.g. 新北市板橋區 -> 新北板橋區 so header stays crisp */
                if (strncmp(city, "新北市", 9) == 0) {
                    snprintf(merged, sizeof(merged), "新北%s", dist);
                } else if (strncmp(city, "臺北市", 9) == 0 || strncmp(city, "台北市", 9) == 0) {
                    snprintf(merged, sizeof(merged), "台北%s", dist);
                } else if (strncmp(city, "桃園市", 9) == 0) {
                    snprintf(merged, sizeof(merged), "桃園%s", dist);
                } else if (strncmp(city, "臺中市", 9) == 0 || strncmp(city, "台中市", 9) == 0) {
                    snprintf(merged, sizeof(merged), "台中%s", dist);
                } else if (strncmp(city, "臺南市", 9) == 0 || strncmp(city, "台南市", 9) == 0) {
                    snprintf(merged, sizeof(merged), "台南%s", dist);
                } else if (strncmp(city, "高雄市", 9) == 0) {
                    snprintf(merged, sizeof(merged), "高雄%s", dist);
                } else {
                    snprintf(merged, sizeof(merged), "%s%s", city, dist);
                }
                copy_utf8_safe_wx(out_name, out_cap, merged);
            } else {
                copy_utf8_safe_wx(out_name, out_cap, dist);
            }
            ok = (out_name[0] != '\0');
        } else if (city && city[0]) {
            copy_utf8_safe_wx(out_name, out_cap, city);
            ok = (out_name[0] != '\0');
        }
    }
    cJSON_Delete(root);
    return ok;
}

static void detect_ip_location(char *buf, size_t cap)
{
    double det_lat = 0.0, det_lon = 0.0;
    bool got_coords = false;
    char fallback_city[48] = {};

    /* Tier 1: ipwho.is */
    if (http_get_json("https://ipwho.is/", buf, cap, nullptr)) {
        cJSON *root = cJSON_Parse(buf);
        if (root) {
            if (cJSON_IsTrue(cJSON_GetObjectItem(root, "success"))) {
                cJSON *jlat = cJSON_GetObjectItem(root, "latitude");
                cJSON *jlon = cJSON_GetObjectItem(root, "longitude");
                const char *city_s = json_str(cJSON_GetObjectItem(root, "city"));
                const char *reg_s = json_str(cJSON_GetObjectItem(root, "region"));
                if (cJSON_IsNumber(jlat) && cJSON_IsNumber(jlon) &&
                    is_valid_latlon(jlat->valuedouble, jlon->valuedouble)) {
                    det_lat = jlat->valuedouble;
                    det_lon = jlon->valuedouble;
                    got_coords = true;
                    const char *zh = city_s ? map_en_city_to_zh(city_s) : nullptr;
                    if (!zh && reg_s) zh = map_en_city_to_zh(reg_s);
                    copy_utf8_safe_wx(fallback_city, sizeof(fallback_city),
                                      zh ? zh : ((city_s && city_s[0]) ? city_s : ""));
                }
            }
            cJSON_Delete(root);
        }
    }

    /* Tier 2 fallback: geojs.io */
    if (!got_coords && http_get_json("https://get.geojs.io/v1/ip/geo.json", buf, cap, nullptr)) {
        cJSON *root = cJSON_Parse(buf);
        if (root) {
            const char *slat = json_str(cJSON_GetObjectItem(root, "latitude"));
            const char *slon = json_str(cJSON_GetObjectItem(root, "longitude"));
            const char *city_s = json_str(cJSON_GetObjectItem(root, "city"));
            const char *reg_s = json_str(cJSON_GetObjectItem(root, "region"));
            if (slat && slon) {
                char *e1 = nullptr, *e2 = nullptr;
                double la = strtod(slat, &e1);
                double lo = strtod(slon, &e2);
                if (e1 != slat && e2 != slon && is_valid_latlon(la, lo)) {
                    det_lat = la;
                    det_lon = lo;
                    got_coords = true;
                    const char *zh = city_s ? map_en_city_to_zh(city_s) : nullptr;
                    if (!zh && reg_s) zh = map_en_city_to_zh(reg_s);
                    copy_utf8_safe_wx(fallback_city, sizeof(fallback_city),
                                      zh ? zh : ((city_s && city_s[0]) ? city_s : ""));
                }
            }
            cJSON_Delete(root);
        }
    }

    if (!got_coords) return;

    s_lat = det_lat;
    s_lon = det_lon;
    /* Tier 3: dynamic reverse geocoding to district/township level */
    char precise_name[64] = {};
    if (reverse_geocode_district(det_lat, det_lon, buf, cap, precise_name, sizeof(precise_name))) {
        copy_utf8_safe_wx(s_city_name, sizeof(s_city_name), precise_name);
    } else if (fallback_city[0]) {
        copy_utf8_safe_wx(s_city_name, sizeof(s_city_name), fallback_city);
    }
    s_pending_save_loc.store(true);
}

static void weather_fetch_task(void *)
{
    WeatherData out{};
    bool ok = false;

    const size_t cap = 16384;
    bool buf_spiram = true;
    char *buf = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf_spiram = false;
        buf = (char *)malloc(cap);
    }

    if (buf) {
        if (s_pending_city_query[0]) {
            char q[48];
            snprintf(q, sizeof(q), "%s", s_pending_city_query);
            s_pending_city_query[0] = '\0';
            if (resolve_city_query(q, buf, cap)) {
                s_auto_loc = false;
                s_pending_save_loc.store(true);
            }
        } else if (s_auto_loc) {
            detect_ip_location(buf, cap);
        }

        char url[512];
        snprintf(url, sizeof(url),
                 "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                 "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m"
                 "&hourly=temperature_2m,weather_code,precipitation_probability"
                 "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
                 "&timezone=auto&forecast_days=3",
                 s_lat, s_lon);

        if (http_get_json(url, buf, cap, nullptr)) {
            cJSON *root = cJSON_Parse(buf);
            if (root) {
                cJSON *cur = cJSON_GetObjectItem(root, "current");
                cJSON *hourly = cJSON_GetObjectItem(root, "hourly");
                cJSON *daily = cJSON_GetObjectItem(root, "daily");
                char cur_time[24] = {};

                if (cJSON_IsObject(cur)) {
                    auto num = [](cJSON *o, const char *k, float def) {
                        cJSON *it = cJSON_GetObjectItem(o, k);
                        return cJSON_IsNumber(it) ? (float)it->valuedouble : def;
                    };
                    out.temp_c = num(cur, "temperature_2m", 0.0f);
                    out.feels_c = num(cur, "apparent_temperature", out.temp_c);
                    out.humidity = (int)lroundf(num(cur, "relative_humidity_2m", 0.0f));
                    out.wind_kmh = num(cur, "wind_speed_10m", 0.0f);
                    out.wmo_code = (int)num(cur, "weather_code", 0.0f);
                    const char *ct = json_str(cJSON_GetObjectItem(cur, "time"));
                    if (ct && strlen(ct) >= 16) {
                        snprintf(cur_time, sizeof(cur_time), "%.16s", ct);
                        snprintf(out.updated, sizeof(out.updated), "%.5s", ct + 11);
                    } else {
                        snprintf(out.updated, sizeof(out.updated), "剛剛");
                    }
                    out.valid = true;
                    ok = true;
                }

                /* Extract 6 slots spaced by 2 hours from current hour */
                if (cJSON_IsObject(hourly)) {
                    cJSON *htimes = cJSON_GetObjectItem(hourly, "time");
                    cJSON *htemps = cJSON_GetObjectItem(hourly, "temperature_2m");
                    cJSON *hcodes = cJSON_GetObjectItem(hourly, "weather_code");
                    cJSON *hrains = cJSON_GetObjectItem(hourly, "precipitation_probability");
                    int total_h = cJSON_IsArray(htimes) ? cJSON_GetArraySize(htimes) : 0;
                    int start_idx = 0;
                    if (cur_time[0]) {
                        char cur_hr[16];
                        snprintf(cur_hr, sizeof(cur_hr), "%.13s", cur_time); /* YYYY-MM-DDTHH */
                        for (int i = 0; i < total_h; ++i) {
                            const char *ht = json_str(cJSON_GetArrayItem(htimes, i));
                            if (ht && strncmp(ht, cur_hr, 13) >= 0) {
                                start_idx = i;
                                break;
                            }
                        }
                    }
                    for (int s = 0; s < 6; ++s) {
                        int idx = start_idx + s * 2;
                        if (idx >= total_h) break;
                        HourSlot &hs = out.hours[s];
                        cJSON *jt = cJSON_GetArrayItem(htimes, idx);
                        cJSON *jtp = cJSON_GetArrayItem(htemps, idx);
                        cJSON *jc = cJSON_GetArrayItem(hcodes, idx);
                        cJSON *jr = cJSON_GetArrayItem(hrains, idx);
                        const char *ht = json_str(jt);
                        if (ht && strlen(ht) >= 16) {
                            snprintf(hs.hhmm, sizeof(hs.hhmm), "%.5s", ht + 11);
                            hs.temp_c = cJSON_IsNumber(jtp) ? (float)jtp->valuedouble : 0.0f;
                            hs.wmo_code = cJSON_IsNumber(jc) ? (int)jc->valuedouble : 0;
                            hs.rain_pct = cJSON_IsNumber(jr) ? (int)lroundf((float)jr->valuedouble) : 0;
                            hs.valid = true;
                        }
                    }
                }

                if (cJSON_IsObject(daily)) {
                    cJSON *dates = cJSON_GetObjectItem(daily, "time");
                    cJSON *codes = cJSON_GetObjectItem(daily, "weather_code");
                    cJSON *tmaxs = cJSON_GetObjectItem(daily, "temperature_2m_max");
                    cJSON *tmins = cJSON_GetObjectItem(daily, "temperature_2m_min");
                    cJSON *rains = cJSON_GetObjectItem(daily, "precipitation_probability_max");
                    for (int i = 0; i < 3; ++i) {
                        DayForecast &d = out.days[i];
                        cJSON *jd = cJSON_GetArrayItem(dates, i);
                        cJSON *jc = cJSON_GetArrayItem(codes, i);
                        cJSON *jhi = cJSON_GetArrayItem(tmaxs, i);
                        cJSON *jlo = cJSON_GetArrayItem(tmins, i);
                        cJSON *jr = cJSON_GetArrayItem(rains, i);
                        const char *ds = json_str(jd);
                        if (ds && strlen(ds) >= 10) {
                            snprintf(d.date, sizeof(d.date), "%.5s", ds + 5);
                            d.wmo_code = cJSON_IsNumber(jc) ? (int)jc->valuedouble : 0;
                            d.t_max = cJSON_IsNumber(jhi) ? (float)jhi->valuedouble : 0.0f;
                            d.t_min = cJSON_IsNumber(jlo) ? (float)jlo->valuedouble : 0.0f;
                            d.rain_pct = cJSON_IsNumber(jr) ? (int)lroundf((float)jr->valuedouble) : 0;
                            d.valid = true;
                        }
                    }
                }
                cJSON_Delete(root);
            }
        }
        if (buf_spiram) heap_caps_free(buf);
        else free(buf);
    }

    ensure_mtx();
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        if (ok) {
            out.ok = true;
            s_wx = out;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
            {
                char city_safe[16];
                copy_utf8_safe_wx(city_safe, sizeof(city_safe),
                                  s_city_name[0] ? s_city_name : "當地");
                char wbuf[72];
                int pop = out.hours[0].valid ? out.hours[0].rain_pct
                        : (out.days[0].valid ? out.days[0].rain_pct : 0);
                snprintf(wbuf, sizeof(wbuf), "%s · %s %.0f°C · 降雨 %d%%",
                         city_safe[0] ? city_safe : "當地",
                         wmo_to_tc(out.wmo_code), out.temp_c, pop);
                copy_utf8_safe_wx(s_pending_wx_summary, sizeof(s_pending_wx_summary), wbuf);
                s_pending_save_wx.store(true);
            }
#endif
        } else {
            s_wx.ok = false;
        }
        xSemaphoreGive(s_mtx);
    }
    s_last_fetch_us = esp_timer_get_time();
    s_fetching = false;
    s_dirty = true;
    vTaskDelete(nullptr);
}

static void start_fetch(void)
{
    if (s_fetching.exchange(true)) return;
    if (xTaskCreateWithCaps(weather_fetch_task, "wx_fetch", 8192, nullptr, 3, nullptr,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        if (xTaskCreate(weather_fetch_task, "wx_fetch", 8192, nullptr, 3, nullptr) != pdPASS) {
            s_fetching = false;
            s_dirty = true;
        }
    }
}

static void on_city_confirmed(const char *text, void *ctx)
{
    (void)ctx;
    if (text && text[0]) {
        if (strcmp(text, "自動定位") == 0 || strcmp(text, "自動") == 0) {
            s_auto_loc = true;
            snprintf(s_city_name, sizeof(s_city_name), "自動定位");
            s_pending_city_query[0] = '\0';
            save_loc_nvs();
        } else {
            copy_utf8_safe_wx(s_pending_city_query, sizeof(s_pending_city_query), text, sizeof(s_pending_city_query) - 1);
        }
        start_fetch();
    }
    request_draw();
}

static constexpr int kHeaderH = 62;

struct WeatherLayout {
    int W;
    int H;
    bool landscape;
    int header_h;
    int refresh_x_min;
    int split_x;
    int clock_cx;
    int clock_y;
    int sub_clk_y;
    int left_div_y;
    int hero_x;
    int hero_y;
    int hero_w;
    int right_x0;
    int right_w;
    int hr_title_y;
    int hr_y;
    int hr_h;
    int right_div_y;
    int day_title_y;
    int col_y;
    int col_h;
};

static WeatherLayout compute_weather_layout(int w, int h)
{
    WeatherLayout L{};
    L.W = std::max(240, w);
    L.H = std::max(240, h);
    L.landscape = (L.W > L.H);
    L.header_h = kHeaderH;
    L.refresh_x_min = L.W - 96;
    if (L.landscape) {
        L.split_x = (L.W * 47) / 100;
        L.clock_cx = L.split_x / 2;
        L.clock_y = 74;
        L.sub_clk_y = 170;
        L.left_div_y = 202;
        L.hero_x = 0;
        L.hero_y = 216;
        L.hero_w = L.split_x;
        L.right_x0 = L.split_x + 1;
        L.right_w = L.W - L.right_x0;
        L.hr_title_y = 72;
        L.hr_y = 104;
        L.hr_h = 148;
        L.right_div_y = 264;
        L.day_title_y = 274;
        L.col_y = 306;
        L.col_h = std::max(0, L.H - L.col_y - 14);
    } else {
        L.split_x = L.W;
        L.clock_cx = L.W / 2;
        L.clock_y = 72;
        L.sub_clk_y = 174;
        L.left_div_y = 210;
        L.hero_x = 0;
        L.hero_y = 220;
        L.hero_w = L.W;
        L.right_x0 = 0;
        L.right_w = L.W;
        L.hr_title_y = 376;
        L.hr_y = 414;
        L.hr_h = 144;
        L.right_div_y = 568;
        L.day_title_y = 576;
        L.col_y = 612;
        L.col_h = std::max(0, L.H - L.col_y - 14);
    }
    return L;
}

static void open_city_modal(void)
{
    static const char *const kCityChips[6] = {"自動定位", "台北", "新北", "台中", "高雄", "東京"};
    toolbox_kbd::modal().open("設定天氣城市", s_auto_loc ? "" : s_city_name, 24,
                              sticky_keyboard::Layer::Zhuyin,
                              kCityChips, 6,
                              on_city_confirmed, nullptr);
}

}  // namespace

void weather_open(void)
{
    ensure_mtx();
    load_loc_nvs();
    s_open = true;
    navigation_changed();
    request_draw();
    start_fetch();
}

void weather_close(void)
{
    if (toolbox_kbd::modal().isOpen()) toolbox_kbd::modal().close(true);
    s_open = false;
    navigation_changed();
    request_draw();
}

bool weather_is_open(void) { return s_open; }

void weather_screen(Screen &screen)
{
    (void)screen;
    if (toolbox_kbd::modal().isOpen()) {
        toolbox_kbd::modal().draw(target(), g_w, g_h);
        return;
    }

    auto *t = target();
    if (!t) return;
    const WeatherLayout L = compute_weather_layout(g_w, g_h);
    const int W = L.W, H = L.H;
    Paint ink = Paint::solid(Color::Black);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    /* 1. Header: [Vector Back]   [City Name (tap to edit)]   [Vector Refresh] */
    toolbox_kbd::draw_vec_back(t, 16, L.header_h / 2, Color::Black);
    char hdr_city[64];
    snprintf(hdr_city, sizeof(hdr_city), "%s%s", s_auto_loc ? "定位: " : "", s_city_name);
    const auto hdr_font = (text_width(FONT_M20, hdr_city) > W - 180) ? FONT_M16 : FONT_M20;
    const int hdr_w = text_width(hdr_font, hdr_city);
    draw_text_centered(W / 2 - 10, 18, hdr_font, hdr_city);
    const int edit_x = std::min(W / 2 + hdr_w / 2 + 6, W - 78);
    toolbox_kbd::draw_vec_edit(t, edit_x, L.header_h / 2, Color::Black);
    if (s_fetching) {
        draw_text(W - 56, 20, FONT_M20, "...");
    } else {
        draw_vec_refresh(t, W - 36, L.header_h / 2, 11);
    }
    t->fill(Rect{0, (int16_t)L.header_h, (int16_t)W, 2}, ink);

    /* 2. Taurus Clock Homepage Band */
    static const char *const kWdayZh[7] = {"日", "一", "二", "三", "四", "五", "六"};
    struct tm ltm{};
    bool has_tm = muse_clock_local(&ltm);
    char tbuf[16] = "--:--";
    if (has_tm) {
        int disp_h = ltm.tm_hour;
        if (!muse_clock_24h()) {
            disp_h %= 12;
            if (disp_h == 0) disp_h = 12;
        }
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", disp_h, ltm.tm_min);
    }
    draw_text_centered(L.clock_cx, L.clock_y, FONT_M84, tbuf, Color::Black, 2);

    float in_t = 0.0f, in_rh = 0.0f;
    bool has_env = sticky_sht40_get_cached(&in_t, &in_rh, false);
    char sub_clk[96] = {};
    size_t pos = 0;
    auto clamp_step = [&](int n) {
        if (n > 0) {
            size_t rem = sizeof(sub_clk) - 1 - pos;
            pos += ((size_t)n < rem) ? (size_t)n : rem;
        }
    };
    if (has_tm && pos + 1 < sizeof(sub_clk)) {
        int wd = (ltm.tm_wday >= 0 && ltm.tm_wday < 7) ? ltm.tm_wday : 0;
        clamp_step(snprintf(sub_clk + pos, sizeof(sub_clk) - pos, "%02d/%02d 週%s",
                            ltm.tm_mon + 1, ltm.tm_mday, kWdayZh[wd]));
    }
    if (has_env && pos + 1 < sizeof(sub_clk)) {
        if (pos > 0) clamp_step(snprintf(sub_clk + pos, sizeof(sub_clk) - pos, L.landscape ? "  " : "   "));
        if (pos + 1 < sizeof(sub_clk)) {
            clamp_step(snprintf(sub_clk + pos, sizeof(sub_clk) - pos, "室內 %.1f°C  %.0f%%", in_t, in_rh));
        }
    }
    if (sub_clk[0]) {
        const auto sub_font = (text_width(FONT_M20, sub_clk) > L.hero_w - 24) ? FONT_M16 : FONT_M20;
        draw_text_centered(L.clock_cx, L.sub_clk_y, sub_font, sub_clk);
    }
    t->fill(Rect{20, (int16_t)L.left_div_y, (int16_t)(L.hero_w - 40), 1}, ink);

    if (L.landscape) {
        t->fill(Rect{(int16_t)L.split_x, (int16_t)(L.header_h + 10), 1, (int16_t)(H - L.header_h - 24)}, ink);
    }

    WeatherData snap{};
    ensure_mtx();
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        snap = s_wx;
        xSemaphoreGive(s_mtx);
    }

    /* 3. Current Outdoor Weather Hero */
    const int hero_y = L.hero_y;
    if (snap.valid) {
        char temp_s[24];
        snprintf(temp_s, sizeof(temp_s), "%.1f°", snap.temp_c);
        draw_text(24, hero_y, FONT_M84, temp_s);

        draw_wmo_icon(t, snap.wmo_code, L.hero_w - (L.landscape ? 58 : 78), hero_y + 38, true);
        char cond_s[40];
        snprintf(cond_s, sizeof(cond_s), "%s  %s", wmo_to_tc(snap.wmo_code), snap.updated);
        if (L.landscape) {
            draw_text(24, hero_y + 102, FONT_M20, cond_s);
            char det_a[40], det_b[40];
            snprintf(det_a, sizeof(det_a), "體感 %.0f°  降雨 %d%%",
                     snap.feels_c, snap.days[0].valid ? snap.days[0].rain_pct : 0);
            snprintf(det_b, sizeof(det_b), "濕度 %d%%  風 %.0fkm/h",
                     snap.humidity, snap.wind_kmh);
            draw_text(24, hero_y + 142, FONT_M16, det_a);
            draw_text(24, hero_y + 172, FONT_M16, det_b);
        } else {
            int cw = text_width(FONT_M20, cond_s);
            draw_text(W - 24 - cw, hero_y + 78, FONT_M20, cond_s);

            char det1[80];
            snprintf(det1, sizeof(det1), "體感 %.0f°  降雨 %d%%  濕度 %d%%  風 %.0fkm/h",
                     snap.feels_c, snap.days[0].valid ? snap.days[0].rain_pct : 0,
                     snap.humidity, snap.wind_kmh);
            draw_text(24, hero_y + 114, FONT_M16, det1);
        }
    } else {
        draw_text_centered(L.clock_cx, hero_y + 42, FONT_M28, s_fetching ? "正在更新天氣..." : "尚無天氣資料");
        draw_text_centered(L.clock_cx, hero_y + 88, FONT_M20, "點擊上方城市可自行設定");
    }
    if (!L.landscape) {
        t->fill(Rect{20, 368, (int16_t)(W - 40), 1}, ink);
    }

    /* 4. Every 2 Hours Forecast (6 columns) */
    draw_text(L.right_x0 + (L.landscape ? 16 : 24), L.hr_title_y, FONT_M20, "每 2 小時預報");
    const int hr_y = L.hr_y;
    const int hr_h = L.hr_h;
    const int hw = L.right_w / 6;
    for (int i = 0; i < 6; ++i) {
        if (i > 0) t->fill(Rect{(int16_t)(L.right_x0 + i * hw), (int16_t)hr_y, 1, (int16_t)hr_h}, ink);
        const int cx = L.right_x0 + i * hw + hw / 2;
        if (snap.hours[i].valid) {
            draw_text_centered(cx, hr_y + 4, FONT_M16, snap.hours[i].hhmm);
            draw_wmo_icon(t, snap.hours[i].wmo_code, cx, hr_y + 52, false);
            char ht[16];
            snprintf(ht, sizeof(ht), "%.0f°", snap.hours[i].temp_c);
            draw_text_centered(cx, hr_y + 86, FONT_M20, ht);
            char hrp[16];
            snprintf(hrp, sizeof(hrp), "%d%%", snap.hours[i].rain_pct);
            draw_text_centered(cx, hr_y + 118, FONT_M16, hrp);
        } else {
            draw_text_centered(cx, hr_y + 60, FONT_M16, "--");
        }
    }
    t->fill(Rect{(int16_t)(L.right_x0 + (L.landscape ? 16 : 20)), (int16_t)L.right_div_y,
                 (int16_t)(L.right_w - (L.landscape ? 34 : 40)), 1}, ink);

    /* 5. 3-Day Forecast (3 columns) */
    draw_text(L.right_x0 + (L.landscape ? 16 : 24), L.day_title_y, FONT_M20, "未來三日預報");
    const int col_y = L.col_y;
    const int col_h = L.col_h;
    const int col_w = L.right_w / 3;
    static const char *const kDayLbl[3] = {"今天", "明天", "後天"};
    if (col_h > 0) {
        t->fill(Rect{(int16_t)(L.right_x0 + col_w), (int16_t)col_y, 1, (int16_t)col_h}, ink);
        t->fill(Rect{(int16_t)(L.right_x0 + col_w * 2), (int16_t)col_y, 1, (int16_t)col_h}, ink);
    }

    for (int i = 0; i < 3; ++i) {
        const int cx = L.right_x0 + i * col_w + col_w / 2;
        char dline[24];
        if (snap.days[i].valid) {
            snprintf(dline, sizeof(dline), "%s %s", kDayLbl[i], snap.days[i].date);
        } else {
            snprintf(dline, sizeof(dline), "%s", kDayLbl[i]);
        }
        draw_text_centered(cx, col_y + 6, FONT_M16, dline);
        if (snap.days[i].valid) {
            draw_wmo_icon(t, snap.days[i].wmo_code, cx, col_y + 56, false);
            char tr[24];
            snprintf(tr, sizeof(tr), "%.0f°/%.0f°", snap.days[i].t_min, snap.days[i].t_max);
            draw_text_centered(cx, col_y + 92, FONT_M20, tr);
            char rp[20];
            snprintf(rp, sizeof(rp), "雨 %d%%", snap.days[i].rain_pct);
            draw_text_centered(cx, col_y + 128, FONT_M16, rp);
        } else {
            draw_text_centered(cx, col_y + 72, FONT_M20, "--");
        }
    }
}

bool weather_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (toolbox_kbd::modal().isOpen()) {
        return toolbox_kbd::modal().touch(x, y, down, is_move, now_us);
    }
    if (!down || is_move) return true;
    const WeatherLayout L = compute_weather_layout(g_w, g_h);
    if (y <= L.header_h) {
        if (toolbox_kbd::hit_header_back(x, y, L.header_h)) {
            weather_close();
            return true;
        }
        if (x >= L.refresh_x_min) {
            start_fetch();
            request_draw();
            return true;
        }
        open_city_modal();
        return true;
    }
    if (!s_wx.valid && x >= L.hero_x && x < L.hero_x + L.hero_w &&
        y >= L.hero_y && y < (L.landscape ? L.H : 368)) {
        open_city_modal();
        return true;
    }
    return true;
}

bool weather_tick(void)
{
    if (s_pending_save_loc.exchange(false)) save_loc_nvs();
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (s_pending_save_wx.exchange(false)) {
        char wbuf[72] = {};
        ensure_mtx();
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        copy_utf8_safe_wx(wbuf, sizeof(wbuf), s_pending_wx_summary);
        xSemaphoreGive(s_mtx);
        if (wbuf[0]) sticky_ds_weather_set(wbuf);
    }
#endif
    if (s_dirty.exchange(false)) return true;
    if (!s_fetching) {
        int64_t now_us = esp_timer_get_time();
        bool stale = (s_last_fetch_us > 0 && now_us - s_last_fetch_us > 900LL * 1000000LL);
        bool cold_empty = false;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        static int64_t s_last_cold_try_us = 0;
        if (s_last_fetch_us == 0 && (!s_last_cold_try_us || now_us - s_last_cold_try_us > 60LL * 1000000LL)) {
            char cached[72] = {};
            if (!sticky_ds_weather_get(cached, sizeof(cached))) {
                cold_empty = true;
                s_last_cold_try_us = now_us;
            }
        }
#endif
        if (stale || cold_empty) {
            start_fetch();
        }
    }
    return false;
}


bool weather_get_summary(char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = '\0';
    ensure_mtx();
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool ok = s_wx.valid && s_wx.ok;
    WeatherData wx = s_wx;
    char city[48];
    strlcpy(city, s_city_name, sizeof(city));
    xSemaphoreGive(s_mtx);
    if (!ok) {
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
        return sticky_ds_weather_get(out, cap);
#else
        return false;
#endif
    }
    char city_safe[20];
    const char *csrc = city[0] ? city : "當地";
    size_t cl = strlen(csrc);
    if (cl > 15) cl = 15;
    while (cl > 0 && ((unsigned char)csrc[cl] & 0xC0) == 0x80) cl--;
    memcpy(city_safe, csrc, cl);
    city_safe[cl] = '\0';
    int pop = wx.hours[0].valid ? wx.hours[0].rain_pct : (wx.days[0].valid ? wx.days[0].rain_pct : 0);
    snprintf(out, cap, "%s · %s %.0f°C · 降雨 %d%%",
             city_safe[0] ? city_safe : "當地", wmo_to_tc(wx.wmo_code), wx.temp_c, pop);
    return true;
}

void weather_get_coords(double *lat, double *lon)
{
    if (lat) *lat = s_lat;
    if (lon) *lon = s_lon;
}

}  // namespace muse_eink
