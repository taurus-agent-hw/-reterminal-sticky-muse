/*
 * Muse Native Traditional Chinese Stocks Watchlist App (v2.9.35)
 * for Seeed reTerminal Sticky (ESP32-S3, 480x800 FreeInk E-Ink).
 *
 * Features:
 *  - 3 customizable watchlist pages (4 tickers per page = 12 slots), persisted in NVS ("sticky_stk").
 *  - Customizable page tab names (long-press tab to rename via StickyKeyboard).
 *  - Long-press any stock row (>=550ms) to edit symbol; single-tap to open Stock Detail view.
 *  - Official TWSE/TPEx Chinese stock name resolution (built-in map + live TWSE MIS fallback).
 *  - Non-blocking background FreeRTOS HTTPS fetch via Yahoo Finance v8/finance/chart.
 */

#include "muse_eink_stocks.h"
#include "muse_sticky_push.h"
#include "taurus/sticky_toolbox_kbd.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

namespace muse_eink {

static const char *TAG = "muse.stocks";

static constexpr int kPages = 3;
static constexpr int kPerPage = 4;
static constexpr int kTotalSlots = kPages * kPerPage;
static constexpr int kSparkMax = 24;
static constexpr int64_t kAutoRefreshUs = 60LL * 1000000LL;
static constexpr int64_t kLongPressUs = 550000LL;
static constexpr char kNvsNs[] = "sticky_stk";

static inline bool is_pos_finite(double v)
{
    return std::isfinite(v) && v > 0.0;
}

static void copy_utf8_safe_stk(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t max_b = cap - 1;
    size_t i = 0;
    while (i < max_b && src[i] != '\0') {
        unsigned char c = (unsigned char)src[i];
        size_t clen = 1;
        if ((c & 0x80u) == 0x00u) clen = 1;
        else if ((c & 0xE0u) == 0xC0u) clen = 2;
        else if ((c & 0xF0u) == 0xE0u) clen = 3;
        else if ((c & 0xF8u) == 0xF0u) clen = 4;
        else clen = 1;
        if (i + clen > max_b) break;
        bool valid_cont = true;
        for (size_t k = 1; k < clen; ++k) {
            if (((unsigned char)src[i + k] & 0xC0u) != 0x80u) {
                valid_cont = false;
                break;
            }
        }
        if (!valid_cont) {
            ++i;
            continue;
        }
        for (size_t k = 0; k < clen; ++k) {
            dst[i + k] = src[i + k];
        }
        i += clen;
    }
    dst[i] = '\0';
}

struct DefaultTicker {
    const char *symbol;
    const char *zh_name;
};

static const char *const kPageNames[kPages] = {
    "大盤指數",
    "台股權值",
    "美股重點",
};

static const DefaultTicker kDefaults[kTotalSlots] = {
    /* Page 0 */
    {"^TWII", "加權指數"},
    {"0050.TW", "元大台灣50"},
    {"SPY", "標普500"},
    {"QQQ", "那斯達克100"},
    /* Page 1 */
    {"2330.TW", "台積電"},
    {"2317.TW", "鴻海"},
    {"2454.TW", "聯發科"},
    {"2881.TW", "富邦金"},
    /* Page 2 */
    {"NVDA", "輝達"},
    {"AAPL", "蘋果"},
    {"TSLA", "特斯拉"},
    {"MSFT", "微軟"},
};

static const DefaultTicker kKnownNames[] = {
    {"^TWII", "加權指數"},    {"^GSPC", "標普500指數"}, {"^IXIC", "那斯達克"},
    {"^DJI", "道瓊工業"},     {"^SOX", "費城半導體"},   {"0050.TW", "元大台灣50"},
    {"0052.TW", "富邦科技"},  {"0056.TW", "元大高股息"}, {"006208.TW", "富邦台50"},
    {"00713.TW", "元大高息低波"},{"00878.TW", "國泰永續高股息"},{"00919.TW", "群益台灣精選"},
    {"00929.TW", "復華台灣科技優息"},{"00940.TW", "元大台灣價值高息"},
    {"2330.TW", "台積電"},    {"2317.TW", "鴻海"},      {"2454.TW", "聯發科"},
    {"2308.TW", "台達電"},    {"2382.TW", "廣達"},      {"3231.TW", "緯創"},
    {"3008.TW", "大立光"},    {"2881.TW", "富邦金"},    {"2882.TW", "國泰金"},
    {"2884.TW", "玉山金"},    {"2886.TW", "兆豐金"},    {"2891.TW", "中信金"},
    {"2892.TW", "第一金"},    {"5880.TW", "合庫金"},    {"2885.TW", "元大金"},
    {"2603.TW", "長榮"},      {"2609.TW", "陽明"},      {"2615.TW", "萬海"},
    {"2412.TW", "中華電"},    {"3045.TW", "台灣大"},    {"4904.TW", "遠傳"},
    {"2303.TW", "聯電"},      {"3711.TW", "日月光投控"},{"2357.TW", "華碩"},
    {"2379.TW", "瑞昱"},      {"3034.TW", "聯詠"},      {"2395.TW", "研華"},
    {"2345.TW", "智邦"},      {"3661.TW", "世芯-KY"},   {"6669.TW", "緯穎"},
    {"3017.TW", "奇鋐"},      {"2360.TW", "致茂"},      {"2376.TW", "技嘉"},
    {"2301.TW", "光寶科"},    {"1216.TW", "統一"},      {"2002.TW", "中鋼"},
    {"1301.TW", "台塑"},      {"1303.TW", "南亞"},
    {"8069.TWO", "元太"},     {"6488.TWO", "環球晶"},   {"5274.TWO", "信驊"},
    {"3529.TWO", "力旺"},     {"6510.TWO", "精測"},     {"3293.TWO", "鈊象"},
    {"SPY", "標普500"},       {"QQQ", "那斯達克100"},   {"NVDA", "輝達"},
    {"AAPL", "蘋果"},         {"TSLA", "特斯拉"},       {"MSFT", "微軟"},
    {"GOOG", "Google"},       {"GOOGL", "Google"},      {"AMZN", "亞馬遜"},
    {"META", "Meta"},         {"AMD", "超微"},          {"TSM", "台積電ADR"},
    {"AVGO", "博通"},         {"INTC", "英特爾"},       {"NFLX", "網飛"},
    {"BTC-USD", "比特幣"},    {"ETH-USD", "以太幣"},    {"TWD=X", "美元/台幣"},
    {"JPY=X", "美元/日圓"},   {"GC=F", "黃金期貨"},
};

struct StockSlot {
    char symbol[16];
    char name[36];
    char currency[8];
    double price;
    double prev_close;
    double day_high;
    double day_low;
    char ext_tag[6];       /* "", "PRE", "AH" */
    bool valid;
    bool error;
    uint8_t spark[kSparkMax];
    uint8_t spark_len;
    uint8_t prev_norm;     /* 0..100 normalized prev_close baseline */
    uint8_t quote_src;     /* 0: Yahoo 5m, 1: TWSE MIS, 2: Finnhub */
};

static SemaphoreHandle_t s_mtx = nullptr;
static TaskHandle_t s_fetch_task = nullptr;
static std::atomic<bool> s_open{false};
static std::atomic<bool> s_dirty{false};
static std::atomic<bool> s_fetching{false};
static std::atomic<bool> s_fetch_req{false};
static std::atomic<uint32_t> s_pending_nvs_mask{0};
static std::atomic<int> s_page{0};
static int64_t s_last_fetch_us = 0;
static char s_status_msg[64] = "等待更新...";
static char s_last_time[16] = "--:--";
static char s_page_names[kPages][24] = {};
static StockSlot s_slots[kTotalSlots] = {};
static bool s_nvs_loaded = false;
static char s_cached_finnhub_key[72] = {};

/* Editing & detail view state */
static bool s_editing = false;
static int s_edit_slot = 0;
static char s_edit_buf[24] = "";
static int s_detail_slot = -1;

/* Press tracking for tap vs long-press */
static bool s_press_down = false;
static bool s_press_moved = false;
static int16_t s_press_x = 0;
static int16_t s_press_y = 0;
static int64_t s_press_us = 0;

static const char *lookup_known_name(const char *sym)
{
    for (const auto &k : kKnownNames) {
        if (strcasecmp(k.symbol, sym) == 0) return k.zh_name;
    }
    return nullptr;
}

static bool is_pure_tw_digits(const char *s)
{
    size_t n = strlen(s);
    if (n < 4 || n > 6) return false;
    for (size_t i = 0; i < n; ++i) {
        if (i == n - 1 && isalpha((unsigned char)s[i])) continue;
        if (!isdigit((unsigned char)s[i])) return false;
    }
    return true;
}

static void normalize_ticker(const char *in, char *out, size_t cap)
{
    char tmp[16] = {};
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < sizeof(tmp); ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == ' ') continue;
        tmp[j++] = (char)toupper(c);
    }
    tmp[j] = '\0';
    if (tmp[0] == '\0') {
        out[0] = '\0';
        return;
    }
    if (strcasecmp(tmp, "TWII") == 0 || strcasecmp(tmp, "TAIEX") == 0) {
        snprintf(out, cap, "^TWII");
    } else if (is_pure_tw_digits(tmp)) {
        snprintf(out, cap, "%.12s.TW", tmp);
    } else {
        snprintf(out, cap, "%s", tmp);
    }
}

static void init_slot_defaults(int idx)
{
    if (idx < 0 || idx >= kTotalSlots) return;
    StockSlot &st = s_slots[idx];
    memset(&st, 0, sizeof(st));
    snprintf(st.symbol, sizeof(st.symbol), "%s", kDefaults[idx].symbol);
    snprintf(st.name, sizeof(st.name), "%s", kDefaults[idx].zh_name);
}

static void load_watchlist_nvs(void)
{
    if (s_nvs_loaded) return;
    for (int p = 0; p < kPages; ++p) {
        snprintf(s_page_names[p], sizeof(s_page_names[p]), "%s", kPageNames[p]);
    }
    for (int i = 0; i < kTotalSlots; ++i) init_slot_defaults(i);

    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) == ESP_OK) {
        for (int p = 0; p < kPages; ++p) {
            char tk[8];
            snprintf(tk, sizeof(tk), "t%d", p);
            size_t tlen = sizeof(s_page_names[p]);
            char tval[24] = {};
            if (nvs_get_str(h, tk, tval, &tlen) == ESP_OK && tval[0]) {
                copy_utf8_safe_stk(s_page_names[p], sizeof(s_page_names[p]), tval);
            }
        }
        for (int i = 0; i < kTotalSlots; ++i) {
            char key[8];
            snprintf(key, sizeof(key), "s%d", i);
            char val[16] = {};
            size_t len = sizeof(val);
            if (nvs_get_str(h, key, val, &len) == ESP_OK && val[0]) {
                normalize_ticker(val, s_slots[i].symbol, sizeof(s_slots[i].symbol));
                const char *kn = lookup_known_name(s_slots[i].symbol);
                if (kn) {
                    copy_utf8_safe_stk(s_slots[i].name, sizeof(s_slots[i].name), kn);
                } else {
                    char nkey[8], nval[36] = {};
                    snprintf(nkey, sizeof(nkey), "n%d", i);
                    size_t nlen = sizeof(nval);
                    if (nvs_get_str(h, nkey, nval, &nlen) == ESP_OK && nval[0]) {
                        copy_utf8_safe_stk(s_slots[i].name, sizeof(s_slots[i].name), nval);
                    } else {
                        copy_utf8_safe_stk(s_slots[i].name, sizeof(s_slots[i].name), s_slots[i].symbol);
                    }
                }
            }
        }
        nvs_close(h);
    }
    s_nvs_loaded = true;
}

static void save_slot_nvs(int idx, const char *symbol, const char *zh_name = nullptr)
{
    if (idx < 0 || idx >= kTotalSlots) return;
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) == ESP_OK) {
        char key[8];
        snprintf(key, sizeof(key), "s%d", idx);
        nvs_set_str(h, key, symbol);
        if (zh_name && zh_name[0]) {
            char nkey[8];
            snprintf(nkey, sizeof(nkey), "n%d", idx);
            nvs_set_str(h, nkey, zh_name);
        }
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_tab_nvs(int page, const char *name)
{
    if (page < 0 || page >= kPages) return;
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) == ESP_OK) {
        char tk[8];
        snprintf(tk, sizeof(tk), "t%d", page);
        nvs_set_str(h, tk, name);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* --- HTTPS Fetchers --- */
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


static bool fetch_tw_zh_name(const char *sym, char *out, size_t cap, char *buf, size_t buf_cap)
{
    const char *dot = strchr(sym, '.');
    if (!dot) return false;
    bool is_tw = (strcasecmp(dot, ".TW") == 0);
    bool is_two = (strcasecmp(dot, ".TWO") == 0);
    if (!is_tw && !is_two) return false;

    size_t clen = (size_t)(dot - sym);
    if (clen == 0 || clen >= 12) return false;
    char code[12] = {};
    memcpy(code, sym, clen);
    code[clen] = '\0';

    char url[160];
    snprintf(url, sizeof(url),
             "https://mis.twse.com.tw/stock/api/getStockInfo.jsp?ex_ch=%s_%s.tw&json=1&delay=0",
             is_two ? "otc" : "tse", code);

    if (!buf || buf_cap == 0) return false;
    HttpBuf hb{buf, 0, buf_cap, false};
    buf[0] = '\0';
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = 4000;
    cfg.buffer_size = 2048;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = on_http_event;
    cfg.user_data = &hb;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    if (err != ESP_OK || status != 200 || hb.truncated || hb.len < 20) return false;
    cJSON *root = cJSON_ParseWithLength(hb.data, hb.len);
    if (!root) return false;
    bool found = false;
    cJSON *arr = cJSON_GetObjectItem(root, "msgArray");
    cJSON *item0 = (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0) ? cJSON_GetArrayItem(arr, 0) : nullptr;
    cJSON *jn = item0 ? cJSON_GetObjectItem(item0, "n") : nullptr;
    if (cJSON_IsString(jn) && jn->valuestring && jn->valuestring[0]) {
        copy_utf8_safe_stk(out, cap, jn->valuestring);
        found = true;
    }
    cJSON_Delete(root);
    return found;
}

/* --- Dual-Mode Real-Time Quote Helpers (TWSE MIS + Optional Finnhub API Key) --- */
static bool build_twse_ex_ch(const char *sym, char *ex_ch, size_t cap)
{
    if (!sym || !sym[0] || !ex_ch || cap < 16) return false;
    if (strcmp(sym, "^TWII") == 0) {
        snprintf(ex_ch, cap, "tse_t00.tw");
        return true;
    }
    const char *dot = strchr(sym, '.');
    if (!dot) return false;
    bool is_tw = (strcasecmp(dot, ".TW") == 0);
    bool is_two = (strcasecmp(dot, ".TWO") == 0);
    if (!is_tw && !is_two) return false;
    size_t clen = (size_t)(dot - sym);
    if (clen == 0 || clen >= 12) return false;
    char code[12] = {};
    memcpy(code, sym, clen);
    snprintf(ex_ch, cap, "%s_%s.tw", is_two ? "otc" : "tse", code);
    return true;
}

static double parse_twse_price_field(const cJSON *item, const char *key)
{
    const cJSON *j = item ? cJSON_GetObjectItem(item, key) : nullptr;
    if (!cJSON_IsString(j) || !j->valuestring || !j->valuestring[0]) return 0.0;
    if (strcmp(j->valuestring, "-") == 0) return 0.0;
    char *endp = nullptr;
    double v = strtod(j->valuestring, &endp);
    if (endp == j->valuestring || !is_pos_finite(v)) return 0.0;
    return v;
}

static double parse_twse_book_first(const cJSON *item, const char *key)
{
    const cJSON *j = item ? cJSON_GetObjectItem(item, key) : nullptr;
    if (!cJSON_IsString(j) || !j->valuestring || !j->valuestring[0]) return 0.0;
    char *endp = nullptr;
    double v = strtod(j->valuestring, &endp);
    return (endp != j->valuestring && is_pos_finite(v)) ? v : 0.0;
}

static bool fetch_twse_realtime_slot(const char *sym, StockSlot &out, char *buf, size_t buf_cap)
{
    char ex_ch[32];
    if (!build_twse_ex_ch(sym, ex_ch, sizeof(ex_ch))) return false;

    char url[160];
    snprintf(url, sizeof(url),
             "https://mis.twse.com.tw/stock/api/getStockInfo.jsp?ex_ch=%s&json=1&delay=0",
             ex_ch);

    if (!buf || buf_cap == 0) return false;
    HttpBuf hb{buf, 0, buf_cap, false};
    buf[0] = '\0';
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = 4500;
    cfg.buffer_size = 2048;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = on_http_event;
    cfg.user_data = &hb;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    if (err != ESP_OK || status != 200 || hb.truncated || hb.len < 20) return false;
    cJSON *root = cJSON_ParseWithLength(hb.data, hb.len);
    if (!root) return false;

    bool ok = false;
    cJSON *arr = cJSON_GetObjectItem(root, "msgArray");
    cJSON *it = (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0) ? cJSON_GetArrayItem(arr, 0) : nullptr;
    if (it) {
        double price = parse_twse_price_field(it, "z");
        if (price <= 0.0) price = parse_twse_price_field(it, "pz");
        if (price <= 0.0) price = parse_twse_book_first(it, "b");
        if (price <= 0.0) price = parse_twse_book_first(it, "a");
        double prev = parse_twse_price_field(it, "y");
        if (price <= 0.0 && prev > 0.0) price = prev;
        if (price > 0.0) {
            out.price = price;
            if (prev > 0.0) out.prev_close = prev;
            double hi = parse_twse_price_field(it, "h");
            double lo = parse_twse_price_field(it, "l");
            if (hi > 0.0) out.day_high = hi;
            if (lo > 0.0) out.day_low = lo;
            snprintf(out.currency, sizeof(out.currency), "TWD");
            out.ext_tag[0] = '\0';
            out.valid = true;
            out.error = false;
            const char *kn = lookup_known_name(out.symbol);
            if (kn) {
                copy_utf8_safe_stk(out.name, sizeof(out.name), kn);
            } else {
                cJSON *jn = cJSON_GetObjectItem(it, "n");
                if (cJSON_IsString(jn) && jn->valuestring && jn->valuestring[0]) {
                    copy_utf8_safe_stk(out.name, sizeof(out.name), jn->valuestring);
                }
            }
            ok = true;
        }
    }
    cJSON_Delete(root);
    return ok;
}

static bool load_finnhub_api_key(char *key_out, size_t cap)
{
    if (!key_out || cap < 8) return false;
    key_out[0] = '\0';
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) == ESP_OK) {
        size_t len = cap;
        esp_err_t e = nvs_get_str(h, "finnhub_key", key_out, &len);
        nvs_close(h);
        if (e == ESP_OK && strlen(key_out) >= 8) return true;
        key_out[0] = '\0';
    }
    FILE *fp = fopen("/storage/stock_api.txt", "r");
    if (fp) {
        char line[96] = {};
        if (fgets(line, sizeof(line), fp)) {
            char *p = line;
            if (strncmp(p, "finnhub=", 8) == 0) p += 8;
            size_t n = strlen(p);
            while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r' || p[n - 1] == ' ')) p[--n] = '\0';
            if (n >= 8 && strncmp(p, "YOUR_", 5) != 0) {
                if (cap > 0) snprintf(key_out, cap, "%.*s", (int)(cap - 1), p);
            }
        }
        fclose(fp);
    }
    return strlen(key_out) >= 8;
}

static bool fetch_finnhub_quote_slot(const char *sym, const char *api_key, StockSlot &out, char *buf, size_t buf_cap)
{
    if (!sym || !sym[0] || !api_key || !api_key[0]) return false;
    if (sym[0] == '^' || strchr(sym, '=') != nullptr || strstr(sym, ".TW") != nullptr) return false;

    if (!buf || buf_cap == 0) return false;
    char url[224];
    int ulen = snprintf(url, sizeof(url),
                        "https://finnhub.io/api/v1/quote?symbol=%s&token=%s", sym, api_key);
    if (ulen < 0 || (size_t)ulen >= sizeof(url)) return false;

    HttpBuf hb{buf, 0, buf_cap, false};
    buf[0] = '\0';
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = 4500;
    cfg.buffer_size = 1024;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = on_http_event;
    cfg.user_data = &hb;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    if (err != ESP_OK || status != 200 || hb.truncated || hb.len < 10) return false;
    cJSON *root = cJSON_ParseWithLength(hb.data, hb.len);
    if (!root) return false;

    bool ok = false;
    cJSON *jc = cJSON_GetObjectItem(root, "c");
    cJSON *jpc = cJSON_GetObjectItem(root, "pc");
    cJSON *jh = cJSON_GetObjectItem(root, "h");
    cJSON *jl = cJSON_GetObjectItem(root, "l");
    if (cJSON_IsNumber(jc) && is_pos_finite(jc->valuedouble)) {
        out.price = jc->valuedouble;
        if (cJSON_IsNumber(jpc) && is_pos_finite(jpc->valuedouble)) out.prev_close = jpc->valuedouble;
        if (cJSON_IsNumber(jh) && is_pos_finite(jh->valuedouble)) out.day_high = jh->valuedouble;
        if (cJSON_IsNumber(jl) && is_pos_finite(jl->valuedouble)) out.day_low = jl->valuedouble;
        out.valid = true;
        out.error = false;
        ok = true;
    }
    cJSON_Delete(root);
    return ok;
}

static void url_encode_symbol(const char *sym, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!sym) {
        out[0] = '\0';
        return;
    }
    size_t j = 0;
    for (size_t i = 0; sym[i] && j + 4 < cap; ++i) {
        if (sym[i] == '^') {
            out[j++] = '%'; out[j++] = '5'; out[j++] = 'E';
        } else if (sym[i] == '=') {
            out[j++] = '%'; out[j++] = '3'; out[j++] = 'D';
        } else {
            out[j++] = sym[i];
        }
    }
    out[j] = '\0';
}

static bool fetch_yahoo_once(const char *sym, StockSlot &out, char *buf, size_t buf_cap)
{
    char enc[32];
    url_encode_symbol(sym, enc, sizeof(enc));
    char url[160];
    snprintf(url, sizeof(url),
             "https://query1.finance.yahoo.com/v8/finance/chart/%s?range=1d&interval=5m", enc);

    if (!buf || buf_cap == 0) return false;
    HttpBuf hb{buf, 0, buf_cap, false};
    buf[0] = '\0';

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = 6500;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = on_http_event;
    cfg.user_data = &hb;
    cfg.user_agent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36";

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    esp_http_client_set_header(cli, "Accept", "application/json");
    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    if (err != ESP_OK || status != 200 || hb.truncated || hb.len < 32) {
        ESP_LOGW(TAG, "fetch %s failed: err=%s status=%d len=%u",
                 sym, esp_err_to_name(err), status, (unsigned)hb.len);
        return false;
    }

    cJSON *root = cJSON_ParseWithLength(hb.data, hb.len);
    if (!root) return false;

    bool ok = false;
    const cJSON *chart = cJSON_GetObjectItem(root, "chart");
    const cJSON *results = chart ? cJSON_GetObjectItem(chart, "result") : nullptr;
    const cJSON *res0 = (cJSON_IsArray(results) && cJSON_GetArraySize(results) > 0)
                            ? cJSON_GetArrayItem(results, 0) : nullptr;
    const cJSON *meta = res0 ? cJSON_GetObjectItem(res0, "meta") : nullptr;

    if (meta) {
        const cJSON *j_price = cJSON_GetObjectItem(meta, "regularMarketPrice");
        const cJSON *j_prev = cJSON_GetObjectItem(meta, "chartPreviousClose");
        if (!cJSON_IsNumber(j_prev)) j_prev = cJSON_GetObjectItem(meta, "previousClose");
        const cJSON *j_hi = cJSON_GetObjectItem(meta, "regularMarketDayHigh");
        const cJSON *j_lo = cJSON_GetObjectItem(meta, "regularMarketDayLow");
        const cJSON *j_cur = cJSON_GetObjectItem(meta, "currency");

        if (cJSON_IsNumber(j_price) && is_pos_finite(j_price->valuedouble)) {
            double price = j_price->valuedouble;
            double prev = (cJSON_IsNumber(j_prev) && is_pos_finite(j_prev->valuedouble)) ? j_prev->valuedouble : price;
            const char *tag = "";

            const cJSON *j_reg_t = cJSON_GetObjectItem(meta, "regularMarketTime");
            const cJSON *j_post_p = cJSON_GetObjectItem(meta, "postMarketPrice");
            const cJSON *j_post_t = cJSON_GetObjectItem(meta, "postMarketTime");
            const cJSON *j_pre_p = cJSON_GetObjectItem(meta, "preMarketPrice");
            const cJSON *j_pre_t = cJSON_GetObjectItem(meta, "preMarketTime");
            double reg_t = cJSON_IsNumber(j_reg_t) ? j_reg_t->valuedouble : 0.0;
            double post_t = cJSON_IsNumber(j_post_t) ? j_post_t->valuedouble : 0.0;
            double pre_t = cJSON_IsNumber(j_pre_t) ? j_pre_t->valuedouble : 0.0;

            if (cJSON_IsNumber(j_post_p) && is_pos_finite(j_post_p->valuedouble) && post_t >= reg_t && post_t > pre_t) {
                price = j_post_p->valuedouble; tag = "AH";
            } else if (cJSON_IsNumber(j_pre_p) && is_pos_finite(j_pre_p->valuedouble) && pre_t >= reg_t && pre_t > post_t) {
                price = j_pre_p->valuedouble; tag = "PRE";
            }

            out.price = price;
            out.prev_close = prev;
            out.day_high = (cJSON_IsNumber(j_hi) && is_pos_finite(j_hi->valuedouble)) ? j_hi->valuedouble : price;
            out.day_low = (cJSON_IsNumber(j_lo) && is_pos_finite(j_lo->valuedouble)) ? j_lo->valuedouble : price;
            if (cJSON_IsString(j_cur) && j_cur->valuestring) {
                size_t ci = 0;
                const char *cs = j_cur->valuestring;
                while (*cs == ' ' || *cs == '\t') ++cs;
                while (*cs && ci + 1 < sizeof(out.currency)) {
                    const unsigned char uc = static_cast<unsigned char>(*cs);
                    if (uc >= 'a' && uc <= 'z') out.currency[ci++] = static_cast<char>(uc - ('a' - 'A'));
                    else if ((uc >= 'A' && uc <= 'Z') || (uc >= '0' && uc <= '9')) out.currency[ci++] = static_cast<char>(uc);
                    else break;
                    ++cs;
                }
                out.currency[ci] = '\0';
            }
            snprintf(out.ext_tag, sizeof(out.ext_tag), "%s", tag);
            out.valid = true;
            out.error = false;

            const char *kn = lookup_known_name(out.symbol);
            char fallback_sn[36] = {};
            const cJSON *j_sn = cJSON_GetObjectItem(meta, "shortName");
            if (cJSON_IsString(j_sn) && j_sn->valuestring && j_sn->valuestring[0]) {
                copy_utf8_safe_stk(fallback_sn, sizeof(fallback_sn), j_sn->valuestring);
            }

            /* Extract sparkline close points */
            out.spark_len = 0;
            const cJSON *ind = cJSON_GetObjectItem(res0, "indicators");
            const cJSON *qarr = ind ? cJSON_GetObjectItem(ind, "quote") : nullptr;
            const cJSON *q0 = (cJSON_IsArray(qarr) && cJSON_GetArraySize(qarr) > 0)
                                  ? cJSON_GetArrayItem(qarr, 0) : nullptr;
            const cJSON *closes = q0 ? cJSON_GetObjectItem(q0, "close") : nullptr;
            if (cJSON_IsArray(closes)) {
                double *vals = static_cast<double *>(heap_caps_malloc(128 * sizeof(double), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                const bool vals_spiram = (vals != nullptr);
                if (!vals) vals = static_cast<double *>(malloc(128 * sizeof(double)));
                if (vals) {
                    int nvals = 0;
                    const cJSON *it = nullptr;
                    cJSON_ArrayForEach(it, closes) {
                        if (cJSON_IsNumber(it) && is_pos_finite(it->valuedouble) && nvals < 128) {
                            vals[nvals++] = it->valuedouble;
                        }
                    }
                    if (nvals >= 2) {
                        double mn = prev, mx = prev;
                        for (int i = 0; i < nvals; ++i) {
                            if (vals[i] < mn) mn = vals[i];
                            if (vals[i] > mx) mx = vals[i];
                        }
                        double span = mx - mn;
                        if (span < 1e-6) span = 1.0;
                        int out_n = (nvals <= kSparkMax) ? nvals : kSparkMax;
                        for (int i = 0; i < out_n; ++i) {
                            int src_i = (out_n == 1) ? 0 : (i * (nvals - 1)) / (out_n - 1);
                            double norm = (vals[src_i] - mn) / span * 100.0;
                            out.spark[i] = (uint8_t)std::clamp((int)std::lround(norm), 0, 100);
                        }
                        out.spark_len = (uint8_t)out_n;
                        double pn = (prev - mn) / span * 100.0;
                        out.prev_norm = (uint8_t)std::clamp((int)std::lround(pn), 0, 100);
                    }
                    if (vals_spiram) heap_caps_free(vals); else free(vals);
                }
            }

            cJSON_Delete(root);
            root = nullptr;

            if (kn) {
                copy_utf8_safe_stk(out.name, sizeof(out.name), kn);
            } else {
                char tw_name[36] = {};
                if (fetch_tw_zh_name(out.symbol, tw_name, sizeof(tw_name), buf, buf_cap)) {
                    copy_utf8_safe_stk(out.name, sizeof(out.name), tw_name);
                } else if (fallback_sn[0]) {
                    copy_utf8_safe_stk(out.name, sizeof(out.name), fallback_sn);
                }
            }
            ok = true;
        }
    }

    if (root) cJSON_Delete(root);
    return ok;
}

static bool wifi_connected(void)
{
    wifi_ap_record_t ap = {};
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
}

static void format_now_hhmm(char *out, size_t cap)
{
    time_t now = time(nullptr);
    struct tm ti = {};
    localtime_r(&now, &ti);
    if (ti.tm_year + 1900 >= 2024) {
        snprintf(out, cap, "%02d:%02d:%02d", ti.tm_hour, ti.tm_min, ti.tm_sec);
    } else {
        int sec = (int)(esp_timer_get_time() / 1000000LL);
        snprintf(out, cap, "%02d:%02d", (sec / 60) % 60, sec % 60);
    }
}

static void fetch_worker_task(void *)
{
    constexpr size_t kBufCap = 32768;
    constexpr size_t kFallbackCap = 16384;
    size_t alloc_cap = kBufCap;
    char *buf = static_cast<char *>(heap_caps_malloc(kBufCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf) {
        buf = static_cast<char *>(malloc(kFallbackCap));
        alloc_cap = buf ? kFallbackCap : 0;
    }
    const size_t cap = alloc_cap;

    while (true) {
        if (!s_open.load() || !s_fetch_req.exchange(false)) {
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }
        if (!buf) {
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            snprintf(s_status_msg, sizeof(s_status_msg), "記憶體不足");
            xSemaphoreGive(s_mtx);
            s_dirty.store(true);
            continue;
        }

        s_fetching.store(true);
        if (!wifi_connected()) {
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            snprintf(s_status_msg, sizeof(s_status_msg), "Wi-Fi 未連線（請先於設定連線）");
            xSemaphoreGive(s_mtx);
            s_fetching.store(false);
            s_last_fetch_us = esp_timer_get_time();
            s_dirty.store(true);
            continue;
        }

        const int pg = s_page.load();
        const int base = pg * kPerPage;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        snprintf(s_status_msg, sizeof(s_status_msg), "更新中...");
        xSemaphoreGive(s_mtx);
        s_dirty.store(true);

        int ok_cnt = 0;
        for (int i = 0; i < kPerPage; ++i) {
            if (!s_open.load() || s_page.load() != pg) break;
            StockSlot work = {};
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            work = s_slots[base + i];
            xSemaphoreGive(s_mtx);
            if (!work.symbol[0]) continue;

            bool ok = fetch_yahoo_once(work.symbol, work, buf, cap);
            if (!ok) {
                size_t slen = strlen(work.symbol);
                if (slen > 3 && slen + 1 < sizeof(work.symbol) && strcmp(work.symbol + slen - 3, ".TW") == 0) {
                    char alt[sizeof(work.symbol)];
                    snprintf(alt, sizeof(alt), "%.14sO", work.symbol);
                    ok = fetch_yahoo_once(alt, work, buf, cap);
                    if (ok) {
                        snprintf(work.symbol, sizeof(work.symbol), "%s", alt);
                        if ((base + i) < 32) s_pending_nvs_mask.fetch_or(1u << (base + i));
                    }
                }
            } else {
                if ((base + i) < 32) s_pending_nvs_mask.fetch_or(1u << (base + i));
            }
            work.quote_src = 0;
            /* Overlay real-time quote: TWSE MIS for Taiwan stocks (no-backend), or Finnhub if personal API key configured */
            bool rt_ok = fetch_twse_realtime_slot(work.symbol, work, buf, cap);
            if (rt_ok) {
                work.quote_src = 1;
            } else if (s_cached_finnhub_key[0]) {
                rt_ok = fetch_finnhub_quote_slot(work.symbol, s_cached_finnhub_key, work, buf, cap);
                if (rt_ok) work.quote_src = 2;
            }
            if (rt_ok) {
                ok = true;
                if (work.spark_len > 0 && work.day_high > work.day_low) {
                    double norm = (work.price - work.day_low) / (work.day_high - work.day_low) * 100.0;
                    if (norm < 0.0) norm = 0.0;
                    if (norm > 100.0) norm = 100.0;
                    work.spark[work.spark_len - 1] = (uint8_t)std::lround(norm);
                }
            }
            if (ok) {
                ok_cnt++;
            } else {
                work.error = true;
            }
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            if (strncmp(s_slots[base + i].symbol, work.symbol, 4) == 0) {
                s_slots[base + i] = work;
            }
            xSemaphoreGive(s_mtx);
        }

        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (ok_cnt > 0) {
            format_now_hhmm(s_last_time, sizeof(s_last_time));
        }
        if (ok_cnt == kPerPage) {
            snprintf(s_status_msg, sizeof(s_status_msg), "已更新 %s", s_last_time);
        } else if (ok_cnt > 0) {
            snprintf(s_status_msg, sizeof(s_status_msg), "部分更新 %s (%d/%d)", s_last_time, ok_cnt, kPerPage);
        } else if (s_last_time[0] && strcmp(s_last_time, "--:--") != 0) {
            snprintf(s_status_msg, sizeof(s_status_msg), "更新失敗（保留 %s 報價）", s_last_time);
        } else {
            snprintf(s_status_msg, sizeof(s_status_msg), "報價取得失敗，請稍後重試");
        }
        xSemaphoreGive(s_mtx);
        s_last_fetch_us = esp_timer_get_time();
        s_fetching.store(false);
        s_dirty.store(true);
    }
}

static void ensure_worker(void)
{
    if (!s_mtx) s_mtx = xSemaphoreCreateMutex();
    if (!s_fetch_task) {
        xTaskCreatePinnedToCore(fetch_worker_task, "stk_fetch", 12288, nullptr, 3, &s_fetch_task, 1);
    }
}

static void format_price(double p, char *out, size_t cap)
{
    if (p >= 1000.0) snprintf(out, cap, "%.1f", p);
    else if (p >= 10.0) snprintf(out, cap, "%.2f", p);
    else snprintf(out, cap, "%.3f", p);
}

static void format_diff(double p, double prev, const char *ext, char *out, size_t cap, bool &up, bool &dn)
{
    double diff = p - prev;
    double pct = (prev > 1e-6) ? (diff / prev * 100.0) : 0.0;
    up = (diff > 0.0005);
    dn = (diff < -0.0005);
    const char *sign = up ? "+" : "";
    if (ext && ext[0]) {
        snprintf(out, cap, "%s%.2f (%s%.2f%%) %s", sign, diff, sign, pct, ext);
    } else {
        snprintf(out, cap, "%s%.2f (%s%.2f%%)", sign, diff, sign, pct);
    }
}

static void draw_sparkline(const Rect &box, const StockSlot &st)
{
    if (st.spark_len < 2 || box.width < 20 || box.height < 16) return;
    auto *t = target();
    Paint ink = Paint::solid(Color::Black);

    int base_y = box.y + box.height - 2 - (st.prev_norm * (box.height - 4)) / 100;
    for (int x = box.x; x < box.x + box.width; x += 6) {
        t->fill(Rect{(int16_t)x, (int16_t)base_y, 3, 1}, ink);
    }

    int prev_x = box.x;
    int prev_y = box.y + box.height - 2 - (st.spark[0] * (box.height - 4)) / 100;
    for (int i = 1; i < st.spark_len; ++i) {
        int nx = box.x + (i * (box.width - 1)) / (st.spark_len - 1);
        int ny = box.y + box.height - 2 - (st.spark[i] * (box.height - 4)) / 100;
        t->line(freeink::ui::Point{(int16_t)prev_x, (int16_t)prev_y},
                freeink::ui::Point{(int16_t)nx, (int16_t)ny}, 2, ink);
        prev_x = nx;
        prev_y = ny;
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
    t->line(freeink::ui::Point{(int16_t)(cx + r - 2), (int16_t)(cy - 9)},
            freeink::ui::Point{(int16_t)(cx + r + 1), (int16_t)(cy - 2)}, 2, ink);
    t->line(freeink::ui::Point{(int16_t)(cx + r + 1), (int16_t)(cy - 2)},
            freeink::ui::Point{(int16_t)(cx + r - 7), (int16_t)(cy - 2)}, 2, ink);
}

static constexpr int kHeaderH = 66;
static constexpr int kTabY = 66;
static constexpr int kTabH = 54;
static constexpr int kListTop = 154;

static Rect card_rect(int idx, int W, int H)
{
    const int bot_y = H - 16;
    const bool land = (W >= 600);
    if (land) {
        const int cw = W / 2;
        const int ch = (bot_y - kListTop) / 2;
        int col = idx % 2, row = idx / 2;
        return Rect{(int16_t)(col * cw), (int16_t)(kListTop + row * ch), (int16_t)cw, (int16_t)ch};
    } else {
        const int ch = (bot_y - kListTop) / kPerPage;
        return Rect{0, (int16_t)(kListTop + idx * ch), (int16_t)W, (int16_t)ch};
    }
}

static void on_stock_symbol_confirmed(const char *text, void *ctx)
{
    int slot = (int)(intptr_t)ctx;
    s_editing = false;
    char norm[16] = {};
    normalize_ticker(text ? text : "", norm, sizeof(norm));
    if (norm[0] && slot >= 0 && slot < kTotalSlots) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        StockSlot &st = s_slots[slot];
        memset(&st, 0, sizeof(st));
        snprintf(st.symbol, sizeof(st.symbol), "%.15s", norm);
        const char *kn = lookup_known_name(norm);
        copy_utf8_safe_stk(st.name, sizeof(st.name), kn ? kn : norm);
        xSemaphoreGive(s_mtx);
        save_slot_nvs(slot, norm, kn);
        s_fetch_req.store(true);
    }
    request_draw();
}

static void on_tab_name_confirmed(const char *text, void *ctx)
{
    int pg = (int)(intptr_t)ctx;
    s_editing = false;
    if (text && text[0] && pg >= 0 && pg < kPages) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        copy_utf8_safe_stk(s_page_names[pg], sizeof(s_page_names[pg]), text);
        xSemaphoreGive(s_mtx);
        save_tab_nvs(pg, s_page_names[pg]);
    }
    request_draw();
}

static void open_symbol_editor(int slot)
{
    s_edit_slot = slot;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    snprintf(s_edit_buf, sizeof(s_edit_buf), "%.15s", s_slots[slot].symbol);
    xSemaphoreGive(s_mtx);
    static const char *const kStockChips[6] = {".TW", ".TWO", "^", "2330", "0050", "NVDA"};
    s_editing = true;
    toolbox_kbd::modal().open("修改自選股代號", s_edit_buf, 15,
                              sticky_keyboard::Layer::English,
                              kStockChips, 6,
                              on_stock_symbol_confirmed, (void *)(intptr_t)slot);
}

void stocks_open(void)
{
    load_watchlist_nvs();
    if (!load_finnhub_api_key(s_cached_finnhub_key, sizeof(s_cached_finnhub_key))) {
        s_cached_finnhub_key[0] = '\0';
    }
    ensure_worker();
    s_editing = false;
    s_detail_slot = -1;
    s_press_down = false;
    s_open.store(true);
    s_dirty.store(false);
    s_fetch_req.store(true);
    navigation_changed();
    request_draw();
}

void stocks_close(void)
{
    if (toolbox_kbd::modal().isOpen()) toolbox_kbd::modal().close(true);
    s_editing = false;
    s_detail_slot = -1;
    s_open.store(false);
    navigation_changed();
    request_draw();
}

bool stocks_is_open(void)
{
    return s_open.load();
}

struct StockDetailLayout {
    bool landscape;
    int split_x;
    int by;
    int sym_y;
    int badge_x;
    int badge_y;
    int price_y;
    int diff_y;
    int rule1_y;
    int stats_y1;
    int stats_y2;
    int rule2_y;
    int chart_lbl_x;
    int chart_lbl_y;
    Rect spark;
};

static StockDetailLayout compute_stock_detail_layout(int W, int H)
{
    StockDetailLayout L{};
    L.landscape = (W > H);
    L.by = H - 72;
    if (L.landscape) {
        L.split_x = (W * 46) / 100;
        L.sym_y = kHeaderH + 14;
        L.badge_x = W - 24;
        L.badge_y = kHeaderH + 16;
        L.price_y = kHeaderH + 54;
        L.diff_y = kHeaderH + 150;
        L.rule1_y = kHeaderH + 194;
        L.stats_y1 = kHeaderH + 210;
        L.stats_y2 = kHeaderH + 244;
        L.rule2_y = kHeaderH + 280;
        L.chart_lbl_x = L.split_x + 20;
        L.chart_lbl_y = kHeaderH + 16;
        int sx = L.split_x + 20;
        int sy = kHeaderH + 46;
        int sw = std::max(40, W - sx - 24);
        int sh = std::max(40, (L.by - 24) - sy);
        L.spark = Rect{(int16_t)sx, (int16_t)sy, (int16_t)sw, (int16_t)sh};
    } else {
        L.split_x = W;
        L.sym_y = kHeaderH + 20;
        L.badge_x = W - 24;
        L.badge_y = kHeaderH + 26;
        L.price_y = kHeaderH + 66;
        L.diff_y = kHeaderH + 170;
        L.rule1_y = kHeaderH + 216;
        L.stats_y1 = kHeaderH + 234;
        L.stats_y2 = -1;
        L.rule2_y = kHeaderH + 272;
        L.chart_lbl_x = 24;
        L.chart_lbl_y = kHeaderH + 286;
        int sy = kHeaderH + 318;
        int sh = std::max(40, H - (kHeaderH + 410));
        L.spark = Rect{24, (int16_t)sy, (int16_t)std::max(40, W - 48), (int16_t)sh};
    }
    return L;
}

static void draw_detail_screen(void)
{
    auto *t = target();
    const int W = g_w, H = g_h;
    const StockDetailLayout L = compute_stock_detail_layout(W, H);
    Paint ink = Paint::solid(Color::Black);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    StockSlot st{};
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_detail_slot >= 0 && s_detail_slot < kTotalSlots) st = s_slots[s_detail_slot];
    xSemaphoreGive(s_mtx);

    toolbox_kbd::draw_vec_back(t, 16, kHeaderH / 2, Color::Black);
    const char *hdr_title = st.name[0] ? st.name : st.symbol;
    FontId hdr_font = (text_width(FONT_M28, hdr_title) > W - 220) ? FONT_M20 : FONT_M28;
    draw_text_centered(W / 2, (hdr_font == FONT_M28) ? 16 : 21, hdr_font, hdr_title);
    toolbox_kbd::draw_vec_edit(t, W - 36, kHeaderH / 2, Color::Black);
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, ink);

    draw_text(24, L.sym_y, FONT_M28, st.symbol);
    {
        const char *src_tag = (st.quote_src == 1) ? "TWSE即時" :
                              (st.quote_src == 2) ? "Finnhub即時" : "Yahoo 5m";
        char badge[32];
        if (st.currency[0] && st.valid) {
            snprintf(badge, sizeof(badge), "%s  %s", st.currency, src_tag);
        } else if (st.valid) {
            snprintf(badge, sizeof(badge), "%s", src_tag);
        } else {
            snprintf(badge, sizeof(badge), "%s", st.currency);
        }
        if (badge[0]) {
            int cw = text_width(FONT_M16, badge);
            draw_text(L.badge_x - cw, L.badge_y, FONT_M16, badge);
        }
    }

    if (st.valid) {
        if (L.landscape) {
            t->fill(Rect{(int16_t)L.split_x, (int16_t)(kHeaderH + 12), 1, (int16_t)(L.by - 22 - (kHeaderH + 12))}, ink);
        }
        char pstr[24], dstr[48];
        bool is_up = false, is_dn = false;
        format_price(st.price, pstr, sizeof(pstr));
        format_diff(st.price, st.prev_close, st.ext_tag, dstr, sizeof(dstr), is_up, is_dn);
        draw_text(24, L.price_y, FONT_M84, pstr);
        char dline[56];
        snprintf(dline, sizeof(dline), "%s%s", is_up ? "▲ " : (is_dn ? "▼ " : ""), dstr);
        draw_text(24, L.diff_y, FONT_M28, dline);

        const int rule_w = L.landscape ? (L.split_x - 36) : (W - 40);
        t->fill(Rect{20, (int16_t)L.rule1_y, (int16_t)rule_w, 1}, ink);
        char prev_s[24], hi_s[24], lo_s[24];
        format_price(st.prev_close, prev_s, sizeof(prev_s));
        format_price(st.day_high, hi_s, sizeof(hi_s));
        format_price(st.day_low, lo_s, sizeof(lo_s));
        if (L.landscape) {
            char row1[64], row2[96];
            snprintf(row1, sizeof(row1), "昨收 %s", prev_s);
            snprintf(row2, sizeof(row2), "最高 %s   最低 %s", hi_s, lo_s);
            draw_text(24, L.stats_y1, FONT_M20, row1);
            draw_text(24, L.stats_y2, FONT_M20, row2);
            t->fill(Rect{20, (int16_t)L.rule2_y, (int16_t)rule_w, 1}, ink);
        } else {
            char row1[128];
            snprintf(row1, sizeof(row1), "昨收 %s    最高 %s    最低 %s", prev_s, hi_s, lo_s);
            draw_text(24, L.stats_y1, FONT_M20, row1);
            t->fill(Rect{20, (int16_t)L.rule2_y, (int16_t)rule_w, 1}, ink);
        }

        if (st.spark_len >= 2) {
            draw_text(L.chart_lbl_x, L.chart_lbl_y, FONT_M16, "當日走勢");
            draw_sparkline(L.spark, st);
        }
    } else {
        draw_text_centered(W / 2, H / 2 - 20, FONT_M28, st.error ? "尚無報價資料" : "載入報價中...");
    }

    const int by = L.by;
    t->fill(Rect{0, (int16_t)(by - 12), (int16_t)W, 1}, ink);
    t->fill(Rect{(int16_t)(W / 2), (int16_t)(by - 12), 1, 84}, ink);
    draw_text_centered(W / 4, by + 12, FONT_M20, s_fetching.load() ? "更新中..." : "立即更新");
    draw_text_centered(W * 3 / 4, by + 12, FONT_M20, "修改代號");
}

void stocks_screen(Screen &screen)
{
    (void)screen;
    if (toolbox_kbd::modal().isOpen()) {
        toolbox_kbd::modal().draw(target(), g_w, g_h);
        return;
    }
    if (s_editing && !toolbox_kbd::modal().isOpen()) {
        s_editing = false;
    }
    if (s_detail_slot >= 0) {
        draw_detail_screen();
        return;
    }

    auto *t = target();
    const int W = g_w, H = g_h;
    Paint ink = Paint::solid(Color::Black);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    /* Frameless Header */
    toolbox_kbd::draw_vec_back(t, 16, kHeaderH / 2, Color::Black);
    draw_text_centered(W / 2, 16, FONT_M28, "股市");
    if (s_fetching.load()) {
        draw_text(W - 56, 20, FONT_M20, "...");
    } else {
        draw_vec_refresh(t, W - 36, kHeaderH / 2, 11);
    }
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, ink);

    /* Frameless 3-Tab Bar with 4px active underline */
    const int pg = s_page.load();
    const int tw = W / kPages;
    char tab_copy[kPages][24];
    char status_copy[128];
    StockSlot page_slots[kPerPage];
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    for (int i = 0; i < kPages; ++i) {
        copy_utf8_safe_stk(tab_copy[i], sizeof(tab_copy[i]), s_page_names[i]);
    }
    snprintf(status_copy, sizeof(status_copy), "%s  單點詳情/長按編輯", s_status_msg);
    for (int i = 0; i < kPerPage; ++i) page_slots[i] = s_slots[pg * kPerPage + i];
    xSemaphoreGive(s_mtx);

    for (int i = 0; i < kPages; ++i) {
        const int x0 = i * tw;
        draw_text_centered(x0 + tw / 2, kTabY + 14, FONT_M20, tab_copy[i]);
        if (i == pg) {
            t->fill(Rect{(int16_t)(x0 + 22), (int16_t)(kTabY + kTabH - 4), (int16_t)(tw - 44), 4}, ink);
        }
    }
    t->fill(Rect{0, (int16_t)(kTabY + kTabH), (int16_t)W, 1}, ink);

    draw_text(18, kTabY + kTabH + 9, FONT_M16, status_copy);
    {
        bool has_twse = false, has_finn = false, has_yah = false;
        for (int i = 0; i < kPerPage; ++i) {
            if (!page_slots[i].valid) continue;
            if (page_slots[i].quote_src == 1) has_twse = true;
            else if (page_slots[i].quote_src == 2) has_finn = true;
            else has_yah = true;
        }
        const char *pg_src = (has_twse && has_finn) ? "TWSE+Finnhub即時" :
                             has_twse ? "TWSE即時" :
                             has_finn ? "Finnhub即時" :
                             has_yah ? "Yahoo 5m" : "";
        if (pg_src[0]) {
            int sw = text_width(FONT_M16, pg_src);
            draw_text(W - 18 - sw, kTabY + kTabH + 9, FONT_M16, pg_src);
        }
    }
    t->fill(Rect{0, (int16_t)kListTop, (int16_t)W, 1}, ink);

    const bool land = (W >= 600);
    if (land) {
        t->fill(Rect{(int16_t)(W / 2), (int16_t)kListTop, 1, (int16_t)(H - kListTop - 16)}, ink);
    }

    for (int i = 0; i < kPerPage; ++i) {
        const Rect c = card_rect(i, W, H);
        const StockSlot &st = page_slots[i];

        if (!land && i > 0) {
            t->fill(Rect{18, c.y, (int16_t)(W - 36), 1}, ink);
        } else if (land && i >= 2) {
            t->fill(Rect{18, c.y, (int16_t)(W - 36), 1}, ink);
        }

        draw_text(c.x + 20, c.y + 14, FONT_M28, st.symbol);
        draw_text(c.x + 20, c.y + 52, FONT_M20, st.name);

        if (st.valid) {
            char pstr[24], dstr[48];
            bool is_up = false, is_dn = false;
            format_price(st.price, pstr, sizeof(pstr));
            format_diff(st.price, st.prev_close, st.ext_tag, dstr, sizeof(dstr), is_up, is_dn);

            int pw = text_width(FONT_M28, pstr);
            draw_text(c.x + c.width - 20 - pw, c.y + 14, FONT_M28, pstr);

            char dline[56];
            snprintf(dline, sizeof(dline), "%s%s", is_up ? "▲ " : (is_dn ? "▼ " : ""), dstr);
            int dw = text_width(FONT_M20, dline);
            draw_text(c.x + c.width - 20 - dw, c.y + 52, FONT_M20, dline);

            if (c.height >= 120 && st.spark_len >= 2) {
                Rect sp{(int16_t)(c.x + 20), (int16_t)(c.y + 88),
                        (int16_t)(c.width - 40), (int16_t)(c.height - 102)};
                draw_sparkline(sp, st);
            }
        } else if (st.error) {
            const char *em = "無報價（長按改代號）";
            int ew = text_width(FONT_M16, em);
            draw_text(c.x + c.width - 20 - ew, c.y + 28, FONT_M16, em);
        } else {
            const char *lm = "載入中...";
            int lw = text_width(FONT_M20, lm);
            draw_text(c.x + c.width - 20 - lw, c.y + 28, FONT_M20, lm);
        }
    }
}

bool stocks_touch(int16_t x, int16_t y, bool down, bool is_move, int64_t now_us)
{
    if (toolbox_kbd::modal().isOpen()) {
        bool r = toolbox_kbd::modal().touch(x, y, down, is_move, now_us);
        if (!toolbox_kbd::modal().isOpen()) s_editing = false;
        return r;
    }

    if (down && !is_move) {
        s_press_down = true;
        s_press_moved = false;
        s_press_x = x;
        s_press_y = y;
        s_press_us = now_us;
        return true;
    }
    if (is_move) {
        if (s_press_down && (abs(x - s_press_x) > 24 || abs(y - s_press_y) > 24)) {
            s_press_moved = true;
        }
        return true;
    }
    if (down || !s_press_down) return true;

    s_press_down = false;
    if (s_press_moved) return true;

    const bool is_long = (now_us - s_press_us >= kLongPressUs);
    const int W = g_w, H = g_h;

    /* Detail view touch handling */
    if (s_detail_slot >= 0) {
        if (toolbox_kbd::hit_header_back(x, y, kHeaderH)) {
            s_detail_slot = -1;
            request_draw();
            return true;
        }
        if (y <= kHeaderH && x >= W - 110) {
            int sl = s_detail_slot;
            s_detail_slot = -1;
            open_symbol_editor(sl);
            return true;
        }
        if (y >= H - 84) {
            if (x < W / 2) {
                if (!s_fetching.load()) s_fetch_req.store(true);
                request_draw();
            } else {
                int sl = s_detail_slot;
                s_detail_slot = -1;
                open_symbol_editor(sl);
            }
            return true;
        }
        return true;
    }

    if (toolbox_kbd::hit_header_back(x, y, kHeaderH)) {
        stocks_close();
        return true;
    }
    if (y <= kHeaderH && x >= W - 110) {
        if (!s_fetching.load()) {
            s_fetch_req.store(true);
            request_draw();
        }
        return true;
    }

    if (y >= kTabY && y <= kTabY + kTabH) {
        int i = std::clamp((x * kPages) / std::max(W, 1), 0, kPages - 1);
        if (i >= 0 && i < kPages) {
            if (is_long) {
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                copy_utf8_safe_stk(s_edit_buf, sizeof(s_edit_buf), s_page_names[i]);
                xSemaphoreGive(s_mtx);
                static const char *const kTabChips[6] = {"台股", "美股", "ETF", "半導體", "金融", "自選"};
                s_editing = true;
                toolbox_kbd::modal().open("修改分頁標籤名稱", s_edit_buf, 16,
                                          sticky_keyboard::Layer::Zhuyin,
                                          kTabChips, 6,
                                          on_tab_name_confirmed, (void *)(intptr_t)i);
            } else if (s_page.load() != i) {
                s_page.store(i);
                s_fetch_req.store(true);
                request_draw();
            }
        }
        return true;
    }

    for (int i = 0; i < kPerPage; ++i) {
        const Rect c = card_rect(i, W, H);
        if (x >= c.x && x <= c.x + c.width && y >= c.y && y <= c.y + c.height) {
            int slot = s_page.load() * kPerPage + i;
            if (is_long) {
                open_symbol_editor(slot);
            } else {
                s_detail_slot = slot;
                request_draw();
            }
            return true;
        }
    }

    return true;
}

bool stocks_tick(void)
{
    if (uint32_t mask = s_pending_nvs_mask.exchange(0)) {
        for (int i = 0; i < kTotalSlots && i < 32; ++i) {
            if (mask & (1u << i)) {
                char sym[16] = {}, nm[32] = {};
                if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
                    strlcpy(sym, s_slots[i].symbol, sizeof(sym));
                    strlcpy(nm, s_slots[i].name, sizeof(nm));
                    xSemaphoreGive(s_mtx);
                }
                if (sym[0]) save_slot_nvs(i, sym, nm);
            }
        }
    }
    if (!s_open.load()) return false;
    if (!s_editing && !s_fetching.load()) {
        const int64_t now_us = esp_timer_get_time();
        static int64_t s_cold_retry_us = 0;
        if (s_last_fetch_us == 0) {
            if (wifi_connected() && (s_cold_retry_us == 0 || now_us - s_cold_retry_us >= kAutoRefreshUs)) {
                s_cold_retry_us = now_us;
                s_fetch_req.store(true);
            }
        } else if (now_us - s_last_fetch_us >= kAutoRefreshUs) {
            s_fetch_req.store(true);
        }
    }
    if (s_dirty.exchange(false)) return true;
    return false;
}

}  // namespace muse_eink

extern "C" cJSON *muse_eink_stocks_ls_json(void)
{
    using namespace muse_eink;
    load_watchlist_nvs();
    cJSON *out = cJSON_CreateObject();
    if (!out) return nullptr;
    cJSON_AddBoolToObject(out, "ok", true);
    cJSON *cols = cJSON_CreateArray();
    cJSON_AddItemToArray(cols, cJSON_CreateString("i"));
    cJSON_AddItemToArray(cols, cJSON_CreateString("s"));
    cJSON_AddItemToArray(cols, cJSON_CreateString("n"));
    cJSON_AddItemToObject(out, "c", cols);
    cJSON *rows = cJSON_CreateArray();
    for (int i = 0; i < kTotalSlots; ++i) {
        cJSON *jr = cJSON_CreateArray();
        cJSON_AddItemToArray(jr, cJSON_CreateNumber(i));
        cJSON_AddItemToArray(jr, cJSON_CreateString(s_slots[i].symbol));
        cJSON_AddItemToArray(jr, cJSON_CreateString(s_slots[i].name));
        cJSON_AddItemToArray(rows, jr);
    }
    cJSON_AddItemToObject(out, "r", rows);
    return out;
}

extern "C" cJSON *muse_eink_stocks_patch_json(cJSON *params, const char **err_code, const char **err_msg)
{
    using namespace muse_eink;
    if (!s_mtx) s_mtx = xSemaphoreCreateMutex();
    bool _stk_locked = (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE);
    struct StkGuard { bool l; ~StkGuard() { if (l && s_mtx) xSemaphoreGive(s_mtx); } } _guard{_stk_locked};
    if (!params) {
        if (err_code) *err_code = "missing_param";
        if (err_msg) *err_msg = "params required";
        return nullptr;
    }
    cJSON *id_j = cJSON_GetObjectItem(params, "id");
    if (!cJSON_IsNumber(id_j)) id_j = cJSON_GetObjectItem(params, "slot");
    if (!cJSON_IsNumber(id_j) || id_j->valueint < 0 || id_j->valueint >= kTotalSlots) {
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "id out of range";
        return nullptr;
    }
    const int idx = id_j->valueint;
    cJSON *op_j = cJSON_GetObjectItem(params, "op");
    const char *op = (cJSON_IsString(op_j) && op_j->valuestring) ? op_j->valuestring : "set";
    load_watchlist_nvs();

    if (strcmp(op, "set") == 0) {
        cJSON *sj = cJSON_GetObjectItem(params, "s");
        if (!cJSON_IsString(sj)) sj = cJSON_GetObjectItem(params, "symbol");
        if (!cJSON_IsString(sj) || !sj->valuestring || !sj->valuestring[0]) {
            if (err_code) *err_code = "missing_param";
            if (err_msg) *err_msg = "s (symbol) required";
            return nullptr;
        }
        char norm[16] = {};
        normalize_ticker(sj->valuestring, norm, sizeof(norm));
        cJSON *nj = cJSON_GetObjectItem(params, "n");
        if (!cJSON_IsString(nj)) nj = cJSON_GetObjectItem(params, "name");
        const char *zh = (cJSON_IsString(nj) && nj->valuestring && nj->valuestring[0]) ? nj->valuestring : lookup_known_name(norm);
        if (!zh) zh = norm;
        copy_utf8_safe_stk(s_slots[idx].symbol, sizeof(s_slots[idx].symbol), norm);
        copy_utf8_safe_stk(s_slots[idx].name, sizeof(s_slots[idx].name), zh);
        s_slots[idx].valid = false;
        s_slots[idx].error = false;
        save_slot_nvs(idx, norm, zh);
        s_fetch_req.store(true);
        s_dirty.store(true);
    } else if (strcmp(op, "clr") == 0 || strcmp(op, "del") == 0) {
        init_slot_defaults(idx);
        save_slot_nvs(idx, s_slots[idx].symbol, s_slots[idx].name);
        s_fetch_req.store(true);
        s_dirty.store(true);
    } else {
        if (err_code) *err_code = "invalid_param";
        if (err_msg) *err_msg = "op must be set|clr|del";
        return nullptr;
    }

    cJSON *out = cJSON_CreateObject();
    if (!out) return nullptr;
    cJSON_AddBoolToObject(out, "ok", true);
    cJSON_AddNumberToObject(out, "i", idx);
    cJSON_AddStringToObject(out, "s", s_slots[idx].symbol);
    cJSON_AddStringToObject(out, "n", s_slots[idx].name);
    return out;
}
