/*
 * Muse Native Traditional Chinese Stocks Watchlist App (v2.9.35)
 * for Seeed reTerminal Sticky (ESP32-S3, 480x800 FreeInk E-Ink).
 *
 * Features:
 *  - 3 customizable watchlist pages (up to 20 tickers total, 4 per screen with subpage nav), persisted in NVS ("sticky_stk").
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
#include "muse_http_util.h"
#include "muse_eink_util.h"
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
static constexpr int kMaxStocks = 20;
static constexpr int kTotalSlots = kMaxStocks;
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
    muse_eink_util::copy_utf8_safe_strict(dst, cap, src);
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

static const DefaultTicker kKnownNames[] = {
    {"^TWII", "加權指數"},    {"^GSPC", "標普500指數"}, {"^IXIC", "那斯達克"},
    {"^DJI", "道瓊工業"},     {"^SOX", "費城半導體"},   {"0050.TW", "元大台灣50"},
    {"0052.TW", "富邦科技"},  {"0056.TW", "元大高股息"}, {"006208.TW", "富邦台50"},
    {"00631L.TW", "元大台灣50正2"}, {"00981A.TW", "主動統一台股增長"},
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
    uint16_t id;           /* Monotonic unique item ID (>= 1) */
    uint8_t tab;           /* 0: 大盤, 1: 台股, 2: 美股 */
    int16_t order;         /* Sort order ascending */
    bool visible;          /* Show on e-ink screen */
    char note[48];         /* UTF-8 user note */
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

static portMUX_TYPE s_stk_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_mtx = nullptr;
static std::atomic<TaskHandle_t> s_fetch_task{nullptr};
static std::atomic<bool> s_open{false};
static std::atomic<bool> s_dirty{false};
static std::atomic<bool> s_fetching{false};
static std::atomic<bool> s_fetch_req{false};
static std::atomic<uint32_t> s_pending_nvs_mask{0};
static std::atomic<int> s_page{0};
static std::atomic<int> s_subpage{0};
static std::atomic<int64_t> s_last_fetch_us{0};
static char s_status_msg[64] = "等待更新...";
static char s_last_time[16] = "--:--";
static char s_page_names[kPages][24] = {};
static StockSlot s_slots[kMaxStocks] = {};
static int s_item_count = 0;
static uint16_t s_next_id = 1;
static bool s_nvs_loaded = false;
static char s_cached_finnhub_key[100] = {};

/* Editing & detail view state */
static bool s_editing = false;
static char s_edit_buf[24] = "";
static std::atomic<uint16_t> s_detail_id{0};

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
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!in) return;
    char tmp[16] = {};
    size_t j = 0;
    for (size_t i = 0; in[i]; ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        char u = (char)toupper(c);
        bool allowed = (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') ||
                       u == '.' || u == '-' || u == '^' || u == '=';
        if (!allowed || j + 1 >= sizeof(tmp)) {
            return; /* reject URL-unsafe or overlong tickers */
        }
        tmp[j++] = u;
    }
    tmp[j] = '\0';
    if (tmp[0] == '\0' || strstr(tmp, "..") != nullptr) {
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

static void reset_quote_fields(StockSlot &st)
{
    st.currency[0] = '\0';
    st.price = 0.0;
    st.prev_close = 0.0;
    st.day_high = 0.0;
    st.day_low = 0.0;
    st.ext_tag[0] = '\0';
    st.valid = false;
    st.error = false;
    st.spark_len = 0;
    st.prev_norm = 0;
    st.quote_src = 0;
}

static int find_item_idx_by_id(uint16_t id)
{
    for (int i = 0; i < s_item_count; ++i) {
        if (s_slots[i].id == id) return i;
    }
    return -1;
}

static int find_item_idx_by_symbol(const char *norm_sym)
{
    if (!norm_sym || !norm_sym[0]) return -1;
    for (int i = 0; i < s_item_count; ++i) {
        if (strcmp(s_slots[i].symbol, norm_sym) == 0) return i;
    }
    return -1;
}

static int collect_tab_visible_indices(int tab, int *out, int max_out)
{
    int n = 0;
    for (int i = 0; i < s_item_count && n < max_out; ++i) {
        if ((int)s_slots[i].tab == tab && s_slots[i].visible) {
            out[n++] = i;
        }
    }
    for (int i = 1; i < n; ++i) {
        int key = out[i];
        int j = i - 1;
        while (j >= 0 && (s_slots[out[j]].order > s_slots[key].order ||
               (s_slots[out[j]].order == s_slots[key].order && s_slots[out[j]].id > s_slots[key].id))) {
            out[j + 1] = out[j];
            --j;
        }
        out[j + 1] = key;
    }
    return n;
}

static int parse_tab_param(cJSON *tj, int default_tab)
{
    if (!tj) return default_tab;
    if (cJSON_IsNumber(tj)) {
        int v = tj->valueint;
        return (v >= 0 && v < kPages) ? v : -1;
    }
    if (cJSON_IsString(tj) && tj->valuestring && tj->valuestring[0]) {
        const char *ts = tj->valuestring;
        for (int p = 0; p < kPages; ++p) {
            if (strcmp(ts, s_page_names[p]) == 0 || strcmp(ts, kPageNames[p]) == 0) return p;
        }
        if (strcmp(ts, "index") == 0 || strcmp(ts, "market") == 0 || strcmp(ts, "0") == 0) return 0;
        if (strcmp(ts, "tw") == 0 || strcmp(ts, "TW") == 0 || strcmp(ts, "1") == 0) return 1;
        if (strcmp(ts, "us") == 0 || strcmp(ts, "US") == 0 || strcmp(ts, "2") == 0) return 2;
        return -1;
    }
    return -1;
}

static void save_watchlist_nvs_v2(void)
{
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return;
    for (int i = 0; i < s_item_count; ++i) {
        const StockSlot &st = s_slots[i];
        cJSON *row = cJSON_CreateArray();
        if (!row) continue;
        cJSON_AddItemToArray(row, cJSON_CreateNumber(st.id));
        cJSON_AddItemToArray(row, cJSON_CreateString(st.symbol));
        cJSON_AddItemToArray(row, cJSON_CreateString(st.name));
        cJSON_AddItemToArray(row, cJSON_CreateNumber(st.tab));
        cJSON_AddItemToArray(row, cJSON_CreateNumber(st.order));
        cJSON_AddItemToArray(row, cJSON_CreateBool(st.visible));
        cJSON_AddItemToArray(row, cJSON_CreateString(st.note));
        cJSON_AddItemToArray(arr, row);
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!json) return;

    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_str(h, "v2_items", json) == ESP_OK) {
            nvs_set_u16(h, "next_id", s_next_id);
            nvs_commit(h);
        }
        nvs_close(h);
    }
    cJSON_free(json);
}

static void load_watchlist_nvs(void)
{
    if (s_nvs_loaded) return;
    for (int p = 0; p < kPages; ++p) {
        snprintf(s_page_names[p], sizeof(s_page_names[p]), "%s", kPageNames[p]);
    }
    s_item_count = 0;
    s_next_id = 1;
    memset(s_slots, 0, sizeof(s_slots));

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
        uint16_t nid = 1;
        if (nvs_get_u16(h, "next_id", &nid) == ESP_OK && nid >= 1) {
            s_next_id = nid;
        }
        size_t jlen = 0;
        if (nvs_get_str(h, "v2_items", nullptr, &jlen) == ESP_OK && jlen > 1 && jlen < 3900) {
            char *jbuf = (char *)malloc(jlen + 1);
            if (jbuf) {
                if (nvs_get_str(h, "v2_items", jbuf, &jlen) == ESP_OK) {
                    jbuf[jlen] = '\0';
                    cJSON *arr = cJSON_Parse(jbuf);
                    if (cJSON_IsArray(arr)) {
                        int n = cJSON_GetArraySize(arr);
                        for (int i = 0; i < n && s_item_count < kMaxStocks; ++i) {
                            cJSON *row = cJSON_GetArrayItem(arr, i);
                            if (!cJSON_IsArray(row) || cJSON_GetArraySize(row) < 6) continue;
                            cJSON *id_j = cJSON_GetArrayItem(row, 0);
                            cJSON *sym_j = cJSON_GetArrayItem(row, 1);
                            cJSON *nm_j = cJSON_GetArrayItem(row, 2);
                            cJSON *tab_j = cJSON_GetArrayItem(row, 3);
                            cJSON *ord_j = cJSON_GetArrayItem(row, 4);
                            cJSON *vis_j = cJSON_GetArrayItem(row, 5);
                            cJSON *note_j = (cJSON_GetArraySize(row) >= 7) ? cJSON_GetArrayItem(row, 6) : nullptr;
                            if (!cJSON_IsString(sym_j) || !sym_j->valuestring || !sym_j->valuestring[0]) continue;
                            StockSlot &st = s_slots[s_item_count];
                            memset(&st, 0, sizeof(st));
                            char norm[16] = {};
                            normalize_ticker(sym_j->valuestring, norm, sizeof(norm));
                            if (!norm[0]) continue;
                            uint16_t id = (cJSON_IsNumber(id_j) && id_j->valueint >= 1)
                                              ? (uint16_t)id_j->valueint
                                              : s_next_id++;
                            if (id >= s_next_id) s_next_id = (uint16_t)(id + 1);
                            st.id = id;
                            st.tab = (cJSON_IsNumber(tab_j) && tab_j->valueint >= 0 && tab_j->valueint < kPages)
                                         ? (uint8_t)tab_j->valueint : 0;
                            st.order = cJSON_IsNumber(ord_j) ? (int16_t)ord_j->valueint : (int16_t)(s_item_count * 10);
                            st.visible = cJSON_IsBool(vis_j) ? cJSON_IsTrue(vis_j) : true;
                            copy_utf8_safe_stk(st.symbol, sizeof(st.symbol), norm);
                            const char *kn = lookup_known_name(norm);
                            const char *nm = (cJSON_IsString(nm_j) && nm_j->valuestring && nm_j->valuestring[0])
                                                 ? nm_j->valuestring : (kn ? kn : norm);
                            copy_utf8_safe_stk(st.name, sizeof(st.name), nm);
                            if (cJSON_IsString(note_j) && note_j->valuestring) {
                                copy_utf8_safe_stk(st.note, sizeof(st.note), note_j->valuestring);
                            }
                            s_item_count++;
                        }
                    }
                    if (arr) cJSON_Delete(arr);
                }
                free(jbuf);
            }
        }
        nvs_close(h);
    }
    s_nvs_loaded = true;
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


/* Back off TWSE MIS for 6 hours after a TLS/connect failure.
 * mis.twse.com.tw currently omits the TWCA Cyber_SSL_2026 intermediate CA,
 * so mbedTLS rejects the chain (-0x3000) without AIA chasing. */
static std::atomic<int64_t> s_twse_backoff_until_us{0};
static constexpr int64_t kTwseBackoffUs = 6LL * 3600LL * 1000000LL;

static bool twse_in_backoff(void)
{
    int64_t until = s_twse_backoff_until_us.load(std::memory_order_acquire);
    return until > 0 && esp_timer_get_time() < until;
}

static void twse_note_result(esp_err_t err)
{
    if (err == ESP_OK) {
        s_twse_backoff_until_us.store(0, std::memory_order_release);
    } else if (err == ESP_ERR_HTTP_CONNECT) {
        s_twse_backoff_until_us.store(esp_timer_get_time() + kTwseBackoffUs, std::memory_order_release);
        ESP_LOGW(TAG, "TWSE MIS connect/TLS failed; backing off 6h and using Yahoo Finance");
    }
}

static bool fetch_tw_zh_name(const char *sym, char *out, size_t cap, char *buf, size_t buf_cap)
{
    if (twse_in_backoff()) return false;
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
    int ulen = snprintf(url, sizeof(url),
                        "https://mis.twse.com.tw/stock/api/getStockInfo.jsp?ex_ch=%s_%s.tw&json=1&delay=0",
                        is_two ? "otc" : "tse", code);
    if (ulen < 0 || (size_t)ulen >= sizeof(url)) return false;

    if (!buf || buf_cap == 0) return false;
    HttpBuf hb{buf, 0, buf_cap, false};
    buf[0] = '\0';
    esp_http_client_config_t cfg = muse_http_util::make_http_config(url, 4000, 2048, 0);
    cfg.event_handler = on_http_event;
    cfg.user_data = &hb;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);
    twse_note_result(err);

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
    if (twse_in_backoff()) return false;
    char ex_ch[32];
    if (!build_twse_ex_ch(sym, ex_ch, sizeof(ex_ch))) return false;

    char url[160];
    int ulen = snprintf(url, sizeof(url),
                        "https://mis.twse.com.tw/stock/api/getStockInfo.jsp?ex_ch=%s&json=1&delay=0",
                        ex_ch);
    if (ulen < 0 || (size_t)ulen >= sizeof(url)) return false;

    if (!buf || buf_cap == 0) return false;
    HttpBuf hb{buf, 0, buf_cap, false};
    buf[0] = '\0';
    esp_http_client_config_t cfg = muse_http_util::make_http_config(url, 4500, 2048, 0);
    cfg.event_handler = on_http_event;
    cfg.user_data = &hb;
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;
    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);
    twse_note_result(err);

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

static bool finnhub_key_valid(const char *k)
{
    if (!k) return false;
    size_t n = strlen(k);
    if (n < 8 || n > 96) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = static_cast<unsigned char>(k[i]);
        if (c <= 0x20 || c >= 0x7F || c == '&' || c == '#' || c == '?' || c == '/' || c == '\\') {
            return false;
        }
    }
    return true;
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
        if (e == ESP_OK && finnhub_key_valid(key_out)) return true;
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
            if (n >= 8 && strncmp(p, "YOUR_", 5) != 0 && finnhub_key_valid(p)) {
                if (cap > 0) snprintf(key_out, cap, "%.*s", (int)(cap - 1), p);
            }
        }
        fclose(fp);
    }
    return finnhub_key_valid(key_out);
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
    esp_http_client_config_t cfg = muse_http_util::make_http_config(url, 4500, 1024, 0);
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
    static const char kHex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; sym[i] && j + 4 < cap; ++i) {
        unsigned char c = static_cast<unsigned char>(sym[i]);
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out[j++] = static_cast<char>(c);
        } else {
            out[j++] = '%';
            out[j++] = kHex[(c >> 4) & 0xFu];
            out[j++] = kHex[c & 0xFu];
        }
    }
    out[j] = '\0';
}

static bool fetch_yahoo_once(const char *sym, StockSlot &out, char *buf, size_t buf_cap)
{
    char enc[32];
    url_encode_symbol(sym, enc, sizeof(enc));
    char url[160];
    int ulen = snprintf(url, sizeof(url),
                        "https://query1.finance.yahoo.com/v8/finance/chart/%s?range=1d&interval=5m", enc);
    if (ulen < 0 || (size_t)ulen >= sizeof(url)) return false;

    if (!buf || buf_cap == 0) return false;
    HttpBuf hb{buf, 0, buf_cap, false};
    buf[0] = '\0';

    esp_http_client_config_t cfg = muse_http_util::make_http_config(url, 6500, 2048, 1024);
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
                double *vals = static_cast<double *>(muse_eink_util::psram_malloc(128 * sizeof(double)));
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

static bool fetch_slot_quote_locked_free(const char *local_finnhub, StockSlot &work,
                                         char *buf, size_t cap, bool &rt_ok)
{
    const bool is_tw = (strcmp(work.symbol, "^TWII") == 0) ||
                       (strstr(work.symbol, ".TW") != nullptr);
    bool ok = false;
    rt_ok = false;
    work.quote_src = 0;
    if (is_tw) {
        /* Yahoo Finance first: 1 verified DigiCert HTTPS round-trip gets both live quote
         * and 5m sparkline. Fall back to TWSE MIS only if Yahoo fails and not in TLS backoff. */
        StockSlot ywork = work;
        bool yok = fetch_yahoo_once(ywork.symbol, ywork, buf, cap);
        if (!yok) {
            size_t slen = strlen(ywork.symbol);
            if (slen > 3 && slen + 1 < sizeof(ywork.symbol) && strcmp(ywork.symbol + slen - 3, ".TW") == 0) {
                char orig_tw[sizeof(ywork.symbol)];
                strlcpy(orig_tw, ywork.symbol, sizeof(orig_tw));
                char alt[sizeof(ywork.symbol)];
                snprintf(alt, sizeof(alt), "%.14sO", orig_tw);
                strlcpy(ywork.symbol, alt, sizeof(ywork.symbol));
                yok = fetch_yahoo_once(alt, ywork, buf, cap);
                if (yok) {
                    s_pending_nvs_mask.fetch_or(1u);
                } else {
                    strlcpy(ywork.symbol, orig_tw, sizeof(ywork.symbol));
                }
            }
        }
        if (yok) {
            work = ywork;
            work.quote_src = 0;
            ok = true;
        } else {
            rt_ok = fetch_twse_realtime_slot(work.symbol, work, buf, cap);
            if (rt_ok) {
                work.quote_src = 1;
                ok = true;
            }
        }
    } else {
        ok = fetch_yahoo_once(work.symbol, work, buf, cap);
        if (local_finnhub[0]) {
            rt_ok = fetch_finnhub_quote_slot(work.symbol, local_finnhub, work, buf, cap);
            if (rt_ok) work.quote_src = 2;
        }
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
    return ok;
}

static void fetch_worker_task(void *)
{
    constexpr size_t kBufCap = 32768;
    constexpr size_t kFallbackCap = 16384;
    size_t alloc_cap = kBufCap;
    char *buf = static_cast<char *>(muse_eink_util::psram_malloc(kBufCap));
    if (!buf) {
        buf = static_cast<char *>(malloc(kFallbackCap));
        alloc_cap = buf ? kFallbackCap : 0;
    }
    const size_t cap = alloc_cap;

    int64_t idle_since_us = 0;
    while (true) {
        if (!s_open.load() && !s_fetch_req.load()) {
            const int64_t now_us = esp_timer_get_time();
            if (idle_since_us == 0) idle_since_us = now_us;
            if ((now_us - idle_since_us) >= 30000000LL) {
                bool exit_now = false;
                if (s_mtx && xSemaphoreTake(s_mtx, portMAX_DELAY) == pdTRUE) {
                    if (!s_open.load() && !s_fetch_req.load()) {
                        s_fetch_task = nullptr;
                        exit_now = true;
                    }
                    xSemaphoreGive(s_mtx);
                } else {
                    s_fetch_task = nullptr;
                    exit_now = true;
                }
                if (exit_now) break;
                idle_since_us = 0;
            }
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        idle_since_us = 0;
        if (!s_fetch_req.exchange(false)) {
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        const bool bg_refresh = !s_open.load();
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
            s_last_fetch_us.store(esp_timer_get_time(), std::memory_order_release);
            s_dirty.store(true);
            continue;
        }

        char local_finnhub[100] = {};
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
            if (!load_finnhub_api_key(s_cached_finnhub_key, sizeof(s_cached_finnhub_key))) {
                s_cached_finnhub_key[0] = '\0';
            }
            strlcpy(local_finnhub, s_cached_finnhub_key, sizeof(local_finnhub));
            xSemaphoreGive(s_mtx);
        }
        const int pg = s_page.load();
        int vis_idx[kMaxStocks];
        int vis_n = 0;
        int sp = s_subpage.load();
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        vis_n = collect_tab_visible_indices(pg, vis_idx, kMaxStocks);
        int max_sp = (vis_n > 0) ? ((vis_n - 1) / kPerPage) : 0;
        if (sp > max_sp) { sp = max_sp; s_subpage.store(sp); }
        if (sp < 0) { sp = 0; s_subpage.store(0); }
        int page_ids[kPerPage] = {};
        int page_cnt = 0;
        int base = sp * kPerPage;
        for (int i = 0; i < kPerPage && (base + i) < vis_n; ++i) {
            page_ids[page_cnt++] = s_slots[vis_idx[base + i]].id;
        }
        snprintf(s_status_msg, sizeof(s_status_msg), (page_cnt > 0) ? "更新中..." : "尚無自選股");
        xSemaphoreGive(s_mtx);
        s_dirty.store(true);

        int ok_cnt = 0;
        for (int i = 0; i < page_cnt; ++i) {
            if ((!bg_refresh && !s_open.load()) || s_page.load() != pg || s_subpage.load() != sp) break;
            StockSlot work = {};
            char orig_sym[16] = {};
            int idx_now = -1;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            idx_now = find_item_idx_by_id((uint16_t)page_ids[i]);
            if (idx_now >= 0) {
                work = s_slots[idx_now];
                strlcpy(orig_sym, work.symbol, sizeof(orig_sym));
            }
            xSemaphoreGive(s_mtx);
            if (idx_now < 0 || !work.symbol[0]) continue;

            bool rt_ok = false;
            bool ok = fetch_slot_quote_locked_free(local_finnhub, work, buf, cap, rt_ok);
            if (ok) {
                ok_cnt++;
            } else {
                work.error = true;
            }
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            int upd_idx = find_item_idx_by_id((uint16_t)page_ids[i]);
            if (upd_idx >= 0 && (strcmp(s_slots[upd_idx].symbol, work.symbol) == 0 ||
                                 strcmp(s_slots[upd_idx].symbol, orig_sym) == 0)) {
                /* Preserve metadata that may have been edited mid-fetch */
                work.tab = s_slots[upd_idx].tab;
                work.order = s_slots[upd_idx].order;
                work.visible = s_slots[upd_idx].visible;
                copy_utf8_safe_stk(work.note, sizeof(work.note), s_slots[upd_idx].note);
                s_slots[upd_idx] = work;
            }
            xSemaphoreGive(s_mtx);
        }

        /* Immediately publish current subpage results & release UI before background pre-warm (v3.0.22 P1-4). */
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (ok_cnt > 0) {
            format_now_hhmm(s_last_time, sizeof(s_last_time));
        }
        if (page_cnt == 0) {
            snprintf(s_status_msg, sizeof(s_status_msg), "尚無自選股");
        } else if (ok_cnt == page_cnt) {
            snprintf(s_status_msg, sizeof(s_status_msg), "已更新 %s", s_last_time);
        } else if (ok_cnt > 0) {
            snprintf(s_status_msg, sizeof(s_status_msg), "部分更新 %s (%d/%d)", s_last_time, ok_cnt, page_cnt);
        } else if (s_last_time[0] && strcmp(s_last_time, "--:--") != 0) {
            snprintf(s_status_msg, sizeof(s_status_msg), "更新失敗（保留 %s 報價）", s_last_time);
        } else {
            snprintf(s_status_msg, sizeof(s_status_msg), "報價取得失敗，請稍後重試");
        }
        xSemaphoreGive(s_mtx);
        s_last_fetch_us.store(esp_timer_get_time(), std::memory_order_release);
        s_fetching.store(false);
        s_dirty.store(true);

        /* Background pre-warm remaining visible tickers on other subpages of active tab while idle */
        if (s_open.load() && !s_fetch_req.load() && s_page.load() == pg && s_subpage.load() == sp) {
            int rem_ids[kMaxStocks] = {};
            int rem_cnt = 0;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            int all_idx[kMaxStocks];
            int all_n = collect_tab_visible_indices(pg, all_idx, kMaxStocks);
            for (int k = 0; k < all_n; ++k) {
                const StockSlot &cand = s_slots[all_idx[k]];
                bool in_cur = false;
                for (int c = 0; c < page_cnt; ++c) {
                    if (page_ids[c] == cand.id) { in_cur = true; break; }
                }
                if (!in_cur && !cand.valid && !cand.error && rem_cnt < kMaxStocks) {
                    rem_ids[rem_cnt++] = cand.id;
                }
            }
            xSemaphoreGive(s_mtx);
            for (int r = 0; r < rem_cnt; ++r) {
                if (!s_open.load() || s_fetch_req.load() || s_page.load() != pg || s_subpage.load() != sp) break;
                StockSlot work = {};
                char orig_sym[16] = {};
                int idx_now = -1;
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                idx_now = find_item_idx_by_id((uint16_t)rem_ids[r]);
                if (idx_now >= 0) {
                    work = s_slots[idx_now];
                    strlcpy(orig_sym, work.symbol, sizeof(orig_sym));
                }
                xSemaphoreGive(s_mtx);
                if (idx_now < 0 || !work.symbol[0]) continue;
                bool rt_ok = false;
                bool ok = fetch_slot_quote_locked_free(local_finnhub, work, buf, cap, rt_ok);
                if (!ok) work.error = true;
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                int upd_idx = find_item_idx_by_id((uint16_t)rem_ids[r]);
                if (upd_idx >= 0 && (strcmp(s_slots[upd_idx].symbol, work.symbol) == 0 ||
                                     strcmp(s_slots[upd_idx].symbol, orig_sym) == 0)) {
                    work.tab = s_slots[upd_idx].tab;
                    work.order = s_slots[upd_idx].order;
                    work.visible = s_slots[upd_idx].visible;
                    copy_utf8_safe_stk(work.note, sizeof(work.note), s_slots[upd_idx].note);
                    s_slots[upd_idx] = work;
                }
                xSemaphoreGive(s_mtx);
            }
        }
        {
            volatile char *lp = local_finnhub;
            for (size_t k = 0; k < sizeof(local_finnhub); ++k) lp[k] = 0;
        }
        if (!s_open.load() && !s_fetch_req.load()) {
            bool exit_now = false;
            if (s_mtx && xSemaphoreTake(s_mtx, portMAX_DELAY) == pdTRUE) {
                if (!s_open.load() && !s_fetch_req.load()) {
                    s_fetch_task.store(nullptr, std::memory_order_release);
                    exit_now = true;
                }
                xSemaphoreGive(s_mtx);
            } else {
                s_fetch_task.store(nullptr, std::memory_order_release);
                exit_now = true;
            }
            if (exit_now) break;
        }
    }
    free(buf);
    vTaskDelete(nullptr);
}

static void ensure_worker_locked(void)
{
    if (!s_fetch_task.load(std::memory_order_acquire)) {
        TaskHandle_t h = nullptr;
        if (xTaskCreatePinnedToCore(fetch_worker_task, "stk_fetch", 12288, nullptr, 3, &h, 1) == pdPASS) {
            s_fetch_task.store(h, std::memory_order_release);
        }
    }
}

static void ensure_worker(void)
{
    muse_eink_util::ensure_mutex(s_mtx, s_stk_mux);
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        ensure_worker_locked();
        xSemaphoreGive(s_mtx);
    }
}

static void format_price(double p, char *out, size_t cap)
{
    if (p >= 10.0) snprintf(out, cap, "%.2f", p);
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

static void draw_vec_tri(freeink::ui::DisplayTarget *t, int cx, int cy, int sz, bool right)
{
    Paint ink = Paint::solid(Color::Black);
    for (int i = 0; i <= sz; ++i) {
        int h = sz - i;
        int x = right ? (cx - sz / 2 + i) : (cx + sz / 2 - i);
        t->fill(Rect{(int16_t)x, (int16_t)(cy - h), 1, (int16_t)(h * 2 + 1)}, ink);
    }
}

static void draw_vec_plus(freeink::ui::DisplayTarget *t, int cx, int cy, int arm, Color col = Color::Black)
{
    Paint p = Paint::solid(col);
    t->fill(Rect{(int16_t)(cx - arm), (int16_t)(cy - 1), (int16_t)(arm * 2 + 1), 3}, p);
    t->fill(Rect{(int16_t)(cx - 1), (int16_t)(cy - arm), 3, (int16_t)(arm * 2 + 1)}, p);
}

static constexpr int kHeaderH = 66;
static constexpr int kTabY = 66;
static constexpr int kTabH = 54;
static constexpr int kListTop = 158;

struct SubpageNavGeom {
    int prev_x0;
    int prev_x1;
    int next_x0;
    int next_x1;
    int text_x;
    int text_w;
    int lx;
    int rx;
};

static SubpageNavGeom compute_subpage_nav(int W, const char *pinfo)
{
    int pw = std::max(28, text_width_sized(16, pinfo));
    SubpageNavGeom g{};
    g.next_x1 = W;
    g.next_x0 = W - 46;
    g.rx = W - 24;
    g.text_w = pw;
    g.text_x = g.next_x0 - pw - 4;
    g.prev_x1 = g.text_x - 4;
    g.prev_x0 = g.prev_x1 - 46;
    g.lx = g.prev_x0 + 23;
    return g;
}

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
    uint16_t item_id = (uint16_t)(uintptr_t)ctx;
    s_editing = false;
    char norm[16] = {};
    normalize_ticker(text ? text : "", norm, sizeof(norm));
    if (norm[0] && item_id >= 1) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        int slot = find_item_idx_by_id(item_id);
        if (slot >= 0 && slot < s_item_count) {
            StockSlot &st = s_slots[slot];
            reset_quote_fields(st);
            snprintf(st.symbol, sizeof(st.symbol), "%.15s", norm);
            const char *kn = lookup_known_name(norm);
            copy_utf8_safe_stk(st.name, sizeof(st.name), kn ? kn : norm);
            save_watchlist_nvs_v2();
            s_fetch_req.store(true);
        }
        xSemaphoreGive(s_mtx);
    }
    request_draw();
}

static void on_tab_name_confirmed(const char *text, void *ctx)
{
    int pg = (int)(intptr_t)ctx;
    s_editing = false;
    if (text && text[0] && pg >= 0 && pg < kPages) {
        char tab_snap[24] = {};
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        copy_utf8_safe_stk(s_page_names[pg], sizeof(s_page_names[pg]), text);
        copy_utf8_safe_stk(tab_snap, sizeof(tab_snap), s_page_names[pg]);
        xSemaphoreGive(s_mtx);
        save_tab_nvs(pg, tab_snap);
    }
    request_draw();
}

static void on_stock_add_confirmed(const char *text, void *ctx)
{
    int tab = (int)(intptr_t)ctx;
    s_editing = false;
    char norm[16] = {};
    normalize_ticker(text ? text : "", norm, sizeof(norm));
    if (norm[0] && tab >= 0 && tab < kPages) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        if (s_item_count < kMaxStocks) {
            int max_ord = -10;
            for (int i = 0; i < s_item_count; ++i) {
                if ((int)s_slots[i].tab == tab && s_slots[i].order > max_ord) max_ord = s_slots[i].order;
            }
            StockSlot &st = s_slots[s_item_count++];
            memset(&st, 0, sizeof(st));
            st.id = s_next_id++;
            if (s_next_id == 0) s_next_id = 1;
            st.tab = (uint8_t)tab;
            st.order = (int16_t)(max_ord + 10);
            st.visible = true;
            copy_utf8_safe_stk(st.symbol, sizeof(st.symbol), norm);
            const char *kn = lookup_known_name(norm);
            copy_utf8_safe_stk(st.name, sizeof(st.name), kn ? kn : norm);
            save_watchlist_nvs_v2();
            s_fetch_req.store(true);
        }
        xSemaphoreGive(s_mtx);
    }
    request_draw();
}

static void open_add_stock_editor(int tab)
{
    s_edit_buf[0] = '\0';
    static const char *const kStockChips[6] = {".TW", ".TWO", "^", "2330", "0050", "NVDA"};
    s_editing = true;
    toolbox_kbd::modal().open("新增自選股代號", s_edit_buf, 15,
                              sticky_keyboard::Layer::English,
                              kStockChips, 6,
                              on_stock_add_confirmed, (void *)(intptr_t)tab);
}

static void open_symbol_editor(int slot)
{
    uint16_t item_id = 0;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (slot >= 0 && slot < s_item_count) {
        item_id = s_slots[slot].id;
        snprintf(s_edit_buf, sizeof(s_edit_buf), "%.15s", s_slots[slot].symbol);
    }
    xSemaphoreGive(s_mtx);
    if (item_id == 0) return;
    static const char *const kStockChips[6] = {".TW", ".TWO", "^", "2330", "0050", "NVDA"};
    s_editing = true;
    toolbox_kbd::modal().open("修改自選股代號", s_edit_buf, 15,
                              sticky_keyboard::Layer::English,
                              kStockChips, 6,
                              on_stock_symbol_confirmed, (void *)(uintptr_t)item_id);
}

void stocks_open(void)
{
    muse_eink_util::ensure_mutex(s_mtx, s_stk_mux);
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
        load_watchlist_nvs();
        if (!load_finnhub_api_key(s_cached_finnhub_key, sizeof(s_cached_finnhub_key))) {
            s_cached_finnhub_key[0] = '\0';
        }
        xSemaphoreGive(s_mtx);
    }
    s_editing = false;
    s_detail_id.store(0);
    s_press_down = false;
    s_open.store(true);
    s_dirty.store(false);
    s_fetch_req.store(true);
    ensure_worker();
    navigation_changed();
    request_draw();
}

void stocks_close(void)
{
    if (toolbox_kbd::modal().isOpen()) toolbox_kbd::modal().close(true);
    s_editing = false;
    s_detail_id = 0;
    s_open.store(false);
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        volatile char *kp = s_cached_finnhub_key;
        for (size_t i = 0; i < sizeof(s_cached_finnhub_key); ++i) kp[i] = 0;
        xSemaphoreGive(s_mtx);
    } else {
        volatile char *kp = s_cached_finnhub_key;
        for (size_t i = 0; i < sizeof(s_cached_finnhub_key); ++i) kp[i] = 0;
    }
    navigation_changed();
    request_draw();
}

bool stocks_is_open(void)
{
    return s_open.load();
}

bool stocks_has_finnhub_key(void)
{
    char tmp[100] = {};
    const bool ok = load_finnhub_api_key(tmp, sizeof(tmp));
    muse_eink_util::secure_zero(tmp, sizeof(tmp));
    return ok;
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

static StockDetailLayout compute_stock_detail_layout(int W, int H, bool has_note)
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
        const int note_shift = has_note ? 30 : 0;
        L.chart_lbl_x = 24;
        L.chart_lbl_y = kHeaderH + 286 + note_shift;
        int sy = kHeaderH + 318 + note_shift;
        int sh = std::max(40, H - (kHeaderH + 410 + note_shift));
        L.spark = Rect{24, (int16_t)sy, (int16_t)std::max(40, W - 48), (int16_t)sh};
    }
    return L;
}

static void draw_detail_screen(void)
{
    auto *t = target();
    const int W = g_w, H = g_h;
    Paint ink = Paint::solid(Color::Black);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    StockSlot st{};
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    int d_idx = (s_detail_id > 0) ? find_item_idx_by_id(s_detail_id) : -1;
    if (d_idx >= 0 && d_idx < kTotalSlots) st = s_slots[d_idx];
    xSemaphoreGive(s_mtx);

    const bool has_note = (st.note[0] != '\0');
    const StockDetailLayout L = compute_stock_detail_layout(W, H, has_note);

    toolbox_kbd::draw_vec_back(t, 16, kHeaderH / 2, Color::Black);
    const char *hdr_title = st.name[0] ? st.name : st.symbol;
    uint16_t hdr_px = (text_width_sized(28, hdr_title) > W - 200) ? 20 : 28;
    char hdr_fit[48];
    fit_utf8_sized(hdr_px, hdr_title, W - 180, hdr_fit, sizeof(hdr_fit));
    draw_text_centered_sized(W / 2, (kHeaderH - line_height_sized(hdr_px)) / 2, hdr_px, hdr_fit);
    toolbox_kbd::draw_vec_edit(t, W - 36, kHeaderH / 2, Color::Black);
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, ink);

    draw_text_sized(24, L.sym_y, 28, st.symbol);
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
            int cw = text_width_sized(16, badge);
            draw_text_sized(L.badge_x - cw, L.badge_y, 16, badge);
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
        const int max_pw = L.landscape ? (L.split_x - 36) : (W - 48);
        uint16_t ppx = 76;
        if (text_width_sized(ppx, pstr) > max_pw) {
            ppx = (text_width_sized(48, pstr) <= max_pw) ? 48 :
                  (text_width_sized(36, pstr) <= max_pw) ? 36 : 28;
        }
        draw_text_sized(24, L.price_y + (ppx >= 72 ? 4 : 18), ppx, pstr);
        char dline[56];
        snprintf(dline, sizeof(dline), "%s%s", is_up ? "▲ " : (is_dn ? "▼ " : ""), dstr);
        uint16_t dpx = (text_width_sized(26, dline) > max_pw) ? 20 : 26;
        draw_text_sized(24, L.diff_y, dpx, dline);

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
            draw_text_sized(24, L.stats_y1, 20, row1);
            draw_text_sized(24, L.stats_y2, 20, row2);
            t->fill(Rect{20, (int16_t)L.rule2_y, (int16_t)rule_w, 1}, ink);
        } else {
            char row1[128];
            snprintf(row1, sizeof(row1), "昨收 %s    最高 %s    最低 %s", prev_s, hi_s, lo_s);
            uint16_t spx = (text_width_sized(20, row1) <= W - 48) ? 20 : 17;
            draw_text_sized(24, L.stats_y1, spx, row1);
            t->fill(Rect{20, (int16_t)L.rule2_y, (int16_t)rule_w, 1}, ink);
        }

        if (has_note) {
            char nline[64], nfit[64];
            snprintf(nline, sizeof(nline), "備註：%s", st.note);
            fit_utf8_sized(18, nline, rule_w - 8, nfit, sizeof(nfit));
            draw_text_sized(24, L.rule2_y + 10, 18, nfit);
        }

        if (st.spark_len >= 2) {
            draw_text_sized(L.chart_lbl_x, L.chart_lbl_y, 16, "當日走勢");
            draw_sparkline(L.spark, st);
        }
    } else {
        draw_text_centered_sized(W / 2, H / 2 - 20, 28, st.error ? "尚無報價資料" : "載入報價中...");
    }

    const int by = L.by;
    const int b3 = W / 3;
    t->fill(Rect{0, (int16_t)(by - 12), (int16_t)W, 1}, ink);
    t->fill(Rect{(int16_t)b3, (int16_t)(by - 12), 1, 84}, ink);
    t->fill(Rect{(int16_t)(b3 * 2), (int16_t)(by - 12), 1, 84}, ink);
    draw_text_centered_sized(b3 / 2, by + 12, 20, s_fetching.load() ? "更新中..." : "立即更新");
    draw_text_centered_sized(b3 + b3 / 2, by + 12, 20, "修改代號");
    draw_text_centered_sized(b3 * 2 + b3 / 2, by + 12, 20, "刪除");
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
    if (s_detail_id > 0) {
        draw_detail_screen();
        return;
    }

    auto *t = target();
    const int W = g_w, H = g_h;
    Paint ink = Paint::solid(Color::Black);
    t->fill(Rect{0, 0, (int16_t)W, (int16_t)H}, Paint::solid(Color::White));

    const int pg = s_page.load();
    const int tw = W / kPages;
    char tab_copy[kPages][24];
    char status_copy[128];
    StockSlot page_slots[kPerPage] = {};
    int page_cnt = 0;
    int vis_n = 0;
    int total_cnt = 0;
    int sp = s_subpage.load();
    int total_sp = 1;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    for (int i = 0; i < kPages; ++i) {
        copy_utf8_safe_stk(tab_copy[i], sizeof(tab_copy[i]), s_page_names[i]);
    }
    total_cnt = s_item_count;
    int vis_idx[kMaxStocks];
    vis_n = collect_tab_visible_indices(pg, vis_idx, kMaxStocks);
    total_sp = (vis_n > 0) ? ((vis_n + kPerPage - 1) / kPerPage) : 1;
    if (sp >= total_sp) { sp = total_sp - 1; s_subpage.store(sp); }
    if (sp < 0) { sp = 0; s_subpage.store(0); }
    int base = sp * kPerPage;
    for (int i = 0; i < kPerPage && (base + i) < vis_n; ++i) {
        page_slots[page_cnt++] = s_slots[vis_idx[base + i]];
    }
    if (page_cnt == 0) {
        snprintf(status_copy, sizeof(status_copy), "點右上＋新增或長按分頁改名");
    } else if (total_sp > 1) {
        snprintf(status_copy, sizeof(status_copy), "%s · 單點詳情/長按編輯", s_status_msg);
    } else {
        snprintf(status_copy, sizeof(status_copy), "%s  ·  單點詳情 / 長按編輯", s_status_msg);
    }
    xSemaphoreGive(s_mtx);

    /* Frameless Header: [←]   股市   [+] [⟳] */
    toolbox_kbd::draw_vec_back(t, 16, kHeaderH / 2, Color::Black);
    draw_text_centered_sized(W / 2, 16, 28, "股市");
    draw_vec_plus(t, W - 86, kHeaderH / 2, 7,
                  (total_cnt < kMaxStocks) ? Color::Black : Color::DarkGray);
    if (s_fetching.load()) {
        draw_text_sized(W - 52, 20, 20, "...");
    } else {
        draw_vec_refresh(t, W - 36, kHeaderH / 2, 11);
    }
    t->fill(Rect{0, (int16_t)kHeaderH, (int16_t)W, 2}, ink);

    /* Frameless 3-Tab Bar with 4px active underline */
    for (int i = 0; i < kPages; ++i) {
        const int x0 = i * tw;
        char ftab[24];
        fit_utf8_sized(20, tab_copy[i], tw - 16, ftab, sizeof(ftab));
        draw_text_centered_sized(x0 + tw / 2, kTabY + 13, 20, ftab);
        if (i == pg) {
            t->fill(Rect{(int16_t)(x0 + 22), (int16_t)(kTabY + kTabH - 4), (int16_t)(tw - 44), 4}, ink);
        }
    }
    t->fill(Rect{0, (int16_t)(kTabY + kTabH), (int16_t)W, 1}, ink);

    /* Status Bar + Sub-page Pagination Strip */
    const int status_y = kTabY + kTabH + 10;
    int right_reserved = 18;
    if (total_sp > 1) {
        char pinfo[16];
        snprintf(pinfo, sizeof(pinfo), "%d/%d", sp + 1, total_sp);
        SubpageNavGeom g = compute_subpage_nav(W, pinfo);
        const int ay = kTabY + kTabH + (kListTop - (kTabY + kTabH)) / 2;
        draw_vec_tri(t, g.lx, ay, 7, false);
        draw_text_sized(g.text_x, status_y, 16, pinfo);
        draw_vec_tri(t, g.rx, ay, 7, true);
        right_reserved = (W - g.prev_x0) + 10;
    } else {
        bool has_twse = false, has_finn = false, has_yah = false;
        for (int i = 0; i < page_cnt; ++i) {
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
            int sw = text_width_sized(16, pg_src);
            draw_text_sized(W - 18 - sw, status_y, 16, pg_src);
            right_reserved = sw + 28;
        }
    }
    {
        char fstat[128];
        fit_utf8_sized(16, status_copy, std::max(60, W - 18 - right_reserved), fstat, sizeof(fstat));
        draw_text_sized(18, status_y, 16, fstat);
    }
    t->fill(Rect{0, (int16_t)kListTop, (int16_t)W, 1}, ink);

    if (page_cnt == 0) {
        const int cy = kListTop + (H - kListTop) / 2;
        draw_text_centered_sized(W / 2, cy - 44, 22, "本分頁尚無自選股");
        if (total_cnt < kMaxStocks) {
            const int bw = 220, bh = 52;
            const int bx = (W - bw) / 2, by = cy + 6;
            t->stroke(Rect{(int16_t)bx, (int16_t)by, (int16_t)bw, (int16_t)bh}, ink, 2, 8);
            draw_text_centered_sized(W / 2, by + 14, 20, "+ 新增自選股");
        } else {
            draw_text_centered_sized(W / 2, cy + 14, 18, "總數量已達 20 檔上限");
        }
        return;
    }

    const bool land = (W >= 600);
    if (land) {
        t->fill(Rect{(int16_t)(W / 2), (int16_t)kListTop, 1, (int16_t)(H - kListTop - 16)}, ink);
    }

    for (int i = 0; i < page_cnt; ++i) {
        const Rect c = card_rect(i, W, H);
        const StockSlot &st = page_slots[i];

        if (!land && i > 0) {
            t->fill(Rect{18, c.y, (int16_t)(W - 36), 1}, ink);
        } else if (land && i >= 2) {
            t->fill(Rect{18, c.y, (int16_t)(W - 36), 1}, ink);
        }

        draw_text_sized(c.x + 20, c.y + 12, 26, st.symbol);

        int right_w_row2 = 0;
        if (st.valid) {
            char pstr[24], dstr[48];
            bool is_up = false, is_dn = false;
            format_price(st.price, pstr, sizeof(pstr));
            format_diff(st.price, st.prev_close, st.ext_tag, dstr, sizeof(dstr), is_up, is_dn);

            int pw = text_width_sized(26, pstr);
            draw_text_sized(c.x + c.width - 20 - pw, c.y + 12, 26, pstr);

            char dline[56];
            snprintf(dline, sizeof(dline), "%s%s", is_up ? "▲ " : (is_dn ? "▼ " : ""), dstr);
            int dw = text_width_sized(19, dline);
            draw_text_sized(c.x + c.width - 20 - dw, c.y + 50, 19, dline);
            right_w_row2 = dw;

            if (c.height >= 120 && st.spark_len >= 2) {
                Rect sp_box{(int16_t)(c.x + 20), (int16_t)(c.y + 88),
                            (int16_t)(c.width - 40), (int16_t)(c.height - 102)};
                draw_sparkline(sp_box, st);
            }
        } else if (st.error) {
            const char *em = "無報價（長按改代號）";
            int ew = text_width_sized(16, em);
            draw_text_sized(c.x + c.width - 20 - ew, c.y + 24, 16, em);
        } else {
            const char *lm = "載入中...";
            int lw = text_width_sized(20, lm);
            draw_text_sized(c.x + c.width - 20 - lw, c.y + 22, 20, lm);
        }

        char fname[48];
        int name_max_w = std::max(60, c.width - 48 - right_w_row2);
        fit_utf8_sized(20, st.name, name_max_w, fname, sizeof(fname));
        draw_text_sized(c.x + 20, c.y + 50, 20, fname);
    }

    if (page_cnt < kPerPage && total_cnt < kMaxStocks) {
        const Rect c = card_rect(page_cnt, W, H);
        if (!land && page_cnt > 0) {
            t->fill(Rect{18, c.y, (int16_t)(W - 36), 1}, ink);
        } else if (land && page_cnt >= 2) {
            t->fill(Rect{18, c.y, (int16_t)(W - 36), 1}, ink);
        }
        draw_text_centered_sized(c.x + c.width / 2, c.y + c.height / 2 - 12, 20, "+ 新增自選股");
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
    const int W = g_w, H = g_h;
    const int dx = x - s_press_x;
    const int dy = y - s_press_y;
    const bool moved = s_press_moved || (abs(dx) > 24 || abs(dy) > 24);
    s_press_moved = false;
    if (moved) {
        if (s_detail_id.load() == 0 && abs(dx) >= 60 && abs(dx) > abs(dy)) {
            int pg = s_page.load();
            int vis_idx[kMaxStocks];
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            int vis_n = collect_tab_visible_indices(pg, vis_idx, kMaxStocks);
            xSemaphoreGive(s_mtx);
            int total_sp = (vis_n > 0) ? ((vis_n + kPerPage - 1) / kPerPage) : 1;
            if (total_sp > 1) {
                int sp = s_subpage.load();
                if (dx < 0) sp = (sp + 1 < total_sp) ? (sp + 1) : 0;
                else sp = (sp > 0) ? (sp - 1) : (total_sp - 1);
                s_subpage.store(sp);
                s_fetch_req.store(true);
                request_draw();
            }
        }
        return true;
    }

    const bool is_long = (now_us - s_press_us >= kLongPressUs);

    /* Detail view touch handling */
    if (s_detail_id > 0) {
        if (toolbox_kbd::hit_header_back(x, y, kHeaderH)) {
            s_detail_id = 0;
            request_draw();
            return true;
        }
        if (y <= kHeaderH && x >= W - 110) {
            uint16_t did = s_detail_id;
            s_detail_id = 0;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            int sl = find_item_idx_by_id(did);
            xSemaphoreGive(s_mtx);
            if (sl >= 0) open_symbol_editor(sl);
            return true;
        }
        if (y >= H - 84) {
            const int b3 = W / 3;
            if (x < b3) {
                if (!s_fetching.load()) s_fetch_req.store(true);
                request_draw();
            } else if (x < b3 * 2) {
                uint16_t did = s_detail_id;
                s_detail_id = 0;
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                int sl = find_item_idx_by_id(did);
                xSemaphoreGive(s_mtx);
                if (sl >= 0) open_symbol_editor(sl);
            } else {
                uint16_t did = s_detail_id;
                s_detail_id = 0;
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                int sl = find_item_idx_by_id(did);
                if (sl >= 0 && sl < s_item_count) {
                    for (int i = sl; i + 1 < s_item_count; ++i) s_slots[i] = s_slots[i + 1];
                    s_item_count--;
                    memset(&s_slots[s_item_count], 0, sizeof(StockSlot));
                    save_watchlist_nvs_v2();
                }
                xSemaphoreGive(s_mtx);
                s_dirty.store(true);
                request_draw();
            }
            return true;
        }
        return true;
    }

    if (toolbox_kbd::hit_header_back(x, y, kHeaderH)) {
        stocks_close();
        return true;
    }
    if (y <= kHeaderH && x >= W - 116 && x < W - 62) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        bool can_add = (s_item_count < kMaxStocks);
        if (!can_add) {
            snprintf(s_status_msg, sizeof(s_status_msg), "已達 20 檔上限（請先刪除）");
        }
        xSemaphoreGive(s_mtx);
        if (can_add) open_add_stock_editor(s_page.load());
        else request_draw();
        return true;
    }
    if (y <= kHeaderH && x >= W - 62) {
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
                s_subpage.store(0);
                s_fetch_req.store(true);
                request_draw();
            }
        }
        return true;
    }

    /* Sub-page pagination tap strip in status bar (◀ p/N ▶) */
    if (y >= kTabY + kTabH && y <= kListTop + 4) {
        int pg = s_page.load();
        int vis_idx[kMaxStocks];
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        int vis_n = collect_tab_visible_indices(pg, vis_idx, kMaxStocks);
        xSemaphoreGive(s_mtx);
        int total_sp = (vis_n > 0) ? ((vis_n + kPerPage - 1) / kPerPage) : 1;
        if (total_sp > 1) {
            int sp = s_subpage.load();
            char pinfo[16];
            snprintf(pinfo, sizeof(pinfo), "%d/%d", sp + 1, total_sp);
            SubpageNavGeom g = compute_subpage_nav(W, pinfo);
            if (x >= g.prev_x0) {
                int split_x = g.text_x + g.text_w / 2;
                if (x < split_x) sp = (sp > 0) ? (sp - 1) : (total_sp - 1);
                else sp = (sp + 1 < total_sp) ? (sp + 1) : 0;
                s_subpage.store(sp);
                s_fetch_req.store(true);
                request_draw();
                return true;
            }
        }
    }

    {
        int pg = s_page.load();
        int sp = s_subpage.load();
        int vis_idx[kMaxStocks];
        int total_cnt = 0;
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        total_cnt = s_item_count;
        int vis_n = collect_tab_visible_indices(pg, vis_idx, kMaxStocks);
        xSemaphoreGive(s_mtx);
        int base = sp * kPerPage;
        int page_cnt = 0;
        for (int i = 0; i < kPerPage && (base + i) < vis_n; ++i) {
            page_cnt++;
            const Rect c = card_rect(i, W, H);
            if (x >= c.x && x <= c.x + c.width && y >= c.y && y <= c.y + c.height) {
                int slot = vis_idx[base + i];
                if (is_long) {
                    open_symbol_editor(slot);
                } else {
                    xSemaphoreTake(s_mtx, portMAX_DELAY);
                    s_detail_id = (slot >= 0 && slot < s_item_count) ? s_slots[slot].id : 0;
                    xSemaphoreGive(s_mtx);
                    request_draw();
                }
                return true;
            }
        }
        if (page_cnt == 0 && total_cnt < kMaxStocks && y >= kListTop) {
            const int cy = kListTop + (H - kListTop) / 2;
            if (y >= cy - 20 && y <= cy + 80 && x >= (W - 260) / 2 && x <= (W + 260) / 2) {
                open_add_stock_editor(pg);
                return true;
            }
        } else if (page_cnt > 0 && page_cnt < kPerPage && total_cnt < kMaxStocks) {
            const Rect c = card_rect(page_cnt, W, H);
            if (x >= c.x && x <= c.x + c.width && y >= c.y && y <= c.y + c.height) {
                open_add_stock_editor(pg);
                return true;
            }
        }
    }

    return true;
}

bool stocks_tick(void)
{
    if (s_pending_nvs_mask.exchange(0)) {
        if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            save_watchlist_nvs_v2();
            xSemaphoreGive(s_mtx);
        }
    }
    if (!s_open.load()) return false;
    if (!s_editing && !s_fetching.load()) {
        const int64_t now_us = esp_timer_get_time();
        static int64_t s_cold_retry_us = 0;
        int64_t last_f = s_last_fetch_us.load(std::memory_order_acquire);
        if (last_f == 0) {
            if (wifi_connected() && (s_cold_retry_us == 0 || now_us - s_cold_retry_us >= kAutoRefreshUs)) {
                s_cold_retry_us = now_us;
                s_fetch_req.store(true);
            }
        } else if (now_us - last_f >= kAutoRefreshUs) {
            s_fetch_req.store(true);
        }
    }
    if (s_fetch_req.load() && !s_fetch_task) {
        ensure_worker();
    }
    if (s_dirty.exchange(false)) return true;
    return false;
}

}  // namespace muse_eink

extern "C" cJSON *muse_eink_stocks_ls_json(cJSON *params, const char **err_code, const char **err_msg)
{
    using namespace muse_eink;
    muse_eink_util::ensure_mutex(s_mtx, s_stk_mux);
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) != pdTRUE) {
        if (err_code) *err_code = "busy";
        if (err_msg) *err_msg = "stocks mutex timeout";
        return nullptr;
    }
    struct StkLsGuard { ~StkLsGuard() { xSemaphoreGive(s_mtx); } } guard;

    load_watchlist_nvs();
    int filter_tab = -1;
    if (params) {
        cJSON *tj = cJSON_GetObjectItem(params, "tab");
        if (!tj) tj = cJSON_GetObjectItem(params, "page");
        if (tj && !cJSON_IsNull(tj)) {
            filter_tab = parse_tab_param(tj, -1);
            if (filter_tab < 0 || filter_tab >= kPages) {
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "tab/page must be 0..2";
                return nullptr;
            }
        }
    }

    cJSON *out = cJSON_CreateObject();
    if (!out) return nullptr;
    cJSON_AddBoolToObject(out, "ok", true);
    const int reported_page = (filter_tab >= 0) ? filter_tab : s_page.load();
    cJSON_AddNumberToObject(out, "page", reported_page);
    if (filter_tab >= 0) {
        cJSON_AddNumberToObject(out, "tab", filter_tab);
    }
    cJSON_AddNumberToObject(out, "subpage", s_subpage.load());
    cJSON_AddNumberToObject(out, "max", kMaxStocks);
    cJSON_AddNumberToObject(out, "count", s_item_count);
    cJSON_AddStringToObject(out, "src", "public_web");

    cJSON *tabs = cJSON_CreateArray();
    for (int p = 0; p < kPages; ++p) {
        cJSON_AddItemToArray(tabs, cJSON_CreateString(s_page_names[p]));
    }
    cJSON_AddItemToObject(out, "tabs", tabs);

    cJSON *cols = cJSON_CreateArray();
    const char *col_names[] = {"id", "s", "n", "tab", "order", "visible", "note", "p", "d", "pct", "cur", "v", "src"};
    for (const char *cn : col_names) cJSON_AddItemToArray(cols, cJSON_CreateString(cn));
    cJSON_AddItemToObject(out, "c", cols);

    cJSON *rows = cJSON_CreateArray();
    int matched = 0;
    for (int i = 0; i < s_item_count; ++i) {
        const StockSlot &st = s_slots[i];
        if (filter_tab >= 0 && (int)st.tab != filter_tab) continue;
        matched++;
        cJSON *jr = cJSON_CreateArray();
        cJSON_AddItemToArray(jr, cJSON_CreateNumber(st.id));
        cJSON_AddItemToArray(jr, cJSON_CreateString(st.symbol));
        cJSON_AddItemToArray(jr, cJSON_CreateString(st.name));
        cJSON_AddItemToArray(jr, cJSON_CreateNumber(st.tab));
        cJSON_AddItemToArray(jr, cJSON_CreateNumber(st.order));
        cJSON_AddItemToArray(jr, cJSON_CreateBool(st.visible));
        cJSON_AddItemToArray(jr, cJSON_CreateString(st.note));
        double delta = 0.0;
        double pct = 0.0;
        if (st.valid && st.prev_close > 0.0) {
            delta = st.price - st.prev_close;
            pct = (delta / st.prev_close) * 100.0;
        }
        cJSON_AddItemToArray(jr, cJSON_CreateNumber(st.valid ? st.price : 0.0));
        cJSON_AddItemToArray(jr, cJSON_CreateNumber(st.valid ? delta : 0.0));
        cJSON_AddItemToArray(jr, cJSON_CreateNumber(st.valid ? pct : 0.0));
        cJSON_AddItemToArray(jr, cJSON_CreateString(st.currency[0] ? st.currency : ""));
        cJSON_AddItemToArray(jr, cJSON_CreateBool(st.valid));
        const char *qsrc = (st.quote_src == 1) ? "twse" : ((st.quote_src == 2) ? "finnhub" : "yahoo");
        cJSON_AddItemToArray(jr, cJSON_CreateString(qsrc));
        cJSON_AddItemToArray(rows, jr);
    }
    if (filter_tab >= 0) {
        cJSON_AddNumberToObject(out, "tab_count", matched);
    }
    cJSON_AddItemToObject(out, "r", rows);
    return out;
}

extern "C" cJSON *muse_eink_stocks_patch_json(cJSON *params, const char **err_code, const char **err_msg)
{
    using namespace muse_eink;
    muse_eink_util::ensure_mutex(s_mtx, s_stk_mux);
    if (!s_mtx || xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) != pdTRUE) {
        if (err_code) *err_code = "busy";
        if (err_msg) *err_msg = "stocks mutex timeout";
        return nullptr;
    }
    struct StkGuard { ~StkGuard() { xSemaphoreGive(s_mtx); } } _guard;
    if (!params) {
        if (err_code) *err_code = "missing_param";
        if (err_msg) *err_msg = "params required";
        return nullptr;
    }
    cJSON *op_j = cJSON_GetObjectItem(params, "op");
    if (!cJSON_IsString(op_j) || !op_j->valuestring || !op_j->valuestring[0]) {
        if (err_code) *err_code = "missing_param";
        if (err_msg) *err_msg = "op required (add|remove|clear|replace|tab|page|refresh)";
        return nullptr;
    }
    const char *op = op_j->valuestring;
    load_watchlist_nvs();

    if (strcmp(op, "page") == 0) {
        cJSON *pj = cJSON_GetObjectItem(params, "page");
        if (!pj) pj = cJSON_GetObjectItem(params, "tab");
        int pg = parse_tab_param(pj, -1);
        if (pg < 0 || pg >= kPages) {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "page out of range (0..2)";
            return nullptr;
        }
        s_page.store(pg);
        cJSON *spj = cJSON_GetObjectItem(params, "subpage");
        s_subpage.store((cJSON_IsNumber(spj) && spj->valueint >= 0) ? spj->valueint : 0);
        s_fetch_req.store(true);
        s_dirty.store(true);
        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddNumberToObject(out, "page", pg);
        cJSON_AddNumberToObject(out, "subpage", s_subpage.load());
        cJSON_AddStringToObject(out, "label", s_page_names[pg]);
        return out;
    }

    if (strcmp(op, "tab") == 0) {
        cJSON *pj = cJSON_GetObjectItem(params, "tab");
        if (!pj) pj = cJSON_GetObjectItem(params, "page");
        if (!pj) pj = cJSON_GetObjectItem(params, "id");
        int pg = parse_tab_param(pj, -1);
        if (pg < 0 || pg >= kPages) {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "tab/page out of range (0..2)";
            return nullptr;
        }
        cJSON *lj = cJSON_GetObjectItem(params, "label");
        if (!cJSON_IsString(lj)) lj = cJSON_GetObjectItem(params, "name");
        if (!cJSON_IsString(lj)) lj = cJSON_GetObjectItem(params, "n");
        if (!cJSON_IsString(lj) || !lj->valuestring || !lj->valuestring[0]) {
            if (err_code) *err_code = "missing_param";
            if (err_msg) *err_msg = "label required";
            return nullptr;
        }
        copy_utf8_safe_stk(s_page_names[pg], sizeof(s_page_names[pg]), lj->valuestring);
        save_tab_nvs(pg, s_page_names[pg]);
        s_dirty.store(true);
        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddNumberToObject(out, "page", pg);
        cJSON_AddStringToObject(out, "label", s_page_names[pg]);
        return out;
    }

    if (strcmp(op, "refresh") == 0) {
        s_fetch_req.store(true);
        s_dirty.store(true);
        ensure_worker_locked();
        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddStringToObject(out, "src", "public_web");
        cJSON_AddBoolToObject(out, "refresh_queued", true);
        return out;
    }

    if (strcmp(op, "add") == 0) {
        if (s_item_count >= kMaxStocks) {
            if (err_code) *err_code = "limit_reached";
            if (err_msg) *err_msg = "max 20 stocks reached";
            return nullptr;
        }
        cJSON *sj = cJSON_GetObjectItem(params, "s");
        if (!cJSON_IsString(sj)) sj = cJSON_GetObjectItem(params, "symbol");
        if (!cJSON_IsString(sj) || !sj->valuestring || !sj->valuestring[0]) {
            if (err_code) *err_code = "missing_param";
            if (err_msg) *err_msg = "s (symbol) required";
            return nullptr;
        }
        char norm[16] = {};
        normalize_ticker(sj->valuestring, norm, sizeof(norm));
        if (!norm[0]) {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "invalid symbol";
            return nullptr;
        }
        cJSON *tj_add = cJSON_GetObjectItem(params, "tab");
        if (!tj_add) tj_add = cJSON_GetObjectItem(params, "page");
        int tab = parse_tab_param(tj_add, 0);
        if (tab < 0 || tab >= kPages) {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "tab must be 0..2 or 大盤|台股|美股";
            return nullptr;
        }
        int max_ord = -10;
        for (int i = 0; i < s_item_count; ++i) {
            if ((int)s_slots[i].tab == tab && s_slots[i].order > max_ord) max_ord = s_slots[i].order;
        }
        cJSON *ord_j = cJSON_GetObjectItem(params, "order");
        int16_t ord = cJSON_IsNumber(ord_j) ? (int16_t)ord_j->valueint : (int16_t)(max_ord + 10);
        cJSON *vis_j = cJSON_GetObjectItem(params, "visible");
        bool vis = cJSON_IsBool(vis_j) ? cJSON_IsTrue(vis_j) : true;
        cJSON *nj = cJSON_GetObjectItem(params, "n");
        if (!cJSON_IsString(nj)) nj = cJSON_GetObjectItem(params, "name");
        const char *kn = lookup_known_name(norm);
        const char *nm = (cJSON_IsString(nj) && nj->valuestring && nj->valuestring[0])
                             ? nj->valuestring : (kn ? kn : norm);
        cJSON *note_j = cJSON_GetObjectItem(params, "note");
        if (!cJSON_IsString(note_j)) note_j = cJSON_GetObjectItem(params, "label");

        StockSlot &st = s_slots[s_item_count++];
        memset(&st, 0, sizeof(st));
        st.id = s_next_id++;
        if (s_next_id == 0) s_next_id = 1;
        st.tab = (uint8_t)tab;
        st.order = ord;
        st.visible = vis;
        copy_utf8_safe_stk(st.symbol, sizeof(st.symbol), norm);
        copy_utf8_safe_stk(st.name, sizeof(st.name), nm);
        if (cJSON_IsString(note_j) && note_j->valuestring) {
            copy_utf8_safe_stk(st.note, sizeof(st.note), note_j->valuestring);
        }
        save_watchlist_nvs_v2();
        s_fetch_req.store(true);
        s_dirty.store(true);

        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddNumberToObject(out, "id", st.id);
        cJSON_AddStringToObject(out, "s", st.symbol);
        cJSON_AddStringToObject(out, "n", st.name);
        cJSON_AddNumberToObject(out, "tab", st.tab);
        cJSON_AddNumberToObject(out, "order", st.order);
        cJSON_AddBoolToObject(out, "visible", st.visible);
        cJSON_AddStringToObject(out, "note", st.note);
        return out;
    }

    if (strcmp(op, "remove") == 0) {
        int idx = -1;
        bool had_selector = false;
        cJSON *id_j = cJSON_GetObjectItem(params, "id");
        if (cJSON_IsNumber(id_j) && id_j->valueint >= 1) {
            had_selector = true;
            idx = find_item_idx_by_id((uint16_t)id_j->valueint);
        }
        if (idx < 0) {
            cJSON *sj = cJSON_GetObjectItem(params, "s");
            if (!cJSON_IsString(sj)) sj = cJSON_GetObjectItem(params, "symbol");
            if (cJSON_IsString(sj) && sj->valuestring && sj->valuestring[0]) {
                had_selector = true;
                char norm[16] = {};
                normalize_ticker(sj->valuestring, norm, sizeof(norm));
                idx = find_item_idx_by_symbol(norm);
            }
        }
        if (!had_selector) {
            if (err_code) *err_code = "missing_param";
            if (err_msg) *err_msg = "remove requires id or s/symbol";
            return nullptr;
        }
        if (idx < 0) {
            if (err_code) *err_code = "not_found";
            if (err_msg) *err_msg = "stock item not found";
            return nullptr;
        }
        uint16_t rem_id = s_slots[idx].id;
        char rem_sym[16] = {};
        strlcpy(rem_sym, s_slots[idx].symbol, sizeof(rem_sym));
        for (int i = idx; i + 1 < s_item_count; ++i) s_slots[i] = s_slots[i + 1];
        s_item_count--;
        memset(&s_slots[s_item_count], 0, sizeof(StockSlot));
        if (rem_id == s_detail_id) s_detail_id = 0;
        save_watchlist_nvs_v2();
        s_dirty.store(true);

        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddNumberToObject(out, "removed_id", rem_id);
        cJSON_AddStringToObject(out, "removed_s", rem_sym);
        cJSON_AddNumberToObject(out, "count", s_item_count);
        return out;
    }

    if (strcmp(op, "clear") == 0) {
        cJSON *tj = cJSON_GetObjectItem(params, "tab");
        int removed = 0;
        if (tj && !cJSON_IsNull(tj)) {
            int tab = parse_tab_param(tj, -1);
            if (tab < 0 || tab >= kPages) {
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "tab must be 0..2 or 大盤|台股|美股";
                return nullptr;
            }
            int w = 0;
            for (int r = 0; r < s_item_count; ++r) {
                if ((int)s_slots[r].tab == tab) {
                    removed++;
                } else {
                    if (w != r) s_slots[w] = s_slots[r];
                    w++;
                }
            }
            for (int i = w; i < s_item_count; ++i) memset(&s_slots[i], 0, sizeof(StockSlot));
            s_item_count = w;
            s_subpage.store(0);
            s_detail_id = 0;
            save_watchlist_nvs_v2();
            s_dirty.store(true);
            cJSON *out = cJSON_CreateObject();
            if (!out) return nullptr;
            cJSON_AddBoolToObject(out, "ok", true);
            cJSON_AddNumberToObject(out, "tab", tab);
            cJSON_AddNumberToObject(out, "removed", removed);
            cJSON_AddNumberToObject(out, "count", s_item_count);
            return out;
        }
        cJSON *cf = cJSON_GetObjectItem(params, "confirm");
        if (!cJSON_IsTrue(cf)) {
            if (err_code) *err_code = "invalid_param";
            if (err_msg) *err_msg = "clear without tab requires confirm=true";
            return nullptr;
        }
        removed = s_item_count;
        memset(s_slots, 0, sizeof(s_slots));
        s_item_count = 0;
        s_subpage.store(0);
        s_detail_id = 0;
        save_watchlist_nvs_v2();
        s_dirty.store(true);
        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddNumberToObject(out, "removed", removed);
        cJSON_AddNumberToObject(out, "count", 0);
        return out;
    }

    if (strcmp(op, "replace") == 0) {
        cJSON *items_j = cJSON_GetObjectItem(params, "items");
        if (cJSON_IsArray(items_j)) {
            int n = cJSON_GetArraySize(items_j);
            if (n == 0 && s_item_count > 0 && !cJSON_IsTrue(cJSON_GetObjectItem(params, "confirm"))) {
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "empty replace requires confirm=true";
                return nullptr;
            }
            if (n > kMaxStocks) n = kMaxStocks;
            memset(s_slots, 0, sizeof(s_slots));
            s_item_count = 0;
            for (int i = 0; i < n; ++i) {
                cJSON *it = cJSON_GetArrayItem(items_j, i);
                if (!cJSON_IsObject(it)) continue;
                cJSON *sj = cJSON_GetObjectItem(it, "s");
                if (!cJSON_IsString(sj)) sj = cJSON_GetObjectItem(it, "symbol");
                if (!cJSON_IsString(sj) || !sj->valuestring || !sj->valuestring[0]) continue;
                char norm[16] = {};
                normalize_ticker(sj->valuestring, norm, sizeof(norm));
                if (!norm[0]) continue;
                int tab = parse_tab_param(cJSON_GetObjectItem(it, "tab"), 0);
                if (tab < 0 || tab >= kPages) tab = 0;
                StockSlot &st = s_slots[s_item_count];
                cJSON *id_j = cJSON_GetObjectItem(it, "id");
                uint16_t id = 0;
                if (cJSON_IsNumber(id_j) && id_j->valueint >= 1 && id_j->valueint <= 65535) {
                    id = (uint16_t)id_j->valueint;
                    for (int k = 0; k < s_item_count; ++k) {
                        if (s_slots[k].id == id) { id = 0; break; }
                    }
                }
                if (id == 0) {
                    if (s_next_id == 0) s_next_id = 1;
                    id = s_next_id++;
                    if (s_next_id == 0) s_next_id = 1;
                }
                if (id >= s_next_id) s_next_id = (id < 65535u) ? (uint16_t)(id + 1) : 1;
                st.id = id;
                st.tab = (uint8_t)tab;
                cJSON *ord_j = cJSON_GetObjectItem(it, "order");
                st.order = cJSON_IsNumber(ord_j) ? (int16_t)ord_j->valueint : (int16_t)(s_item_count * 10);
                cJSON *vis_j = cJSON_GetObjectItem(it, "visible");
                st.visible = cJSON_IsBool(vis_j) ? cJSON_IsTrue(vis_j) : true;
                copy_utf8_safe_stk(st.symbol, sizeof(st.symbol), norm);
                cJSON *nj = cJSON_GetObjectItem(it, "n");
                if (!cJSON_IsString(nj)) nj = cJSON_GetObjectItem(it, "name");
                const char *kn = lookup_known_name(norm);
                const char *nm = (cJSON_IsString(nj) && nj->valuestring && nj->valuestring[0])
                                     ? nj->valuestring : (kn ? kn : norm);
                copy_utf8_safe_stk(st.name, sizeof(st.name), nm);
                cJSON *note_j = cJSON_GetObjectItem(it, "note");
                if (cJSON_IsString(note_j) && note_j->valuestring) {
                    copy_utf8_safe_stk(st.note, sizeof(st.note), note_j->valuestring);
                }
                s_item_count++;
            }
            s_subpage.store(0);
            s_detail_id = 0;
            save_watchlist_nvs_v2();
            s_fetch_req.store(true);
            s_dirty.store(true);
            cJSON *out = cJSON_CreateObject();
            if (!out) return nullptr;
            cJSON_AddBoolToObject(out, "ok", true);
            cJSON_AddNumberToObject(out, "count", s_item_count);
            return out;
        }
        /* Single-item replace by id: validate all inputs BEFORE mutating s_slots[idx] */
        cJSON *id_j = cJSON_GetObjectItem(params, "id");
        if (!cJSON_IsNumber(id_j) || id_j->valueint < 1) {
            if (err_code) *err_code = "missing_param";
            if (err_msg) *err_msg = "replace requires items[] or id";
            return nullptr;
        }
        int idx = find_item_idx_by_id((uint16_t)id_j->valueint);
        if (idx < 0) {
            if (err_code) *err_code = "not_found";
            if (err_msg) *err_msg = "stock item not found";
            return nullptr;
        }
        int next_tab = -1;
        cJSON *tj = cJSON_GetObjectItem(params, "tab");
        if (!tj) tj = cJSON_GetObjectItem(params, "page");
        if (tj && !cJSON_IsNull(tj)) {
            next_tab = parse_tab_param(tj, -1);
            if (next_tab < 0 || next_tab >= kPages) {
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "tab must be 0..2 or 大盤|台股|美股";
                return nullptr;
            }
        }
        char norm[16] = {};
        cJSON *sj = cJSON_GetObjectItem(params, "s");
        if (!cJSON_IsString(sj)) sj = cJSON_GetObjectItem(params, "symbol");
        if (cJSON_IsString(sj) && sj->valuestring && sj->valuestring[0]) {
            normalize_ticker(sj->valuestring, norm, sizeof(norm));
            if (!norm[0]) {
                if (err_code) *err_code = "invalid_param";
                if (err_msg) *err_msg = "invalid symbol";
                return nullptr;
            }
        }
        StockSlot &st = s_slots[idx];
        if (norm[0] && strcmp(norm, st.symbol) != 0) {
            copy_utf8_safe_stk(st.symbol, sizeof(st.symbol), norm);
            reset_quote_fields(st);
            const char *kn = lookup_known_name(norm);
            if (kn) copy_utf8_safe_stk(st.name, sizeof(st.name), kn);
        }
        cJSON *nj = cJSON_GetObjectItem(params, "n");
        if (!cJSON_IsString(nj)) nj = cJSON_GetObjectItem(params, "name");
        if (cJSON_IsString(nj) && nj->valuestring && nj->valuestring[0]) {
            copy_utf8_safe_stk(st.name, sizeof(st.name), nj->valuestring);
        }
        if (next_tab >= 0) st.tab = (uint8_t)next_tab;
        cJSON *ord_j = cJSON_GetObjectItem(params, "order");
        if (cJSON_IsNumber(ord_j)) st.order = (int16_t)ord_j->valueint;
        cJSON *vis_j = cJSON_GetObjectItem(params, "visible");
        if (cJSON_IsBool(vis_j)) st.visible = cJSON_IsTrue(vis_j);
        cJSON *note_j = cJSON_GetObjectItem(params, "note");
        if (!cJSON_IsString(note_j)) note_j = cJSON_GetObjectItem(params, "label");
        if (cJSON_IsString(note_j) && note_j->valuestring) {
            copy_utf8_safe_stk(st.note, sizeof(st.note), note_j->valuestring);
        }
        save_watchlist_nvs_v2();
        s_fetch_req.store(true);
        s_dirty.store(true);

        cJSON *out = cJSON_CreateObject();
        if (!out) return nullptr;
        cJSON_AddBoolToObject(out, "ok", true);
        cJSON_AddNumberToObject(out, "id", st.id);
        cJSON_AddStringToObject(out, "s", st.symbol);
        cJSON_AddStringToObject(out, "n", st.name);
        cJSON_AddNumberToObject(out, "tab", st.tab);
        cJSON_AddNumberToObject(out, "order", st.order);
        cJSON_AddBoolToObject(out, "visible", st.visible);
        cJSON_AddStringToObject(out, "note", st.note);
        return out;
    }

    if (err_code) *err_code = "invalid_param";
    if (err_msg) *err_msg = "op must be add|remove|clear|replace|tab|page|refresh";
    return nullptr;
}
