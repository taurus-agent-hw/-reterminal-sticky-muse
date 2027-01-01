#include "muse_eink_util.h"
#include "muse_sticky_push.h"
#include "muse_nvs_store.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "nvs.h"
#include "cJSON.h"
#include "esp_attr.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "mbedtls/base64.h"
#include "psa/crypto.h"
extern "C" {
#include "muse_settings.h"
#include "muse_state.h"
#include "sticky_env_rtc.h"
}
#endif

#include "muse_clock.h"
#include "taurus/sticky_flash_assets.h"

static const char *TAG = "sticky.push";

static bool fflush_fsync_close(FILE *f)
{
    if (!f) return false;
    bool ok = (fflush(f) == 0);
    int fd = fileno(f);
    if (ok && fd >= 0 && fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) {
        ok = false;
    }
    if (fclose(f) != 0) ok = false;
    return ok;
}

static bool atomic_replace_from_tmp(const char *tmp, const char *dst)
{
    if (!tmp || !dst || !tmp[0] || !dst[0]) return false;
    char bak[256];
    bool had_orig = false;
    struct stat st{};
    if (stat(dst, &st) == 0) {
        if (snprintf(bak, sizeof(bak), "%s.bak", dst) >= (int)sizeof(bak)) return false;
        unlink(bak);
        if (rename(dst, bak) != 0) return false;
        had_orig = true;
    }
    if (rename(tmp, dst) != 0) {
        if (had_orig) rename(bak, dst);
        unlink(tmp);
        return false;
    }
    if (had_orig) unlink(bak);
    return true;
}

static bool ensure_dir(const char *path)
{
    if (!path || !path[0]) return false;
    char tmp[192];
    size_t len = strlen(path);
    if (len >= sizeof(tmp)) return false;
    memcpy(tmp, path, len + 1);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *q = tmp + 1; *q; ++q) {
        if (*q == '/') {
            *q = '\0';
            if (mkdir(tmp, 0775) != 0 && errno != EEXIST) return false;
            *q = '/';
        }
    }
    return (mkdir(tmp, 0775) == 0 || errno == EEXIST);
}

/* ---- 1. GPIO 48 LEDC PWM Buzzer (rebind-safe + pattern state machine) ---- */
#ifdef ESP_PLATFORM
static constexpr gpio_num_t kBuzzerPin = GPIO_NUM_48;
static constexpr ledc_mode_t kBuzzerMode = LEDC_LOW_SPEED_MODE;
static constexpr ledc_timer_t kBuzzerTimer = LEDC_TIMER_1;
static constexpr ledc_channel_t kBuzzerChan = LEDC_CHANNEL_1;
static portMUX_TYPE s_bz_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_bz_ledc_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_bz_ledc_mtx = nullptr;
static bool s_buzzer_inited = false;
static esp_timer_handle_t s_buzzer_timer = nullptr;
static int s_bz_pattern[16] = {};
static int s_bz_count = 0;
static int s_bz_idx = 0;
static uint32_t s_bz_duty = 512; /* 50% duty @ 10-bit */
static uint32_t s_bz_gen = 0;
static bool s_bz_active = false;
static int64_t s_bz_next_due_us = 0;

static void buzzer_set_duty_locked(uint32_t duty)
{
    ledc_set_duty(kBuzzerMode, kBuzzerChan, duty);
    ledc_update_duty(kBuzzerMode, kBuzzerChan);
}

static void buzzer_timer_cb(void *)
{
    bool done = false;
    int ms = 0;
    uint32_t duty = 0;
    uint32_t cb_gen = 0;
    int64_t now = esp_timer_get_time();
    int64_t resched_us = 0;
    portENTER_CRITICAL(&s_bz_mux);
    if (!s_bz_active) {
        portEXIT_CRITICAL(&s_bz_mux);
        return;
    }
    if (s_bz_next_due_us > 0 && now + 2000 < s_bz_next_due_us) {
        resched_us = s_bz_next_due_us - now;
        cb_gen = s_bz_gen;
        portEXIT_CRITICAL(&s_bz_mux);
        SemaphoreHandle_t lmtx = muse_eink_util::ensure_mutex(s_bz_ledc_mtx, s_bz_ledc_init_mux);
        if (lmtx && xSemaphoreTake(lmtx, pdMS_TO_TICKS(100)) == pdTRUE) {
            portENTER_CRITICAL(&s_bz_mux);
            bool same_gen = (s_bz_gen == cb_gen && s_bz_active);
            portEXIT_CRITICAL(&s_bz_mux);
            if (same_gen) {
                if (s_buzzer_timer) {
                    esp_timer_stop(s_buzzer_timer);
                    if (esp_timer_start_once(s_buzzer_timer, (uint64_t)resched_us) != ESP_OK) {
                        buzzer_set_duty_locked(0);
                        portENTER_CRITICAL(&s_bz_mux);
                        if (s_bz_gen == cb_gen) { s_bz_active = false; s_bz_next_due_us = 0; }
                        portEXIT_CRITICAL(&s_bz_mux);
                    }
                } else {
                    buzzer_set_duty_locked(0);
                    portENTER_CRITICAL(&s_bz_mux);
                    if (s_bz_gen == cb_gen) { s_bz_active = false; s_bz_next_due_us = 0; }
                    portEXIT_CRITICAL(&s_bz_mux);
                }
            }
            xSemaphoreGive(lmtx);
        }
        return;
    }
    cb_gen = s_bz_gen;
    s_bz_idx++;
    if (s_bz_idx >= s_bz_count || s_bz_idx >= 16) {
        s_bz_count = 0;
        s_bz_idx = 0;
        s_bz_active = false;
        s_bz_next_due_us = 0;
        done = true;
    } else {
        ms = s_bz_pattern[s_bz_idx];
        if (ms < 10) ms = 10;
        if (ms > 2000) ms = 2000;
        bool tone_on = ((s_bz_idx % 2) == 0);
        duty = tone_on ? s_bz_duty : 0;
        s_bz_next_due_us = now + (int64_t)ms * 1000LL;
    }
    portEXIT_CRITICAL(&s_bz_mux);
    SemaphoreHandle_t lmtx = muse_eink_util::ensure_mutex(s_bz_ledc_mtx, s_bz_ledc_init_mux);
    if (!lmtx || xSemaphoreTake(lmtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    portENTER_CRITICAL(&s_bz_mux);
    bool same_gen = (s_bz_gen == cb_gen);
    bool still_inited = s_buzzer_inited;
    portEXIT_CRITICAL(&s_bz_mux);
    if (same_gen && still_inited) {
        if (done) {
            buzzer_set_duty_locked(0);
        } else {
            if (!s_buzzer_timer) {
                buzzer_set_duty_locked(0);
                portENTER_CRITICAL(&s_bz_mux);
                if (s_bz_gen == cb_gen) { s_bz_active = false; s_bz_next_due_us = 0; }
                portEXIT_CRITICAL(&s_bz_mux);
            } else {
                buzzer_set_duty_locked(duty);
                esp_timer_stop(s_buzzer_timer);
                if (esp_timer_start_once(s_buzzer_timer, (uint64_t)ms * 1000ULL) != ESP_OK) {
                    buzzer_set_duty_locked(0);
                    portENTER_CRITICAL(&s_bz_mux);
                    if (s_bz_gen == cb_gen) { s_bz_active = false; s_bz_next_due_us = 0; }
                    portEXIT_CRITICAL(&s_bz_mux);
                }
            }
        }
    }
    xSemaphoreGive(lmtx);
}
#endif

static bool buzzer_rebind_pin_locked(void)
{
#ifdef ESP_PLATFORM
    gpio_hold_dis(kBuzzerPin);
    ledc_timer_config_t tcfg = {};
    tcfg.speed_mode = kBuzzerMode;
    tcfg.duty_resolution = LEDC_TIMER_10_BIT;
    tcfg.timer_num = kBuzzerTimer;
    tcfg.freq_hz = 2700;
    tcfg.clk_cfg = LEDC_USE_XTAL_CLK; /* DFS-immune 40 MHz crystal clock */
    if (ledc_timer_config(&tcfg) != ESP_OK) return false;

    ledc_channel_config_t ccfg = {};
    ccfg.gpio_num = kBuzzerPin;
    ccfg.speed_mode = kBuzzerMode;
    ccfg.channel = kBuzzerChan;
    ccfg.timer_sel = kBuzzerTimer;
    ccfg.duty = 0;
    ccfg.hpoint = 0;
    if (ledc_channel_config(&ccfg) != ESP_OK) return false;
    s_buzzer_inited = true;
    return true;
#else
    return false;
#endif
}

extern "C" void sticky_buzzer_rebind_pin(void)
{
#ifdef ESP_PLATFORM
    SemaphoreHandle_t lmtx = muse_eink_util::ensure_mutex(s_bz_ledc_mtx, s_bz_ledc_init_mux);
    if (!lmtx || xSemaphoreTake(lmtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    buzzer_rebind_pin_locked();
    xSemaphoreGive(lmtx);
#endif
}

extern "C" void sticky_buzzer_init(void)
{
#ifdef ESP_PLATFORM
    SemaphoreHandle_t lmtx = muse_eink_util::ensure_mutex(s_bz_ledc_mtx, s_bz_ledc_init_mux);
    if (!lmtx || xSemaphoreTake(lmtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    if (s_buzzer_inited && s_buzzer_timer) {
        xSemaphoreGive(lmtx);
        return;
    }
    if (!s_buzzer_inited) {
        if (!buzzer_rebind_pin_locked()) {
            xSemaphoreGive(lmtx);
            return;
        }
    }
    if (!s_buzzer_timer) {
        esp_timer_create_args_t ta = {};
        ta.callback = buzzer_timer_cb;
        ta.name = "sticky_bz";
        if (esp_timer_create(&ta, &s_buzzer_timer) != ESP_OK) {
            s_buzzer_timer = nullptr;
            s_buzzer_inited = false;
            xSemaphoreGive(lmtx);
            return;
        }
    }
    xSemaphoreGive(lmtx);
    ESP_LOGI(TAG, "Buzzer LEDC ready on GPIO %d @ 2700Hz", (int)kBuzzerPin);
#endif
}

extern "C" void sticky_buzzer_stop(void)
{
#ifdef ESP_PLATFORM
    if (s_buzzer_timer) esp_timer_stop(s_buzzer_timer);
    uint32_t stop_gen = 0;
    portENTER_CRITICAL(&s_bz_mux);
    s_bz_count = 0;
    s_bz_idx = 0;
    s_bz_active = false;
    s_bz_next_due_us = 0;
    stop_gen = ++s_bz_gen;
    portEXIT_CRITICAL(&s_bz_mux);
    SemaphoreHandle_t lmtx = muse_eink_util::ensure_mutex(s_bz_ledc_mtx, s_bz_ledc_init_mux);
    if (lmtx && xSemaphoreTake(lmtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        portENTER_CRITICAL(&s_bz_mux);
        bool same_gen = (s_bz_gen == stop_gen);
        bool inited = s_buzzer_inited;
        portEXIT_CRITICAL(&s_bz_mux);
        if (same_gen && inited) buzzer_set_duty_locked(0);
        xSemaphoreGive(lmtx);
    }
#endif
}

extern "C" bool sticky_buzzer_play_pattern(const int *ms_arr, int count, int volume_pct, bool force_unmute)
{
#ifdef ESP_PLATFORM
    sticky_push_cfg_init();
    if (!force_unmute && sticky_settings_buzzer_muted()) return false;
    if (!ms_arr || count <= 0) return false;
    if (count > 16) count = 16;
    if (volume_pct <= 0) volume_pct = 100;
    if (volume_pct > 100) volume_pct = 100;

    if (!s_buzzer_inited || !s_buzzer_timer) sticky_buzzer_init();
    if (!s_buzzer_inited || !s_buzzer_timer) return false;

    uint32_t duty = (uint32_t)((512 * volume_pct) / 100);
    if (duty < 32) duty = 32;
    int first_ms = 10;
    int64_t now = esp_timer_get_time();
    uint32_t my_gen = 0;
    portENTER_CRITICAL(&s_bz_mux);
    for (int i = 0; i < count; i++) {
        int v = ms_arr[i];
        if (v < 10) v = 10;
        if (v > 2000) v = 2000;
        s_bz_pattern[i] = v;
    }
    s_bz_count = count;
    s_bz_idx = 0;
    s_bz_duty = duty;
    first_ms = s_bz_pattern[0];
    s_bz_active = true;
    s_bz_next_due_us = now + (int64_t)first_ms * 1000LL;
    my_gen = ++s_bz_gen;
    portEXIT_CRITICAL(&s_bz_mux);

    SemaphoreHandle_t lmtx = muse_eink_util::ensure_mutex(s_bz_ledc_mtx, s_bz_ledc_init_mux);
    if (!lmtx || xSemaphoreTake(lmtx, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    portENTER_CRITICAL(&s_bz_mux);
    bool same_gen = (s_bz_gen == my_gen);
    bool inited = s_buzzer_inited;
    portEXIT_CRITICAL(&s_bz_mux);
    if (same_gen && inited && s_buzzer_timer) {
        esp_timer_stop(s_buzzer_timer);
        ledc_set_freq(kBuzzerMode, kBuzzerTimer, 2700);
        buzzer_set_duty_locked(duty);
        esp_timer_start_once(s_buzzer_timer, (uint64_t)first_ms * 1000ULL);
    }
    xSemaphoreGive(lmtx);
    return same_gen;
#else
    (void)ms_arr; (void)count; (void)volume_pct; (void)force_unmute;
    return false;
#endif
}

extern "C" bool sticky_buzzer_tone(int freq_hz, uint32_t duration_ms, int volume_pct, bool force_unmute)
{
#ifdef ESP_PLATFORM
    sticky_push_cfg_init();
    if (!force_unmute && sticky_settings_buzzer_muted()) return false;
    if (volume_pct <= 0) return false;
    if (freq_hz < 200) freq_hz = 200;
    if (freq_hz > 8000) freq_hz = 8000;
    if (duration_ms < 10) duration_ms = 10;
    if (duration_ms > 2000) duration_ms = 2000;
    if (volume_pct > 100) volume_pct = 100;
    if (!s_buzzer_inited || !s_buzzer_timer) sticky_buzzer_init();
    if (!s_buzzer_inited || !s_buzzer_timer) return false;
    uint32_t duty = (uint32_t)((512 * volume_pct) / 100);
    if (duty < 32) duty = 32;
    int64_t now = esp_timer_get_time();
    uint32_t my_gen = 0;
    portENTER_CRITICAL(&s_bz_mux);
    s_bz_pattern[0] = (int)duration_ms;
    s_bz_count = 1;
    s_bz_idx = 0;
    s_bz_duty = duty;
    s_bz_active = true;
    s_bz_next_due_us = now + (int64_t)duration_ms * 1000LL;
    my_gen = ++s_bz_gen;
    portEXIT_CRITICAL(&s_bz_mux);

    SemaphoreHandle_t lmtx = muse_eink_util::ensure_mutex(s_bz_ledc_mtx, s_bz_ledc_init_mux);
    if (!lmtx || xSemaphoreTake(lmtx, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    portENTER_CRITICAL(&s_bz_mux);
    bool same_gen = (s_bz_gen == my_gen);
    bool inited = s_buzzer_inited;
    portEXIT_CRITICAL(&s_bz_mux);
    if (same_gen && inited && s_buzzer_timer) {
        esp_timer_stop(s_buzzer_timer);
        ledc_set_freq(kBuzzerMode, kBuzzerTimer, (uint32_t)freq_hz);
        buzzer_set_duty_locked(duty);
        esp_timer_start_once(s_buzzer_timer, (uint64_t)duration_ms * 1000ULL);
    }
    xSemaphoreGive(lmtx);
    return same_gen;
#else
    (void)freq_hz; (void)duration_ms; (void)volume_pct; (void)force_unmute;
    return false;
#endif
}

extern "C" void sticky_buzzer_beep_async(uint32_t ms)
{
    if (ms == 0) return;
    int pat[1] = {(int)(ms > 1500 ? 1500 : ms)};
    sticky_buzzer_play_pattern(pat, 1, 100, false);
}

/* ---- 2. NVS Config (DND / Buzzer Mute / Save Push Images) ---- */
static portMUX_TYPE s_cfg_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_cfg_loaded = false;
static sticky_dnd_cfg_t s_dnd = {false, 23, 7, true};
static bool s_buzzer_muted = false;
static bool s_save_push_images = true;

static void cfg_save_nvs(void)
{
    sticky_dnd_cfg_t dnd_snap{};
    bool bz_snap = false;
    bool save_snap = true;
    portENTER_CRITICAL(&s_cfg_mux);
    dnd_snap = s_dnd;
    bz_snap = s_buzzer_muted;
    save_snap = s_save_push_images;
    portEXIT_CRITICAL(&s_cfg_mux);
#ifdef ESP_PLATFORM
    if (muse_eink_util::ScopedNvsHandle h("sticky_push", NVS_READWRITE); h) {
        bool dirty = false;
        dirty |= muse_nvs_set_u8_if_changed(h, "dnd_en", dnd_snap.enabled ? 1 : 0);
        dirty |= muse_nvs_set_u8_if_changed(h, "dnd_s", dnd_snap.start_hour);
        dirty |= muse_nvs_set_u8_if_changed(h, "dnd_e", dnd_snap.end_hour);
        dirty |= muse_nvs_set_u8_if_changed(h, "dnd_ub", dnd_snap.urgent_bypass ? 1 : 0);
        dirty |= muse_nvs_set_u8_if_changed(h, "bz_mute", bz_snap ? 1 : 0);
        dirty |= muse_nvs_set_u8_if_changed(h, "save_img", save_snap ? 1 : 0);
        if (dirty) nvs_commit(h);
    }
#endif
}

extern "C" void sticky_push_cfg_init(void)
{
    bool loaded = false;
    portENTER_CRITICAL(&s_cfg_mux);
    loaded = s_cfg_loaded;
    portEXIT_CRITICAL(&s_cfg_mux);
    if (loaded) return;
#ifdef ESP_PLATFORM
    nvs_handle_t h = 0;
    esp_err_t err = nvs_open("sticky_push", NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_INITIALIZED) return;
    sticky_dnd_cfg_t dnd = {false, 23, 7, true};
    bool bz = false;
    bool save_img = true;
    if (err == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, "dnd_en", &v) == ESP_OK) dnd.enabled = (v != 0);
        if (nvs_get_u8(h, "dnd_s", &v) == ESP_OK && v < 24) dnd.start_hour = v;
        if (nvs_get_u8(h, "dnd_e", &v) == ESP_OK && v < 24) dnd.end_hour = v;
        if (nvs_get_u8(h, "dnd_ub", &v) == ESP_OK) dnd.urgent_bypass = (v != 0);
        if (nvs_get_u8(h, "bz_mute", &v) == ESP_OK) bz = (v != 0);
        if (nvs_get_u8(h, "save_img", &v) == ESP_OK) save_img = (v != 0);
        nvs_close(h);
    }
    portENTER_CRITICAL(&s_cfg_mux);
    if (!s_cfg_loaded) {
        s_dnd = dnd;
        s_buzzer_muted = bz;
        s_save_push_images = save_img;
        s_cfg_loaded = true;
    }
    portEXIT_CRITICAL(&s_cfg_mux);
#else
    portENTER_CRITICAL(&s_cfg_mux);
    s_cfg_loaded = true;
    portEXIT_CRITICAL(&s_cfg_mux);
#endif
}

extern "C" void sticky_dnd_get(sticky_dnd_cfg_t *out)
{
    sticky_push_cfg_init();
    if (!out) return;
    portENTER_CRITICAL(&s_cfg_mux);
    *out = s_dnd;
    portEXIT_CRITICAL(&s_cfg_mux);
}

extern "C" void sticky_dnd_set(const sticky_dnd_cfg_t *cfg)
{
    if (!cfg) return;
    sticky_push_cfg_init();
    sticky_dnd_cfg_t next = *cfg;
    if (next.start_hour >= 24) next.start_hour = 23;
    if (next.end_hour >= 24) next.end_hour = 7;
    portENTER_CRITICAL(&s_cfg_mux);
    s_dnd = next;
    portEXIT_CRITICAL(&s_cfg_mux);
    cfg_save_nvs();
}

extern "C" bool sticky_dnd_is_active(void)
{
    sticky_push_cfg_init();
    sticky_dnd_cfg_t dnd{};
    portENTER_CRITICAL(&s_cfg_mux);
    dnd = s_dnd;
    portEXIT_CRITICAL(&s_cfg_mux);
    if (!dnd.enabled) return false;
    struct tm ltm = {};
    if (!muse_clock_local(&ltm)) return false;
    int hr = ltm.tm_hour;
    if (dnd.start_hour == dnd.end_hour) return true;
    if (dnd.start_hour < dnd.end_hour) {
        return hr >= dnd.start_hour && hr < dnd.end_hour;
    }
    return hr >= dnd.start_hour || hr < dnd.end_hour;
}

extern "C" bool sticky_settings_buzzer_muted(void)
{
    sticky_push_cfg_init();
    portENTER_CRITICAL(&s_cfg_mux);
    bool v = s_buzzer_muted;
    portEXIT_CRITICAL(&s_cfg_mux);
    return v;
}

extern "C" void sticky_settings_set_buzzer_muted(bool muted)
{
    sticky_push_cfg_init();
    portENTER_CRITICAL(&s_cfg_mux);
    s_buzzer_muted = muted;
    portEXIT_CRITICAL(&s_cfg_mux);
    cfg_save_nvs();
}

extern "C" bool sticky_settings_save_push_images(void)
{
    sticky_push_cfg_init();
    portENTER_CRITICAL(&s_cfg_mux);
    bool v = s_save_push_images;
    portEXIT_CRITICAL(&s_cfg_mux);
    return v;
}

extern "C" void sticky_settings_set_save_push_images(bool save)
{
    sticky_push_cfg_init();
    portENTER_CRITICAL(&s_cfg_mux);
    s_save_push_images = save;
    portEXIT_CRITICAL(&s_cfg_mux);
    cfg_save_nvs();
}

/* ---- 3. UTF-8 Sanitizer ---- */
extern "C" void sticky_sanitize_utf8(const char *src, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0) return;
    dst[0] = '\0';
    if (!src) return;

    size_t out = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && out + 1 < dst_cap) {
        unsigned char c = *p;
        if (c < 0x80u) {
            if (c == '\r') {
                ++p;
                continue;
            }
            if (c == '\n' || c == '\t' || (c >= 0x20u && c != 0x7Fu)) {
                dst[out++] = (char)c;
            }
            ++p;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (p[1] && (p[1] & 0xC0u) == 0x80u) {
                uint32_t cp = ((uint32_t)(c & 0x1Fu) << 6) | (p[1] & 0x3Fu);
                if (cp >= 0x80u && out + 2 < dst_cap) {
                    dst[out++] = (char)p[0];
                    dst[out++] = (char)p[1];
                }
                p += 2;
            } else {
                dst[out++] = '?';
                ++p;
            }
        } else if ((c & 0xF0u) == 0xE0u) {
            if (p[1] && p[2] && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
                uint32_t cp = ((uint32_t)(c & 0x0Fu) << 12) |
                              ((uint32_t)(p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
                if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu) && out + 3 < dst_cap) {
                    dst[out++] = (char)p[0];
                    dst[out++] = (char)p[1];
                    dst[out++] = (char)p[2];
                }
                p += 3;
            } else {
                dst[out++] = '?';
                ++p;
            }
        } else if ((c & 0xF8u) == 0xF0u) {
            /* 4-byte UTF-8 (mostly Emoji): replace with clean ASCII/BMP fallback so CJK font never crashes */
            if (p[1] && p[2] && p[3] &&
                (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) {
                static const char kFallback[] = "\xE2\x96\xA1"; /* U+25A1 white square */
                if (out + 3 < dst_cap) {
                    memcpy(dst + out, kFallback, 3);
                    out += 3;
                }
                p += 4;
            } else {
                dst[out++] = '?';
                ++p;
            }
        } else {
            dst[out++] = '?';
            ++p;
        }
    }
    dst[out] = '\0';
}

/* ---- 4. Flash-First 4-Gray Image Cache (/storage/push_img) & Sleep Wallpaper ---- */
static constexpr uint32_t kG4Magic = 0x34475453u; /* "STG4" */
static constexpr const char *kPushImgDir = "/storage/push_img";
static constexpr const char *kSdImgDir = "/sdcard/muse/images";
static constexpr const char *kWallpaperPath = "/storage/sleep_art/sleep_art.g4";
static constexpr int kMaxFlashPushImages = 4;

struct G4Header {
    uint32_t magic;
    uint16_t width;
    uint16_t height;
    uint32_t ts;
    uint32_t crc32;
};

static uint32_t calc_crc32(const uint8_t *data, size_t len)
{
#ifdef ESP_PLATFORM
    return esp_crc32_le(0, data, len);
#else
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
#endif
}

static bool write_g4_atomic(const char *path, const uint8_t *bits, int w, int h, int64_t ts)
{
    if (!path || !bits || w <= 0 || h <= 0) return false;
    size_t plane = (size_t)((w + 7) / 8) * (size_t)h;
    size_t data_len = 2u * plane;

    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;

    G4Header hdr{};
    hdr.magic = kG4Magic;
    hdr.width = (uint16_t)w;
    hdr.height = (uint16_t)h;
    hdr.ts = (uint32_t)(ts > 0 ? ts : (int64_t)time(NULL));
    hdr.crc32 = calc_crc32(bits, data_len);

    bool ok = (fwrite(&hdr, 1, sizeof(hdr), f) == sizeof(hdr)) &&
              (fwrite(bits, 1, data_len, f) == data_len);
    if (!fflush_fsync_close(f)) ok = false;
    if (!ok) {
        unlink(tmp);
        return false;
    }
    return atomic_replace_from_tmp(tmp, path);
}

static void prune_flash_push_images(void)
{
    DIR *d = opendir(kPushImgDir);
    if (!d) return;
    char names[24][48];
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != nullptr && count < 24) {
        if (strncmp(ent->d_name, "p_", 2) == 0 && strstr(ent->d_name, ".g4")) {
            snprintf(names[count++], sizeof(names[0]), "%.47s", ent->d_name);
        }
    }
    closedir(d);
    if (count <= kMaxFlashPushImages) return;

    /* Simple bubble sort ascending by filename (p_<ts>.g4 -> oldest first) */
    for (int i = 0; i < count - 1; ++i) {
        for (int j = i + 1; j < count; ++j) {
            if (strcmp(names[i], names[j]) > 0) {
                char tmp[48];
                memcpy(tmp, names[i], sizeof(tmp));
                memcpy(names[i], names[j], sizeof(tmp));
                memcpy(names[j], tmp, sizeof(tmp));
            }
        }
    }
    int to_del = count - kMaxFlashPushImages;
    for (int i = 0; i < to_del; ++i) {
        char p[96];
        snprintf(p, sizeof(p), "%s/%.47s", kPushImgDir, names[i]);
        unlink(p);
    }
}

extern "C" bool sticky_push_save_image_bits(const uint8_t *bits, int w, int h, int64_t ts,
                                            char *out_path, size_t out_cap)
{
    if (!sticky_settings_save_push_images() || !bits || w <= 0 || h <= 0) return false;
    sticky_flash_assets::ensureDirs();
    mkdir(kPushImgDir, 0755);

    static uint32_t s_seq = 0;
    int64_t now_ts = ts > 0 ? ts : (int64_t)time(NULL);
    if (now_ts < 1700000000LL) {
        /* Mix monotonic microsecond uptime so pre-NTP reboots never collide on p_0000000001_xx.g4 */
        uint32_t boot_salt = (uint32_t)(esp_timer_get_time() & 0x0FFFFFFFULL);
        now_ts = (int64_t)boot_salt + (int64_t)(++s_seq);
    }
    char path[96];
    snprintf(path, sizeof(path), "%s/p_%010llu_%02u.g4", kPushImgDir,
             (unsigned long long)now_ts, (unsigned)(++s_seq % 100u));
    if (!write_g4_atomic(path, bits, w, h, now_ts)) return false;
    prune_flash_push_images();
    if (out_path && out_cap > 0) snprintf(out_path, out_cap, "%s", path);
    ESP_LOGI(TAG, "Saved push image to %s (%dx%d)", path, w, h);
    return true;
}

extern "C" bool sticky_push_pin_wallpaper_bits(const uint8_t *bits, int w, int h, int64_t ts)
{
    if (!bits || w <= 0 || h <= 0) return false;
    sticky_flash_assets::ensureDirs();
    bool ok = write_g4_atomic(kWallpaperPath, bits, w, h, ts);
    if (ok) ESP_LOGI(TAG, "Pinned sleep wallpaper to %s (%dx%d)", kWallpaperPath, w, h);
    return ok;
}

extern "C" bool sticky_push_load_image_bits(const char *path, uint8_t **out_bits, int *out_w, int *out_h)
{
    if (!path || !out_bits) return false;
    *out_bits = nullptr;
    sticky_flash_assets::ensureMounted();
    FILE *f = fopen(path, "rb");
    if (!f) return false;

    G4Header hdr{};
    if (fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr) || hdr.magic != kG4Magic ||
        hdr.width == 0 || hdr.height == 0 || hdr.width > 1024 || hdr.height > 1024) {
        fclose(f);
        return false;
    }
    size_t plane = (size_t)((hdr.width + 7) / 8) * (size_t)hdr.height;
    size_t data_len = 2u * plane;
#ifdef ESP_PLATFORM
    uint8_t *buf = (uint8_t *)muse_eink_util::psram_malloc(data_len);
#else
    uint8_t *buf = (uint8_t *)malloc(data_len);
#endif
    if (!buf) {
        fclose(f);
        return false;
    }
    bool ok = (fread(buf, 1, data_len, f) == data_len) &&
              (calc_crc32(buf, data_len) == hdr.crc32);
    fclose(f);
    if (!ok) {
        free(buf);
        return false;
    }
    *out_bits = buf;
    if (out_w) *out_w = hdr.width;
    if (out_h) *out_h = hdr.height;
    return true;
}

extern "C" bool sticky_push_has_wallpaper(void)
{
    return sticky_flash_assets::fileExists(kWallpaperPath);
}

extern "C" int sticky_push_list_images(char out_paths[][96], int64_t out_ts[], int max_items)
{
    if (!out_paths || max_items <= 0) return 0;
#ifdef ESP_PLATFORM
    sticky_flash_assets::ensureMounted();
    DIR *d = opendir(kPushImgDir);
    if (!d) return 0;
    char names[24][48];
    int count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != nullptr && count < 24) {
        size_t len = strlen(e->d_name);
        if (len < 4 || len >= 48) continue;
        if (strcmp(e->d_name + len - 3, ".g4") != 0) continue;
        snprintf(names[count], sizeof(names[count]), "%.*s", (int)(sizeof(names[count]) - 1), e->d_name);
        count++;
    }
    closedir(d);
    /* Sort newest-first (descending filename p_<10-digit-ts>_<seq>.g4) */
    for (int i = 0; i < count; ++i) {
        for (int j = i + 1; j < count; ++j) {
            if (strcmp(names[i], names[j]) < 0) {
                char tmp[48];
                memcpy(tmp, names[i], sizeof(tmp));
                memcpy(names[i], names[j], sizeof(names[j]));
                memcpy(names[j], tmp, sizeof(tmp));
            }
        }
    }
    int n = (count < max_items) ? count : max_items;
    for (int i = 0; i < n; ++i) {
        snprintf(out_paths[i], 96, "%s/%.47s", kPushImgDir, names[i]);
        if (out_ts) {
            int64_t ts = 0;
            if (strncmp(names[i], "p_", 2) == 0) {
                ts = (int64_t)strtoll(names[i] + 2, nullptr, 10);
            }
            if (ts <= 0) {
                struct stat st{};
                if (stat(out_paths[i], &st) == 0) ts = (int64_t)st.st_mtime;
            }
            out_ts[i] = ts;
        }
    }
    return n;
#else
    (void)out_ts;
    return 0;
#endif
}

extern "C" bool sticky_push_delete_image(const char *path)
{
    static constexpr const char *kPrefix = "/storage/push_img/";
    static constexpr size_t kPrefixLen = 18;
    if (!path || strncmp(path, kPrefix, kPrefixLen) != 0) return false;
    const char *base = path + kPrefixLen;
    if (!base[0] || base[0] == '.' || strchr(base, '/') != nullptr ||
        strchr(base, '\\') != nullptr || strstr(base, "..") != nullptr) {
        return false;
    }
    const size_t blen = strlen(base);
    if (blen < 4u || blen > 63u || strcmp(base + blen - 3u, ".g4") != 0) {
        return false;
    }
    for (size_t i = 0; i < blen; ++i) {
        const unsigned char c = static_cast<unsigned char>(base[i]);
        if (c < 0x20u || c == 0x7Fu) return false;
    }
#ifdef ESP_PLATFORM
    sticky_flash_assets::ensureMounted();
    return (unlink(path) == 0);
#else
    return false;
#endif
}

extern "C" bool sticky_push_pin_wallpaper_file(const char *path)
{
    uint8_t *bits = nullptr;
    int w = 0, h = 0;
    if (!sticky_push_load_image_bits(path, &bits, &w, &h) || !bits) return false;
    bool ok = sticky_push_pin_wallpaper_bits(bits, w, h, (int64_t)time(NULL));
    free(bits);
    return ok;
}

extern "C" int sticky_push_clear_images(bool include_wallpaper)
{
    int removed = 0;
    sticky_flash_assets::ensureMounted();
    DIR *d = opendir(kPushImgDir);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != nullptr) {
            if (ent->d_name[0] == '.') continue;
            char p[96];
            snprintf(p, sizeof(p), "%s/%.60s", kPushImgDir, ent->d_name);
            if (unlink(p) == 0) ++removed;
        }
        closedir(d);
    }
    if (include_wallpaper && unlink(kWallpaperPath) == 0) ++removed;
    ESP_LOGI(TAG, "Cleared %d cached push images (wallpaper=%d)", removed, (int)include_wallpaper);
    return removed;
}

/* ---- 5. Conditional Cold Sync: Flash /storage -> SD /sdcard/muse ---- */
static bool copy_file_atomic_psram(const char *src_path, const char *dst_path, bool force_overwrite = false)
{
    struct stat st_src{}, st_dst{};
    if (stat(src_path, &st_src) != 0) return false;
    if (!force_overwrite && stat(dst_path, &st_dst) == 0 && st_dst.st_size == st_src.st_size &&
        st_src.st_mtime > 0 && st_dst.st_mtime >= st_src.st_mtime) {
        return false; /* up to date */
    }

    FILE *sf = fopen(src_path, "rb");
    if (!sf) return false;
    char tmp[160];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", dst_path);
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) {
        fclose(sf);
        return false;
    }
    FILE *df = fopen(tmp, "wb");
    if (!df) {
        fclose(sf);
        return false;
    }
#ifdef ESP_PLATFORM
    uint8_t *buf = (uint8_t *)muse_eink_util::psram_malloc(4096);
#else
    uint8_t *buf = (uint8_t *)malloc(4096);
#endif
    if (!buf) {
        fclose(sf);
        fclose(df);
        unlink(tmp);
        return false;
    }
    bool ok = true;
    size_t n;
    while ((n = fread(buf, 1, 4096, sf)) > 0) {
        if (fwrite(buf, 1, n, df) != n) {
            ok = false;
            break;
        }
    }
    if (ferror(sf)) ok = false;
#ifdef ESP_PLATFORM
    heap_caps_free(buf);
#else
    free(buf);
#endif
    fclose(sf);
    if (!fflush_fsync_close(df)) ok = false;
    if (!ok) {
        unlink(tmp);
        return false;
    }
    return atomic_replace_from_tmp(tmp, dst_path);
}

extern "C" int sticky_push_sync_to_sd(bool force)
{
    static int64_t s_last_sync_us = 0;
#ifdef ESP_PLATFORM
    int64_t now_us = esp_timer_get_time();
    if (!force && s_last_sync_us != 0 && (now_us - s_last_sync_us) < 300LL * 1000000LL) {
        return 0; /* rate-limit to every 5 min unless forced */
    }
    s_last_sync_us = now_us;
#else
    (void)force;
#endif
    struct stat st{};
    if (stat("/sdcard", &st) != 0) return 0; /* cardless: silently skip */

    sticky_flash_assets::ensureMounted();
    mkdir("/sdcard/muse", 0775);
    mkdir(kSdImgDir, 0775);
    mkdir("/sdcard/muse/wallpapers", 0775);
    mkdir("/sdcard/muse/history", 0775);

    int copied = 0;
    DIR *d = opendir(kPushImgDir);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != nullptr) {
            if (!strstr(ent->d_name, ".g4")) continue;
            char sp[96], dp[128];
            snprintf(sp, sizeof(sp), "%s/%.60s", kPushImgDir, ent->d_name);
            snprintf(dp, sizeof(dp), "%s/%.60s", kSdImgDir, ent->d_name);
            if (copy_file_atomic_psram(sp, dp, false)) ++copied;
        }
        closedir(d);
    }
    if (sticky_push_has_wallpaper()) {
        const char *sd_wp = "/sdcard/muse/wallpapers/sleep_art.g4";
        bool wp_changed = true;
        struct stat st_f{}, st_s{};
        if (stat(kWallpaperPath, &st_f) == 0 && stat(sd_wp, &st_s) == 0 && st_f.st_size == st_s.st_size &&
            st_f.st_size >= (off_t)sizeof(G4Header)) {
            G4Header hf{}, hs{};
            FILE *ff = fopen(kWallpaperPath, "rb");
            FILE *fs = fopen(sd_wp, "rb");
            if (ff && fs &&
                fread(&hf, 1, sizeof(hf), ff) == sizeof(hf) &&
                fread(&hs, 1, sizeof(hs), fs) == sizeof(hs) &&
                hf.magic == hs.magic && hf.width == hs.width && hf.height == hs.height &&
                hf.ts == hs.ts && hf.crc32 == hs.crc32) {
                wp_changed = false;
            }
            if (ff) fclose(ff);
            if (fs) fclose(fs);
        }
        if (wp_changed && copy_file_atomic_psram(kWallpaperPath, sd_wp, true)) ++copied;
    }
    if (copied > 0) ESP_LOGI(TAG, "Cold-synced %d files from Flash /storage to /sdcard/muse", copied);
    return copied;
}

/* ---- 6. Storage Info ---- */
extern "C" void sticky_storage_get_info(sticky_storage_info_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
#ifdef ESP_PLATFORM
    if (sticky_flash_assets::ensureMounted()) {
        size_t total = 0, used = 0;
        if (esp_littlefs_info(sticky_flash_assets::kLfsPartLabel, &total, &used) == ESP_OK) {
            out->littlefs_mounted = true;
            out->littlefs_total_bytes = total;
            out->littlefs_free_bytes = (total >= used) ? (total - used) : 0;
        }
    }
    struct stat st{};
    if (stat("/sdcard", &st) == 0) {
        uint64_t total = 0, free_b = 0;
        if (esp_vfs_fat_info("/sdcard", &total, &free_b) == ESP_OK) {
            out->sd_present = true;
            out->sd_total_bytes = total;
            out->sd_free_bytes = free_b;
        }
    }
#endif
}

/* ---- 7. Extended Settings & Quick Replies (NVS) ---- */
static int s_ext_sleep_timeout_s = 600;
static int s_ext_wakeup_min = 60;
static int s_ext_sensors_iv_s = 300;
static float s_ext_alert_temp = 0.0f;
static float s_ext_alert_hum = 0.0f;
static int s_ext_kb_cand = 5;
static bool s_ext_kb_fuzzy = true;
static bool s_ext_kb_learn = true;
static bool s_ext_lan_discover = false;
static portMUX_TYPE s_ext_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_ext_mtx = nullptr;
static bool s_ext_loaded = false;

static void ext_cfg_ensure_locked(void)
{
    if (s_ext_loaded) return;
#ifdef ESP_PLATFORM
    nvs_handle_t h = 0;
    esp_err_t err = nvs_open("sticky_push", NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_INITIALIZED) return;
    int sleep_to = s_ext_sleep_timeout_s;
    int wk_min = s_ext_wakeup_min;
    int sen_iv = s_ext_sensors_iv_s;
    float al_tmp = s_ext_alert_temp;
    float al_hum = s_ext_alert_hum;
    int kb_cnd = s_ext_kb_cand;
    bool kb_fuz = s_ext_kb_fuzzy;
    bool kb_lrn = s_ext_kb_learn;
    bool lan_dsc = s_ext_lan_discover;
    if (err == ESP_OK) {
        int32_t iv = 0;
        uint8_t bv = 0;
        if (nvs_get_i32(h, "slp_to", &iv) == ESP_OK && iv >= 30) sleep_to = iv;
        if (nvs_get_i32(h, "wk_min", &iv) == ESP_OK && iv >= 0) wk_min = iv;
        if (nvs_get_i32(h, "sen_iv", &iv) == ESP_OK && iv >= 10) sen_iv = iv;
        if (nvs_get_i32(h, "al_tmp", &iv) == ESP_OK) al_tmp = iv / 10.0f;
        if (nvs_get_i32(h, "al_hum", &iv) == ESP_OK) al_hum = iv / 10.0f;
        if (nvs_get_i32(h, "kb_cnd", &iv) == ESP_OK && iv >= 3 && iv <= 9) kb_cnd = iv;
        if (nvs_get_u8(h, "kb_fuz", &bv) == ESP_OK) kb_fuz = (bv != 0);
        if (nvs_get_u8(h, "kb_lrn", &bv) == ESP_OK) kb_lrn = (bv != 0);
        if (nvs_get_u8(h, "lan_dsc", &bv) == ESP_OK) lan_dsc = (bv != 0);
        nvs_close(h);
    }
    s_ext_sleep_timeout_s = sleep_to;
    s_ext_wakeup_min = wk_min;
    s_ext_sensors_iv_s = sen_iv;
    s_ext_alert_temp = al_tmp;
    s_ext_alert_hum = al_hum;
    s_ext_kb_cand = kb_cnd;
    s_ext_kb_fuzzy = kb_fuz;
    s_ext_kb_learn = kb_lrn;
    s_ext_lan_discover = lan_dsc;
    s_ext_loaded = true;
#else
    s_ext_loaded = true;
#endif
}

static void ext_cfg_save_locked(void)
{
#ifdef ESP_PLATFORM
    if (muse_eink_util::ScopedNvsHandle h("sticky_push", NVS_READWRITE); h) {
        bool dirty = false;
        dirty |= muse_nvs_set_i32_if_changed(h, "slp_to", s_ext_sleep_timeout_s);
        dirty |= muse_nvs_set_i32_if_changed(h, "wk_min", s_ext_wakeup_min);
        dirty |= muse_nvs_set_i32_if_changed(h, "sen_iv", s_ext_sensors_iv_s);
        dirty |= muse_nvs_set_i32_if_changed(h, "al_tmp", (int32_t)(s_ext_alert_temp * 10.0f));
        dirty |= muse_nvs_set_i32_if_changed(h, "al_hum", (int32_t)(s_ext_alert_hum * 10.0f));
        dirty |= muse_nvs_set_i32_if_changed(h, "kb_cnd", s_ext_kb_cand);
        dirty |= muse_nvs_set_u8_if_changed(h, "kb_fuz", s_ext_kb_fuzzy ? 1 : 0);
        dirty |= muse_nvs_set_u8_if_changed(h, "kb_lrn", s_ext_kb_learn ? 1 : 0);
        dirty |= muse_nvs_set_u8_if_changed(h, "lan_dsc", s_ext_lan_discover ? 1 : 0);
        if (dirty) nvs_commit(h);
    }
#endif
}

extern "C" int sticky_settings_wakeup_interval_min(void)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    return s_ext_wakeup_min;
}
extern "C" int sticky_settings_kb_cand_count(void)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    return s_ext_kb_cand;
}
extern "C" void sticky_settings_set_kb_cand_count(int n)
{
    if (n < 3) n = 3;
    if (n > 8) n = 8;
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    s_ext_kb_cand = n;
    ext_cfg_save_locked();
}
extern "C" bool sticky_settings_kb_fuzzy_tone(void)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    return s_ext_kb_fuzzy;
}
extern "C" void sticky_settings_set_kb_fuzzy_tone(bool on)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    s_ext_kb_fuzzy = on;
    ext_cfg_save_locked();
}
extern "C" bool sticky_settings_kb_learning(void)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    return s_ext_kb_learn;
}
extern "C" void sticky_settings_set_kb_learning(bool on)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    s_ext_kb_learn = on;
    ext_cfg_save_locked();
}
extern "C" bool sticky_settings_lan_discover(void)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    return s_ext_lan_discover;
}
extern "C" void sticky_settings_set_lan_discover(bool on)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    s_ext_lan_discover = on;
    ext_cfg_save_locked();
}
extern "C" int sticky_settings_sensors_interval_s(void)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    return s_ext_sensors_iv_s;
}
extern "C" void sticky_settings_set_sensors_interval_s(int sec)
{
    if (sec < 10) sec = 10;
    if (sec > 3600) sec = 3600;
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    s_ext_sensors_iv_s = sec;
    ext_cfg_save_locked();
}
extern "C" float sticky_settings_alert_temp(void)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    return s_ext_alert_temp;
}
extern "C" void sticky_settings_set_alert_temp(float c)
{
    if (c < 0.0f) c = 0.0f;
    if (c > 80.0f) c = 80.0f;
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    s_ext_alert_temp = c;
    ext_cfg_save_locked();
}
extern "C" float sticky_settings_alert_hum(void)
{
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    return s_ext_alert_hum;
}
extern "C" void sticky_settings_set_alert_hum(float pct)
{
    if (pct < 0.0f) pct = 0.0f;
    if (pct > 100.0f) pct = 100.0f;
    sticky_push_cfg_init();
    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    s_ext_alert_hum = pct;
    ext_cfg_save_locked();
}
extern "C" bool sticky_push_get_fallback_wallpaper(char *out_path, size_t cap)
{
    if (!out_path || cap < 8) return false;
    out_path[0] = '\0';
    /* Tier 1: pinned sleep wallpaper */
    if (sticky_push_has_wallpaper()) {
        strlcpy(out_path, "/storage/sleep_art/sleep_art.g4", cap);
        return true;
    }
    /* Tier 2: newest image in /storage/push_img/ */
    char paths[1][96] = {};
    int64_t ts[1] = {};
    if (sticky_push_list_images(paths, ts, 1) > 0 && paths[0][0]) {
        strlcpy(out_path, paths[0], cap);
        return true;
    }
    /* Tier 3: newest .g4 file in /sdcard/muse/wallpapers/ */
    DIR *dir = opendir("/sdcard/muse/wallpapers");
    if (dir) {
        char best_path[96] = {};
        time_t best_mtime = 0;
        struct dirent *de = nullptr;
        while ((de = readdir(dir)) != nullptr) {
            if (!de->d_name[0] || de->d_name[0] == '.') continue;
            size_t len = strlen(de->d_name);
            if (len < 4 || strcasecmp(de->d_name + len - 3, ".g4") != 0) continue;
            char full[96];
            int nw = snprintf(full, sizeof(full), "/sdcard/muse/wallpapers/%s", de->d_name);
            if (nw <= 0 || (size_t)nw >= sizeof(full)) continue;
            struct stat st{};
            if (stat(full, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
                if (!best_path[0] || st.st_mtime >= best_mtime) {
                    best_mtime = st.st_mtime;
                    strlcpy(best_path, full, sizeof(best_path));
                }
            }
        }
        closedir(dir);
        if (best_path[0]) {
            strlcpy(out_path, best_path, cap);
            return true;
        }
    }
    return false;
}

extern "C" cJSON *sticky_settings_get_json(cJSON *keys_arr)
{
    (void)keys_arr;
    sticky_push_cfg_init();
    int sleep_to = 600, wk_min = 60, sen_iv = 300, kb_cnd = 5;
    float al_tmp = 0.0f, al_hum = 0.0f;
    bool kb_fuz = true, kb_lrn = true, lan_dsc = false;
    {
        SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
        muse_eink_util::ScopedMutex lk(mtx);
        ext_cfg_ensure_locked();
        sleep_to = s_ext_sleep_timeout_s;
        wk_min = s_ext_wakeup_min;
        sen_iv = s_ext_sensors_iv_s;
        al_tmp = s_ext_alert_temp;
        al_hum = s_ext_alert_hum;
        kb_cnd = s_ext_kb_cand;
        kb_fuz = s_ext_kb_fuzzy;
        kb_lrn = s_ext_kb_learn;
        lan_dsc = s_ext_lan_discover;
    }
    sticky_dnd_cfg_t dnd{};
    sticky_dnd_get(&dnd);
    cJSON *root = cJSON_CreateObject();
    cJSON *d = cJSON_AddObjectToObject(root, "dnd");
    cJSON_AddBoolToObject(d, "enabled", dnd.enabled);
    cJSON_AddNumberToObject(d, "start", dnd.start_hour);
    cJSON_AddNumberToObject(d, "end", dnd.end_hour);
    cJSON_AddBoolToObject(d, "urgent_bypass", dnd.urgent_bypass);
#ifdef ESP_PLATFORM
    int live_sleep_s = muse_settings_sleep_s();
    cJSON_AddNumberToObject(root, "sleep_timeout_s", live_sleep_s > 0 ? live_sleep_s : sleep_to);
#else
    cJSON_AddNumberToObject(root, "sleep_timeout_s", sleep_to);
#endif
    cJSON_AddNumberToObject(root, "wakeup_interval_min", wk_min);
    cJSON_AddBoolToObject(root, "buzzer_muted", sticky_settings_buzzer_muted());
    cJSON_AddBoolToObject(root, "save_push_images", sticky_settings_save_push_images());
    cJSON_AddNumberToObject(root, "sensors_interval_s", sen_iv);
    cJSON_AddNumberToObject(root, "alert_temp", al_tmp);
    cJSON_AddNumberToObject(root, "alert_humidity", al_hum);
    cJSON_AddNumberToObject(root, "kb_candidate_count", kb_cnd);
    cJSON_AddBoolToObject(root, "kb_fuzzy_tone", kb_fuz);
    cJSON_AddBoolToObject(root, "kb_learning", kb_lrn);
    cJSON_AddBoolToObject(root, "lan_discover", lan_dsc);
    {
        bool fh_ok = false;
        if (muse_eink_util::ScopedNvsHandle h("sticky_stk", NVS_READONLY); h) {
            size_t len = 0;
            if (nvs_get_str(h, "finnhub_key", nullptr, &len) == ESP_OK && len > 1) fh_ok = true;
        }
        cJSON_AddBoolToObject(root, "finnhub_configured", fh_ok);
    }
    cJSON_AddNumberToObject(root, "usb_temp_offset", (double)sticky_get_usb_temp_offset_c());
    return root;
}

extern "C" bool sticky_settings_set_json(cJSON *params, int *out_applied)
{
    if (!params || !cJSON_IsObject(params)) {
        if (out_applied) *out_applied = 0;
        return false;
    }
    sticky_push_cfg_init();
    int applied = 0;
    cJSON *dnd_j = cJSON_GetObjectItem(params, "dnd");
    if (cJSON_IsObject(dnd_j)) {
        sticky_dnd_cfg_t dnd{};
        sticky_dnd_get(&dnd);
        cJSON *en = cJSON_GetObjectItem(dnd_j, "enabled");
        cJSON *st = cJSON_GetObjectItem(dnd_j, "start");
        cJSON *ed = cJSON_GetObjectItem(dnd_j, "end");
        cJSON *ub = cJSON_GetObjectItem(dnd_j, "urgent_bypass");
        if (cJSON_IsBool(en)) { dnd.enabled = cJSON_IsTrue(en); applied++; }
        if (cJSON_IsNumber(st) && st->valueint >= 0 && st->valueint < 24) { dnd.start_hour = (uint8_t)st->valueint; applied++; }
        if (cJSON_IsNumber(ed) && ed->valueint >= 0 && ed->valueint < 24) { dnd.end_hour = (uint8_t)ed->valueint; applied++; }
        if (cJSON_IsBool(ub)) { dnd.urgent_bypass = cJSON_IsTrue(ub); applied++; }
        sticky_dnd_set(&dnd);
    }
    cJSON *bm = cJSON_GetObjectItem(params, "buzzer_muted");
    if (cJSON_IsBool(bm)) { sticky_settings_set_buzzer_muted(cJSON_IsTrue(bm)); applied++; }
    cJSON *si = cJSON_GetObjectItem(params, "save_push_images");
    if (cJSON_IsBool(si)) { sticky_settings_set_save_push_images(cJSON_IsTrue(si)); applied++; }
    cJSON *uto = cJSON_GetObjectItem(params, "usb_temp_offset");
    if (cJSON_IsNumber(uto)) { sticky_set_usb_temp_offset_c((float)uto->valuedouble); applied++; }

    SemaphoreHandle_t mtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
    muse_eink_util::ScopedMutex lk(mtx);
    ext_cfg_ensure_locked();
    int ext_applied = 0;
    cJSON *st_to = cJSON_GetObjectItem(params, "sleep_timeout_s");
    if (cJSON_IsNumber(st_to) && st_to->valueint >= 30 && st_to->valueint <= 86400) {
        s_ext_sleep_timeout_s = st_to->valueint;
#ifdef ESP_PLATFORM
        muse_settings_set_sleep_s(st_to->valueint);
#endif
        ext_applied++;
    }
    cJSON *wk = cJSON_GetObjectItem(params, "wakeup_interval_min");
    if (cJSON_IsNumber(wk) && wk->valueint >= 0 && wk->valueint <= 1440) {
        s_ext_wakeup_min = wk->valueint; ext_applied++;
    }
    cJSON *siv = cJSON_GetObjectItem(params, "sensors_interval_s");
    if (!cJSON_IsNumber(siv)) siv = cJSON_GetObjectItem(params, "interval_s");
    if (cJSON_IsNumber(siv) && siv->valueint >= 10 && siv->valueint <= 86400) {
        s_ext_sensors_iv_s = siv->valueint; ext_applied++;
    }
    cJSON *at = cJSON_GetObjectItem(params, "alert_temp");
    if (cJSON_IsNumber(at)) { s_ext_alert_temp = (float)at->valuedouble; ext_applied++; }
    cJSON *ah = cJSON_GetObjectItem(params, "alert_humidity");
    if (cJSON_IsNumber(ah)) { s_ext_alert_hum = (float)ah->valuedouble; ext_applied++; }
    cJSON *kc = cJSON_GetObjectItem(params, "kb_candidate_count");
    if (!cJSON_IsNumber(kc)) kc = cJSON_GetObjectItem(params, "candidate_count");
    if (cJSON_IsNumber(kc) && kc->valueint >= 3 && kc->valueint <= 9) { s_ext_kb_cand = kc->valueint; ext_applied++; }
    cJSON *kf = cJSON_GetObjectItem(params, "kb_fuzzy_tone");
    if (!cJSON_IsBool(kf)) kf = cJSON_GetObjectItem(params, "fuzzy_tone");
    if (cJSON_IsBool(kf)) { s_ext_kb_fuzzy = cJSON_IsTrue(kf); ext_applied++; }
    cJSON *fhk = cJSON_GetObjectItem(params, "finnhub_key");
    if (cJSON_IsString(fhk) && fhk->valuestring) {
        const char *kv = fhk->valuestring;
        size_t klen = strlen(kv);
        bool clean = (klen <= 96);
        for (size_t i = 0; i < klen && clean; i++) {
            unsigned char ch = (unsigned char)kv[i];
            if (ch <= 0x20 || ch >= 0x7f || ch == '&' || ch == '#' || ch == '?' || ch == '/' || ch == '\\') {
                clean = false;
            }
        }
        if (clean) {
            if (muse_eink_util::ScopedNvsHandle h("sticky_stk", NVS_READWRITE); h) {
                if (klen == 0) nvs_erase_key(h, "finnhub_key");
                else nvs_set_str(h, "finnhub_key", kv);
                nvs_commit(h);
                applied++;
            }
        }
    }
    cJSON *kl = cJSON_GetObjectItem(params, "kb_learning");
    if (!cJSON_IsBool(kl)) kl = cJSON_GetObjectItem(params, "learning");
    if (cJSON_IsBool(kl)) { s_ext_kb_learn = cJSON_IsTrue(kl); ext_applied++; }
    cJSON *ld = cJSON_GetObjectItem(params, "lan_discover");
    if (cJSON_IsBool(ld)) { s_ext_lan_discover = cJSON_IsTrue(ld); ext_applied++; }
    if (ext_applied > 0) ext_cfg_save_locked();
    applied += ext_applied;
    if (out_applied) *out_applied = applied;
    return true;
}

extern "C" cJSON *sticky_quick_reply_get_json(void)
{
    cJSON *arr = nullptr;
#ifdef ESP_PLATFORM
    if (muse_eink_util::ScopedNvsHandle h("sticky_qr", NVS_READONLY); h) {
        size_t len = 0;
        if (nvs_get_str(h, "items", nullptr, &len) == ESP_OK && len > 2 && len <= 1024) {
            char *buf = (char *)malloc(len);
            if (buf) {
                if (nvs_get_str(h, "items", buf, &len) == ESP_OK) {
                    arr = cJSON_Parse(buf);
                }
                free(buf);
            }
        }
    }
#endif
    if (!arr || !cJSON_IsArray(arr)) {
        if (arr) cJSON_Delete(arr);
        arr = cJSON_CreateArray();
        const char *defs[] = {"收到", "好的", "稍後回覆", "今天天氣如何？", "幫我整理待辦"};
        for (size_t i = 0; i < sizeof(defs)/sizeof(defs[0]); i++) {
            cJSON_AddItemToArray(arr, cJSON_CreateString(defs[i]));
        }
    }
    return arr;
}

extern "C" bool sticky_quick_reply_set_json(cJSON *items_arr, const char **err_msg)
{
    if (!items_arr || !cJSON_IsArray(items_arr)) {
        if (err_msg) *err_msg = "items must be an array";
        return false;
    }
    int n = cJSON_GetArraySize(items_arr);
    if (n > 12) {
        if (err_msg) *err_msg = "max 12 items allowed";
        return false;
    }
    cJSON *clean = cJSON_CreateArray();
    if (!clean) {
        if (err_msg) *err_msg = "out of memory";
        return false;
    }
    for (int i = 0; i < n; i++) {
        cJSON *it = cJSON_GetArrayItem(items_arr, i);
        if (!cJSON_IsString(it) || !it->valuestring || !it->valuestring[0]) continue;
        char tmp[128];
        sticky_sanitize_utf8(it->valuestring, tmp, sizeof(tmp));
        /* cap to 32 UTF-8 codepoints safely */
        int cp = 0;
        size_t p = 0;
        while (tmp[p] && cp < 32) {
            uint8_t c = (uint8_t)tmp[p];
            size_t cl = ((c & 0x80) == 0) ? 1 : (((c & 0xE0) == 0xC0) ? 2 : (((c & 0xF0) == 0xE0) ? 3 : 4));
            size_t step = 0;
            while (step < cl && tmp[p + step]) step++;
            if (step == 0) break;
            p += step;
            cp++;
        }
        if (p < sizeof(tmp)) tmp[p] = '\0';
        cJSON_AddItemToArray(clean, cJSON_CreateString(tmp));
    }
    char *printed = cJSON_PrintUnformatted(clean);
    cJSON_Delete(clean);
    if (!printed) {
        if (err_msg) *err_msg = "out of memory";
        return false;
    }
    if (strlen(printed) >= 1024) {
        free(printed);
        if (err_msg) *err_msg = "serialized quick replies exceed 1024B limit";
        return false;
    }
    bool ok = false;
#ifdef ESP_PLATFORM
    if (muse_eink_util::ScopedNvsHandle h("sticky_qr", NVS_READWRITE); h) {
        ok = (nvs_set_str(h, "items", printed) == ESP_OK && nvs_commit(h) == ESP_OK);
    }
#endif
    free(printed);
    if (!ok && err_msg) *err_msg = "nvs write failed";
    if (ok) muse_eink_taurus_reload_quick_reply();
    return ok;
}

/* ---- 8. PSRAM Diagnostic Log & Sensors History ---- */
#ifdef ESP_PLATFORM
static portMUX_TYPE s_diag_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_sen_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_sen_mtx = nullptr;
EXT_RAM_BSS_ATTR static char s_diag_ring[32][96];
EXT_RAM_BSS_ATTR static uint32_t s_diag_seq = 0;

struct StickySensorPt { int64_t ts; float temp; float hum; };
EXT_RAM_BSS_ATTR static StickySensorPt s_sen_ring[288];
EXT_RAM_BSS_ATTR static uint32_t s_sen_count = 0;
EXT_RAM_BSS_ATTR static uint32_t s_sen_head = 0;
EXT_RAM_BSS_ATTR static int64_t s_sen_last_ts = 0;
static int64_t s_sen_last_alert_ts = 0;
#endif

extern "C" void sticky_diag_log(const char *level, const char *msg)
{
#ifdef ESP_PLATFORM
    if (!msg) return;
    int64_t up = esp_timer_get_time() / 1000000LL;
    char line[96];
    snprintf(line, sizeof(line), "[%llds][%s] %.72s",
             (long long)up, level ? level : "I", msg);
    portENTER_CRITICAL(&s_diag_mux);
    uint32_t idx = s_diag_seq % 32;
    s_diag_seq++;
    memcpy(s_diag_ring[idx], line, sizeof(line));
    portEXIT_CRITICAL(&s_diag_mux);
#else
    (void)level; (void)msg;
#endif
}

extern "C" cJSON *sticky_device_log_json(int lines, const char *level_filter)
{
    cJSON *arr = cJSON_CreateArray();
#ifdef ESP_PLATFORM
    if (lines <= 0 || lines > 32) lines = 32;
    char (*snap)[96] = static_cast<char (*)[96]>(muse_eink_util::psram_calloc(32, 96));
    if (!snap) snap = static_cast<char (*)[96]>(calloc(32, 96));
    if (!snap) return arr;
    uint32_t got = 0;
    portENTER_CRITICAL(&s_diag_mux);
    uint32_t avail = s_diag_seq < 32 ? s_diag_seq : 32;
    uint32_t want = ((uint32_t)lines > avail) ? avail : (uint32_t)lines;
    uint32_t start = (s_diag_seq >= want) ? (s_diag_seq - want) : 0;
    for (uint32_t s = start; s < s_diag_seq && got < 32; s++) {
        memcpy(snap[got++], s_diag_ring[s % 32], 96);
    }
    portEXIT_CRITICAL(&s_diag_mux);
    for (uint32_t i = 0; i < got; i++) {
        const char *line = snap[i];
        if (!line[0]) continue;
        if (level_filter && level_filter[0]) {
            char pat[16];
            snprintf(pat, sizeof(pat), "[%.8s]", level_filter);
            if (!strstr(line, pat)) continue;
        }
        cJSON_AddItemToArray(arr, cJSON_CreateString(line));
    }
    free(snap);
#else
    (void)lines; (void)level_filter;
#endif
    return arr;
}

static bool s_sen_preloaded = false;

static void sensors_preload_from_sd_locked(void)
{
#ifdef ESP_PLATFORM
    if (s_sen_preloaded) return;
    s_sen_preloaded = true;
    struct stat st{};
    if (stat("/sdcard/muse/logs/sensors.csv", &st) != 0) return;
    FILE *fp = fopen("/sdcard/muse/logs/sensors.csv", "r");
    if (!fp) return;
    char line[96];
    while (fgets(line, sizeof(line), fp)) {
        long long ts = 0;
        float tc = 0.0f, rh = 0.0f;
        if (sscanf(line, "%lld,%f,%f", &ts, &tc, &rh) == 3 && ts > 0) {
            s_sen_ring[s_sen_head] = {(int64_t)ts, tc, rh};
            s_sen_head = (s_sen_head + 1) % 288;
            if (s_sen_count < 288) s_sen_count++;
            if ((int64_t)ts > s_sen_last_ts) s_sen_last_ts = (int64_t)ts;
        }
    }
    fclose(fp);
#endif
}

extern "C" void sticky_sensors_record(float temp_c, float hum_pct)
{
#ifdef ESP_PLATFORM
    sticky_push_cfg_init();
    int sen_iv = 300;
    float alert_temp = 0.0f;
    float alert_hum = 0.0f;
    {
        SemaphoreHandle_t emtx = muse_eink_util::ensure_mutex(s_ext_mtx, s_ext_init_mux);
        muse_eink_util::ScopedMutex elk(emtx);
        ext_cfg_ensure_locked();
        sen_iv = s_ext_sensors_iv_s;
        alert_temp = s_ext_alert_temp;
        alert_hum = s_ext_alert_hum;
    }
    muse_eink_util::ensure_mutex(s_sen_mtx, s_sen_init_mux);
    if (!s_sen_mtx || xSemaphoreTake(s_sen_mtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    sensors_preload_from_sd_locked();
    int64_t now = (int64_t)time(NULL);
    if (now < 1700000000LL) now = esp_timer_get_time() / 1000000LL;
    if (s_sen_last_ts != 0 && now >= s_sen_last_ts && (now - s_sen_last_ts) < sen_iv) {
        xSemaphoreGive(s_sen_mtx);
        return;
    }
    s_sen_last_ts = now;
    s_sen_ring[s_sen_head] = {now, temp_c, hum_pct};
    s_sen_head = (s_sen_head + 1) % 288;
    if (s_sen_count < 288) s_sen_count++;

    bool alert_hit = (alert_temp > 0.0f && temp_c >= alert_temp) ||
                     (alert_hum > 0.0f && hum_pct >= alert_hum);
    bool emit_alert = false;
    if (alert_hit && (s_sen_last_alert_ts == 0 || (now - s_sen_last_alert_ts) >= 900)) {
        s_sen_last_alert_ts = now;
        emit_alert = true;
    }

    struct stat st{};
    if (stat("/sdcard", &st) == 0) {
        ensure_dir("/sdcard/muse");
        ensure_dir("/sdcard/muse/logs");
        struct stat sct{};
        if (stat("/sdcard/muse/logs/sensors.csv", &sct) == 0 && sct.st_size >= (1024 * 1024)) {
            remove("/sdcard/muse/logs/sensors.csv.1");
            rename("/sdcard/muse/logs/sensors.csv", "/sdcard/muse/logs/sensors.csv.1");
        }
        FILE *fp = fopen("/sdcard/muse/logs/sensors.csv", "a");
        if (fp) {
            fprintf(fp, "%lld,%.2f,%.2f\n", (long long)now, temp_c, hum_pct);
            fclose(fp);
        }
    }
    xSemaphoreGive(s_sen_mtx);

    if (emit_alert) {
        char amsg[72];
        snprintf(amsg, sizeof(amsg), "sensor alert: %.1fC / %.1f%%RH", temp_c, hum_pct);
        sticky_diag_log("W", amsg);
        if (!sticky_dnd_is_active()) {
            sticky_buzzer_beep_async(80);
        }
    }
#else
    (void)temp_c; (void)hum_pct;
#endif
}

extern "C" cJSON *sticky_sensors_history_json(int hours, int interval_s)
{
    cJSON *arr = cJSON_CreateArray();
#ifdef ESP_PLATFORM
    muse_eink_util::ensure_mutex(s_sen_mtx, s_sen_init_mux);
    if (!s_sen_mtx || xSemaphoreTake(s_sen_mtx, pdMS_TO_TICKS(200)) != pdTRUE) return arr;
    sensors_preload_from_sd_locked();
    if (hours <= 0) hours = 24;
    if (interval_s < 0) interval_s = 0;
    int64_t now = (int64_t)time(NULL);
    int64_t cutoff = (now >= 1700000000LL) ? (now - (int64_t)hours * 3600LL) : 0;
    int64_t last_emit = 0;
    uint32_t oldest = (s_sen_count < 288) ? 0 : s_sen_head;
    for (uint32_t i = 0; i < s_sen_count; i++) {
        uint32_t idx = (oldest + i) % 288;
        const StickySensorPt &pt = s_sen_ring[idx];
        if (cutoff > 0 && pt.ts < cutoff) continue;
        if (interval_s > 0 && last_emit > 0 && (pt.ts - last_emit) < interval_s) continue;
        last_emit = pt.ts;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "ts", (double)pt.ts);
        cJSON_AddNumberToObject(o, "temp", (double)pt.temp);
        cJSON_AddNumberToObject(o, "humidity", (double)pt.hum);
        cJSON_AddItemToArray(arr, o);
    }
    xSemaphoreGive(s_sen_mtx);
#else
    (void)hours; (void)interval_s;
#endif
    return arr;
}

/* ---- 9. Safe /sdcard/muse & /storage File Operations ---- */
extern "C" bool sticky_normalize_muse_path(const char *raw_path, char *out_path, size_t out_cap, bool write_op)
{
    if (!raw_path || !raw_path[0] || !out_path || out_cap < 32) return false;
    if (strstr(raw_path, "..")) return false;
    for (const char *q = raw_path; *q; q++) {
        if ((unsigned char)*q < 0x20 || *q == '\\') return false;
    }
    const char *p = raw_path;
    int nw = -1;
    if (strncmp(p, "/sdcard/", 8) == 0 || strcmp(p, "/sdcard") == 0 ||
        strncmp(p, "/storage/", 9) == 0 || strcmp(p, "/storage") == 0) {
        nw = snprintf(out_path, out_cap, "%s", p);
    } else if (strncmp(p, "sdcard/", 7) == 0 || strcmp(p, "sdcard") == 0 ||
               strncmp(p, "storage/", 8) == 0 || strcmp(p, "storage") == 0) {
        nw = snprintf(out_path, out_cap, "/%s", p);
    } else if (strncmp(p, "/muse/", 6) == 0 || strcmp(p, "/muse") == 0) {
        nw = snprintf(out_path, out_cap, "/sdcard%s", p);
    } else {
        while (*p == '/') p++;
        nw = snprintf(out_path, out_cap, "/sdcard/muse/%s", p);
    }
    if (nw < 0 || (size_t)nw >= out_cap) {
        out_path[0] = '\0';
        return false;
    }
    size_t len = (size_t)nw;
    while (len > 1 && out_path[len - 1] == '/') {
        out_path[--len] = '\0';
    }
    /* P0-3: never expose credential file via remote file tools (trim FAT trailing dots/spaces) */
    const char *base = strrchr(out_path, '/');
    base = base ? (base + 1) : out_path;
    char base_norm[64] = {};
    strlcpy(base_norm, base, sizeof(base_norm));
    size_t bl = strlen(base_norm);
    while (bl > 0 && (base_norm[bl - 1] == ' ' || base_norm[bl - 1] == '.')) {
        base_norm[--bl] = '\0';
    }
    if (strcasecmp(base_norm, "stock_api.txt") == 0 ||
        strncasecmp(base_norm, "stock_~", 7) == 0) {
        out_path[0] = '\0';
        return false;
    }
    /* P0-3: enforce directory allowlist on BOTH reads and writes (never expose /sdcard root or /storage/vault) */
    const bool allowed = (strcmp(out_path, "/sdcard/muse") == 0 ||
                          strncmp(out_path, "/sdcard/muse/", 13) == 0 ||
                          strcmp(out_path, "/storage/push_img") == 0 ||
                          strncmp(out_path, "/storage/push_img/", 18) == 0 ||
                          strcmp(out_path, "/storage/sleep_art") == 0 ||
                          strncmp(out_path, "/storage/sleep_art/", 19) == 0 ||
                          (!write_op && (strcmp(out_path, "/storage/images") == 0 ||
                                         strncmp(out_path, "/storage/images/", 16) == 0)));
    if (!allowed) {
        out_path[0] = '\0';
        return false;
    }
    return true;
}

extern "C" cJSON *sticky_files_list_json(const char *dir, int limit, int offset, const char **err_code)
{
    char norm[192];
    if (!sticky_normalize_muse_path((dir && dir[0]) ? dir : "/sdcard/muse", norm, sizeof(norm), false)) {
        if (err_code) *err_code = "invalid_params";
        return nullptr;
    }
    if (strncmp(norm, "/sdcard", 7) == 0) {
        struct stat sd_st{};
        if (stat("/sdcard", &sd_st) != 0) {
            if (err_code) *err_code = "unavailable";
            return nullptr;
        }
        ensure_dir("/sdcard/muse");
    } else {
        sticky_flash_assets::ensureMounted();
    }
    DIR *dp = opendir(norm);
    if (!dp) {
        if (err_code) *err_code = "unavailable";
        return nullptr;
    }
    if (limit <= 0 || limit > 100) limit = 50;
    if (offset < 0) offset = 0;

    cJSON *arr = cJSON_CreateArray();
    struct dirent *ent;
    int idx = 0, added = 0;
    while ((ent = readdir(dp)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (idx++ < offset) continue;
        if (added >= limit) break;
        char full[256];
        snprintf(full, sizeof(full), "%.190s/%.60s", norm, ent->d_name);
        struct stat fst{};
        stat(full, &fst);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", ent->d_name);
        cJSON_AddNumberToObject(o, "size", (double)fst.st_size);
        cJSON_AddNumberToObject(o, "mtime", (double)fst.st_mtime);
        cJSON_AddBoolToObject(o, "is_dir", S_ISDIR(fst.st_mode));
        cJSON_AddItemToArray(arr, o);
        added++;
    }
    closedir(dp);
    return arr;
}

extern "C" bool sticky_files_write_b64(const char *path, const char *data_b64, int64_t offset, bool append,
                                       const char *expected_sha256, size_t *out_bytes, const char **err_code)
{
    char norm[192];
    if (!sticky_normalize_muse_path(path, norm, sizeof(norm), true) || !data_b64) {
        if (err_code) *err_code = "invalid_params";
        return false;
    }
    if (offset < 0 || offset > (4LL * 1024LL * 1024LL)) {
        if (err_code) *err_code = "invalid_params";
        return false;
    }
    if (strncmp(norm, "/sdcard", 7) == 0) {
        struct stat sd_st{};
        if (stat("/sdcard", &sd_st) != 0) {
            if (err_code) *err_code = "unavailable";
            return false;
        }
        ensure_dir("/sdcard/muse");
    } else {
        sticky_flash_assets::ensureMounted();
    }
    size_t b64_len = strlen(data_b64);
    if (b64_len > 65536) {
        if (err_code) *err_code = "invalid_params";
        return false;
    }
    size_t dec_cap = (b64_len * 3) / 4 + 8;
    uint8_t *buf = (uint8_t *)muse_eink_util::psram_malloc(dec_cap);
    if (!buf) buf = (uint8_t *)malloc(dec_cap);
    if (!buf) {
        if (err_code) *err_code = "out_of_memory";
        return false;
    }
    size_t dec_len = 0;
    if (mbedtls_base64_decode(buf, dec_cap, &dec_len, (const unsigned char *)data_b64, b64_len) != 0) {
        free(buf);
        if (err_code) *err_code = "invalid_params";
        return false;
    }
    if (expected_sha256 && expected_sha256[0]) {
        uint8_t digest[32];
        size_t hlen = 0;
        if (psa_hash_compute(PSA_ALG_SHA_256, buf, dec_len, digest, sizeof(digest), &hlen) != PSA_SUCCESS) {
            free(buf);
            if (err_code) *err_code = "io_error";
            return false;
        }
        char hex[65];
        for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
        if (strcasecmp(hex, expected_sha256) != 0) {
            free(buf);
            if (err_code) *err_code = "invalid_params";
            return false;
        }
    }
    /* Ensure immediate parent dir exists */
    char parent[192];
    snprintf(parent, sizeof(parent), "%s", norm);
    char *slash = strrchr(parent, '/');
    if (slash && slash != parent) {
        *slash = '\0';
        ensure_dir(parent);
    }
    if (!append && offset == 0) {
        char tmp[256];
        if (snprintf(tmp, sizeof(tmp), "%s.tmp", norm) < (int)sizeof(tmp)) {
            FILE *fp = fopen(tmp, "wb");
            if (!fp) {
                free(buf);
                if (err_code) *err_code = "unavailable";
                return false;
            }
            size_t wr = (dec_len > 0) ? fwrite(buf, 1, dec_len, fp) : 0;
            bool ok = (wr == dec_len) && fflush_fsync_close(fp);
            free(buf);
            if (!ok || !atomic_replace_from_tmp(tmp, norm)) {
                unlink(tmp);
                if (out_bytes) *out_bytes = 0;
                if (err_code) *err_code = "io_error";
                return false;
            }
            if (out_bytes) *out_bytes = wr;
            return true;
        }
    }
    struct stat st_ex{};
    bool existed = (stat(norm, &st_ex) == 0);
    const char *mode = append ? "ab" : (offset > 0 ? "r+b" : "wb");
    FILE *fp = fopen(norm, mode);
    if (!fp && offset > 0) fp = fopen(norm, "wb");
    if (!fp) {
        free(buf);
        if (err_code) *err_code = "unavailable";
        return false;
    }
    if (!append && offset > 0 && fseek(fp, (long)offset, SEEK_SET) != 0) {
        fclose(fp);
        free(buf);
        if (err_code) *err_code = "io_error";
        return false;
    }
    size_t wr = (dec_len > 0) ? fwrite(buf, 1, dec_len, fp) : 0;
    bool closed = fflush_fsync_close(fp);
    free(buf);
    if (out_bytes) *out_bytes = wr;
    if (wr != dec_len || !closed) {
        if (!existed) unlink(norm);
        if (err_code) *err_code = "io_error";
        return false;
    }
    return true;
}

extern "C" cJSON *sticky_files_read_b64(const char *path, int64_t offset, size_t length, const char **err_code)
{
    char norm[192];
    if (!sticky_normalize_muse_path(path, norm, sizeof(norm), false)) {
        if (err_code) *err_code = "invalid_params";
        return nullptr;
    }
    if (strncmp(norm, "/storage", 8) == 0) sticky_flash_assets::ensureMounted();
    struct stat st_in{};
    if (stat(norm, &st_in) == 0 && S_ISDIR(st_in.st_mode)) {
        size_t nl = strlen(norm);
        if (nl >= sizeof(norm) || snprintf(norm + nl, sizeof(norm) - nl, "/backup.json") >= (int)(sizeof(norm) - nl)) {
            if (err_code) *err_code = "invalid_params";
            return nullptr;
        }
    }
    FILE *fp = fopen(norm, "rb");
    if (!fp) {
        if (err_code) *err_code = "unavailable";
        return nullptr;
    }
    if (length == 0 || length > 16384) length = 8192;
    if (offset < 0) offset = 0;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        if (err_code) *err_code = "io_error";
        return nullptr;
    }
    long total = ftell(fp);
    if (total < 0) {
        fclose(fp);
        if (err_code) *err_code = "unavailable";
        return nullptr;
    }
    if (offset > total) offset = total;
    if (fseek(fp, (long)offset, SEEK_SET) != 0) {
        fclose(fp);
        if (err_code) *err_code = "io_error";
        return nullptr;
    }

    uint8_t *raw = (uint8_t *)muse_eink_util::psram_malloc(length + 4);
    if (!raw) raw = (uint8_t *)malloc(length + 4);
    if (!raw) {
        fclose(fp);
        if (err_code) *err_code = "out_of_memory";
        return nullptr;
    }
    size_t rd = fread(raw, 1, length, fp);
    bool eof = (offset + (long)rd >= total);
    fclose(fp);

    size_t b64_cap = ((rd + 2) / 3) * 4 + 8;
    unsigned char *b64 = (unsigned char *)muse_eink_util::psram_malloc(b64_cap);
    if (!b64) b64 = (unsigned char *)malloc(b64_cap);
    if (!b64) {
        free(raw);
        if (err_code) *err_code = "out_of_memory";
        return nullptr;
    }
    size_t olen = 0;
    if (mbedtls_base64_encode(b64, b64_cap, &olen, raw, rd) != 0 || olen >= b64_cap) {
        free(raw);
        free(b64);
        if (err_code) *err_code = "io_error";
        return nullptr;
    }
    b64[olen] = '\0';
    free(raw);

    cJSON *res = cJSON_CreateObject();
    if (!res) {
        free(b64);
        if (err_code) *err_code = "out_of_memory";
        return nullptr;
    }
    cJSON_AddStringToObject(res, "data_b64", (const char *)b64);
    cJSON_AddNumberToObject(res, "bytes", (double)rd);
    cJSON_AddBoolToObject(res, "eof", eof);
    free(b64);
    return res;
}

extern "C" bool sticky_files_delete(const char *path, const char **err_code)
{
    char norm[192];
    if (!sticky_normalize_muse_path(path, norm, sizeof(norm), true)) {
        if (err_code) *err_code = "invalid_params";
        return false;
    }
    if (strcmp(norm, "/sdcard") == 0 || strcmp(norm, "/sdcard/muse") == 0 || strcmp(norm, "/storage") == 0) {
        if (err_code) *err_code = "invalid_params";
        return false;
    }
    if (unlink(norm) == 0 || rmdir(norm) == 0) return true;
    if (err_code) *err_code = "unavailable";
    return false;
}

extern "C" bool sticky_files_mkdir(const char *path, const char **err_code)
{
    char norm[192];
    if (!sticky_normalize_muse_path(path, norm, sizeof(norm), true)) {
        if (err_code) *err_code = "invalid_params";
        return false;
    }
    if (strncmp(norm, "/sdcard", 7) == 0) {
        struct stat sd_st{};
        if (stat("/sdcard", &sd_st) != 0) {
            if (err_code) *err_code = "unavailable";
            return false;
        }
        ensure_dir("/sdcard/muse");
    } else {
        sticky_flash_assets::ensureMounted();
    }
    if (ensure_dir(norm)) return true;
    if (err_code) *err_code = "unavailable";
    return false;
}

/* ---- 10. User Zhuyin Dictionary (NVS taurus_ime/ctx_v1, sticky_kbd fallback, canonical word\tscore\n) ---- */
struct DictEntry {
    char word[16];
    int freq;
};

static bool load_ctx_csv(char *buf, size_t cap)
{
    buf[0] = '\0';
#ifdef ESP_PLATFORM
    if (muse_eink_util::ScopedNvsHandle nh("taurus_ime", NVS_READONLY); nh) {
        size_t len = cap;
        if (nvs_get_str(nh, "ctx_v1", buf, &len) == ESP_OK && buf[0]) return true;
    }
    if (muse_eink_util::ScopedNvsHandle nh("sticky_kbd", NVS_READONLY); nh) {
        size_t len = cap;
        if (nvs_get_str(nh, "ctx_v1", buf, &len) == ESP_OK && buf[0]) return true;
    }
#endif
    return false;
}

static bool save_ctx_csv(const char *csv)
{
#ifdef ESP_PLATFORM
    if (muse_eink_util::ScopedNvsHandle nh("taurus_ime", NVS_READWRITE); nh) {
        return (nvs_set_str(nh, "ctx_v1", csv ? csv : "") == ESP_OK && nvs_commit(nh) == ESP_OK);
    }
#endif
    return false;
}

static bool sanitize_dict_word(const char *raw, char *out, size_t cap)
{
    if (!raw || !out || cap < 2) return false;
    while (*raw == ' ' || *raw == '\t' || *raw == '\r' || *raw == '\n') ++raw;
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)raw; *p && n + 1 < cap; ++p) {
        if (*p < 0x20 || *p == 0x7F || *p == '\t' || *p == ',' || *p == ';') return false;
        out[n++] = (char)*p;
    }
    while (n > 0 && out[n - 1] == ' ') --n;
    out[n] = '\0';
    return n > 0;
}

static int parse_dict_entries(const char *src, DictEntry *entries, int cur_cnt, int max_cnt)
{
    if (!src || !entries || max_cnt <= 0) return cur_cnt;
    int cnt = cur_cnt;
    const char *p = src;
    while (*p) {
        while (*p == '\n' || *p == '\r' || *p == ';' || *p == ' ') ++p;
        if (!*p) break;
        const char *end = p;
        while (*end && *end != '\n' && *end != '\r' && *end != ';') ++end;
        size_t line_len = (size_t)(end - p);
        if (line_len > 0) {
            char line[64] = {};
            size_t cp = line_len < sizeof(line) - 1 ? line_len : sizeof(line) - 1;
            memcpy(line, p, cp);
            line[cp] = '\0';
            char *sep = strchr(line, '\t');
            if (!sep) sep = strchr(line, ',');
            int freq = 1;
            if (sep) {
                *sep = '\0';
                errno = 0;
                char *endp = nullptr;
                long parsed = strtol(sep + 1, &endp, 10);
                if (endp != sep + 1 && errno == 0 && parsed > 0) {
                    freq = (parsed > 65000) ? 65000 : (int)parsed;
                }
            }
            char wclean[16] = {};
            if (sanitize_dict_word(line, wclean, sizeof(wclean))) {
                bool found = false;
                for (int i = 0; i < cnt; ++i) {
                    if (strcmp(entries[i].word, wclean) == 0) {
                        if (freq > entries[i].freq) entries[i].freq = freq;
                        found = true;
                        break;
                    }
                }
                if (!found && cnt < max_cnt) {
                    strlcpy(entries[cnt].word, wclean, sizeof(entries[cnt].word));
                    entries[cnt].freq = freq;
                    cnt++;
                }
            }
        }
        p = *end ? (end + 1) : end;
    }
    return cnt;
}

static size_t format_dict_canonical(const DictEntry *entries, int cnt, char *out, size_t cap, int *out_written_cnt)
{
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    size_t pos = 0;
    int written = 0;
    for (int i = 0; i < cnt; ++i) {
        if (!entries[i].word[0]) continue;
        int n = snprintf(out + pos, cap - pos, "%s\t%d\n", entries[i].word, entries[i].freq > 0 ? entries[i].freq : 1);
        if (n <= 0 || pos + (size_t)n >= cap) break;
        pos += (size_t)n;
        written++;
    }
    out[pos] = '\0';
    if (out_written_cnt) *out_written_cnt = written;
    return pos;
}

extern "C" cJSON *sticky_dict_list_json(int limit, int offset)
{
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return nullptr;
    char *buf = (char *)malloc(2048);
    DictEntry *entries = (DictEntry *)calloc(64, sizeof(DictEntry));
    if (!buf || !entries) {
        free(buf);
        free(entries);
        return arr;
    }
    load_ctx_csv(buf, 2048);
    int total = parse_dict_entries(buf, entries, 0, 64);
    if (limit <= 0 || limit > 100) limit = 50;
    if (offset < 0) offset = 0;

    int added = 0;
    for (int i = offset; i < total && added < limit; ++i) {
        cJSON *o = cJSON_CreateObject();
        if (!o) break;
        cJSON_AddStringToObject(o, "word", entries[i].word);
        cJSON_AddNumberToObject(o, "freq", entries[i].freq);
        cJSON_AddItemToArray(arr, o);
        added++;
    }
    free(buf);
    free(entries);
    return arr;
}

extern "C" cJSON *sticky_dict_export_json(const char **err_code)
{
    (void)err_code;
    char *buf = (char *)malloc(2048);
    char *canon = (char *)malloc(2048);
    DictEntry *entries = (DictEntry *)calloc(64, sizeof(DictEntry));
    if (!buf || !canon || !entries) {
        free(buf);
        free(canon);
        free(entries);
        return nullptr;
    }
    load_ctx_csv(buf, 2048);
    int total = parse_dict_entries(buf, entries, 0, 64);
    int cnt = 0;
    format_dict_canonical(entries, total, canon, 2048, &cnt);

    char out_path[128] = "";
    struct stat st{};
    if (stat("/sdcard", &st) == 0) {
        ensure_dir("/sdcard/muse");
        ensure_dir("/sdcard/muse/dict");
        snprintf(out_path, sizeof(out_path), "/sdcard/muse/dict/user_dict.csv");
        char tmp_p[144];
        snprintf(tmp_p, sizeof(tmp_p), "%s.tmp", out_path);
        FILE *fp = fopen(tmp_p, "wb");
        if (fp) {
            size_t clen = strlen(canon);
            bool ok = (clen == 0 || fwrite(canon, 1, clen, fp) == clen) && fflush_fsync_close(fp);
            if (!ok || !atomic_replace_from_tmp(tmp_p, out_path)) {
                unlink(tmp_p);
            }
        }
    }
    cJSON *res = cJSON_CreateObject();
    if (out_path[0]) cJSON_AddStringToObject(res, "path", out_path);
    cJSON_AddStringToObject(res, "data", canon);
    cJSON_AddNumberToObject(res, "count", cnt);
    free(buf);
    free(canon);
    free(entries);
    return res;
}

extern "C" bool sticky_dict_import_json(cJSON *params, int *out_count, const char **err_code)
{
    if (!params) { if (err_code) *err_code = "invalid_params"; return false; }
    cJSON *data_j = cJSON_GetObjectItem(params, "data");
    cJSON *path_j = cJSON_GetObjectItem(params, "path");
    cJSON *mode_j = cJSON_GetObjectItem(params, "mode");
    bool replace = (cJSON_IsString(mode_j) && mode_j->valuestring && strcmp(mode_j->valuestring, "replace") == 0);

    char *incoming = (char *)malloc(2048);
    if (!incoming) { if (err_code) *err_code = "out_of_memory"; return false; }
    incoming[0] = '\0';

    if (cJSON_IsString(data_j) && data_j->valuestring) {
        snprintf(incoming, 2048, "%s", data_j->valuestring);
    } else if (cJSON_IsString(path_j) && path_j->valuestring) {
        char norm[192];
        if (!sticky_normalize_muse_path(path_j->valuestring, norm, sizeof(norm), false)) {
            free(incoming);
            if (err_code) *err_code = "invalid_params";
            return false;
        }
        if (strncmp(norm, "/storage", 8) == 0) sticky_flash_assets::ensureMounted();
        FILE *fp = fopen(norm, "r");
        if (!fp) {
            free(incoming);
            if (err_code) *err_code = "unavailable";
            return false;
        }
        size_t n = fread(incoming, 1, 2047, fp);
        incoming[n] = '\0';
        fclose(fp);
    } else {
        free(incoming);
        if (err_code) *err_code = "missing_param";
        return false;
    }

    char *final_csv = (char *)malloc(2048);
    DictEntry *entries = (DictEntry *)calloc(64, sizeof(DictEntry));
    if (!final_csv || !entries) {
        free(incoming);
        free(final_csv);
        free(entries);
        if (err_code) *err_code = "out_of_memory";
        return false;
    }
    int total = 0;
    if (!replace) {
        load_ctx_csv(final_csv, 2048);
        total = parse_dict_entries(final_csv, entries, 0, 64);
    }
    total = parse_dict_entries(incoming, entries, total, 64);
    int cnt = 0;
    format_dict_canonical(entries, total, final_csv, 2048, &cnt);

    bool ok = save_ctx_csv(final_csv);
    free(incoming);
    free(final_csv);
    free(entries);
    if (out_count) *out_count = cnt;
    if (ok) muse_eink_taurus_reload_dict();
    return ok;
}

extern "C" bool sticky_dict_clear(void)
{
    bool ok = save_ctx_csv("");
    if (ok) muse_eink_taurus_reload_dict();
    return ok;
}

/* ---- 11. Backup Export / Import ---- */
static bool is_valid_ha_entity_id(const char *e)
{
    if (!e || !e[0]) return false;
    size_t dot_cnt = 0, dot_pos = 0, len = 0;
    for (; e[len]; ++len) {
        if (len >= 63) return false;
        unsigned char c = (unsigned char)e[len];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
        if (c == '.') {
            if (++dot_cnt > 1) return false;
            dot_pos = len;
        }
    }
    return dot_cnt == 1 && dot_pos > 0 && (dot_pos + 1) < len;
}

static bool copy_file_bounded(const char *src, const char *dst, size_t max_bytes, size_t *out_bytes)
{
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    char tmp[256];
    bool use_tmp = (snprintf(tmp, sizeof(tmp), "%s.tmp", dst) < (int)sizeof(tmp));
    const char *wtarget = use_tmp ? tmp : dst;
    FILE *out = fopen(wtarget, "wb");
    if (!out) { fclose(in); return false; }
    char *buf = (char *)malloc(4096);
    if (!buf) { fclose(in); fclose(out); unlink(wtarget); return false; }
    size_t total = 0, rd = 0;
    bool ok = true;
    while ((rd = fread(buf, 1, 4096, in)) > 0) {
        if (total + rd > max_bytes || fwrite(buf, 1, rd, out) != rd) {
            ok = false;
            break;
        }
        total += rd;
    }
    if (ferror(in)) ok = false;
    free(buf);
    fclose(in);
    if (!fflush_fsync_close(out)) ok = false;
    if (!ok) {
        unlink(wtarget);
        return false;
    }
    if (use_tmp && !atomic_replace_from_tmp(tmp, dst)) {
        unlink(tmp);
        return false;
    }
    if (out_bytes) *out_bytes = total;
    return true;
}

static void prune_old_backup_bundles(const char *backup_root, int keep_max)
{
    DIR *d = opendir(backup_root);
    if (!d) return;
    char (*names)[64] = (char (*)[64])calloc(16, 64);
    char *fp_buf = (char *)malloc(512);
    if (!names || !fp_buf) {
        closedir(d);
        free(names);
        free(fp_buf);
        return;
    }
    int cnt = 0;
    struct dirent *de = nullptr;
    while ((de = readdir(d)) != nullptr) {
        if (strncmp(de->d_name, "bundle_", 7) == 0 && cnt < 16) {
            strlcpy(names[cnt++], de->d_name, 64);
        }
    }
    closedir(d);
    if (cnt <= keep_max) {
        free(names);
        free(fp_buf);
        return;
    }
    for (int i = 0; i < cnt - 1; i++) {
        for (int j = i + 1; j < cnt; j++) {
            if (strcmp(names[i], names[j]) > 0) {
                char tmp[64];
                memcpy(tmp, names[i], 64);
                memcpy(names[i], names[j], 64);
                memcpy(names[j], tmp, 64);
            }
        }
    }
    for (int i = 0; i < cnt - keep_max; i++) {
        char bdir[160], sub[192];
        snprintf(bdir, sizeof(bdir), "%.64s/%.63s", backup_root, names[i]);
        snprintf(sub, sizeof(sub), "%.159s/images", bdir);
        DIR *id = opendir(sub);
        if (id) {
            struct dirent *ide = nullptr;
            while ((ide = readdir(id)) != nullptr) {
                if (ide->d_name[0] == '.') continue;
                snprintf(fp_buf, 512, "%.191s/%.255s", sub, ide->d_name);
                remove(fp_buf);
            }
            closedir(id);
            rmdir(sub);
        }
        snprintf(sub, sizeof(sub), "%.159s/backup.json", bdir); remove(sub);
        snprintf(sub, sizeof(sub), "%.159s/sensors.csv", bdir); remove(sub);
        rmdir(bdir);
    }
    free(names);
    free(fp_buf);
}

extern "C" cJSON *muse_eink_stocks_ls_json(cJSON *params, const char **err_code, const char **err_msg);
extern "C" cJSON *muse_eink_stocks_patch_json(cJSON *params, const char **err_code, const char **err_msg);
extern "C" cJSON *sticky_backup_export_json(const char **err_code)
{
    struct stat st{};
    bool has_sd = (stat("/sdcard", &st) == 0);
    char bundle_dir[160];
    char img_dst_dir[192];
    char path[192];
    if (has_sd) {
        ensure_dir("/sdcard/muse");
        ensure_dir("/sdcard/muse/backup");
        snprintf(bundle_dir, sizeof(bundle_dir), "/sdcard/muse/backup/bundle_%lld", (long long)time(NULL));
        ensure_dir(bundle_dir);
        snprintf(img_dst_dir, sizeof(img_dst_dir), "%s/images", bundle_dir);
        ensure_dir(img_dst_dir);
        snprintf(path, sizeof(path), "%s/backup.json", bundle_dir);
    } else {
        sticky_flash_assets::ensureMounted();
        strlcpy(bundle_dir, "/storage", sizeof(bundle_dir));
        img_dst_dir[0] = '\0';
        snprintf(path, sizeof(path), "/storage/sticky_backup_%lld.json", (long long)time(NULL));
    }

    cJSON *bk = cJSON_CreateObject();
    if (!bk) {
        if (err_code) *err_code = "out_of_memory";
        return nullptr;
    }
    char fw_raw[32] = {};
    char fw_ver[40] = {};
    snprintf(fw_ver, sizeof(fw_ver), "v%s", muse_eink_util::app_version_clean(fw_raw, sizeof(fw_raw)));
    cJSON_AddStringToObject(bk, "fw", fw_ver);
    cJSON_AddNumberToObject(bk, "ts", (double)time(NULL));
    cJSON_AddItemToObject(bk, "settings", sticky_settings_get_json(nullptr));
    cJSON_AddItemToObject(bk, "quick_reply", sticky_quick_reply_get_json());
    char nick[64] = "Muse Sticky";
    {
        if (muse_eink_util::ScopedNvsHandle nh("sticky_cfg", NVS_READONLY); nh) {
            size_t nlen = sizeof(nick);
            if (nvs_get_str(nh, "nickname", nick, &nlen) != ESP_OK || !nick[0]) {
                strlcpy(nick, "Muse Sticky", sizeof(nick));
            }
        }
    }
    cJSON_AddStringToObject(bk, "nickname", nick);
    cJSON_AddItemToObject(bk, "dict", sticky_dict_list_json(64, 0));
    cJSON *hist_arr = muse_eink_history_list_json(64, 0, nullptr);
    if (cJSON_IsArray(hist_arr)) {
        int hn = cJSON_GetArraySize(hist_arr);
        for (int i = 0; i < hn; i++) {
            cJSON *it = cJSON_GetArrayItem(hist_arr, i);
            cJSON *id_j = cJSON_GetObjectItem(it, "id");
            if (cJSON_IsString(id_j) && id_j->valuestring) {
                cJSON *full = muse_eink_history_read_json(id_j->valuestring);
                if (full) {
                    cJSON *body_j = cJSON_GetObjectItem(full, "body");
                    cJSON *img_j = cJSON_GetObjectItem(full, "image_path");
                    if (cJSON_IsString(body_j) && body_j->valuestring)
                        cJSON_AddStringToObject(it, "body", body_j->valuestring);
                    if (cJSON_IsString(img_j) && img_j->valuestring)
                        cJSON_AddStringToObject(it, "image_path", img_j->valuestring);
                    cJSON_Delete(full);
                }
            }
        }
    }
    cJSON *hist_out = hist_arr ? hist_arr : cJSON_CreateArray();
    if (hist_out) cJSON_AddItemToObject(bk, "history", hist_out);
    cJSON *imgs = sticky_files_list_json(kSdImgDir, 64, 0, nullptr);
    if (!imgs) imgs = sticky_files_list_json(kPushImgDir, 64, 0, nullptr);
    cJSON *imgs_out = imgs ? imgs : cJSON_CreateArray();
    if (imgs_out) cJSON_AddItemToObject(bk, "images", imgs_out);
    cJSON *notes_ls = muse_eink_notes_ls_json();
    if (notes_ls) cJSON_AddItemToObject(bk, "notes", notes_ls);
    cJSON *stocks_ls = muse_eink_stocks_ls_json(nullptr, nullptr, nullptr);
    if (stocks_ls) cJSON_AddItemToObject(bk, "stocks", stocks_ls);
    /* P2 #10: export non-secret HA slot bindings (no ha_token / ha_url) */
    {
        if (muse_eink_util::ScopedNvsHandle hah("sticky_ha", NVS_READONLY); hah) {
            cJSON *ha_slots = cJSON_CreateArray();
            if (ha_slots) {
                for (int i = 0; i < 8; ++i) {
                    char ek[12], lk[12], ev[64] = {}, lv[24] = {};
                    snprintf(ek, sizeof(ek), "e%d", i);
                    snprintf(lk, sizeof(lk), "l%d", i);
                    size_t esz = sizeof(ev), lsz = sizeof(lv);
                    bool h_e = (nvs_get_str(hah, ek, ev, &esz) == ESP_OK && ev[0]);
                    bool h_l = (nvs_get_str(hah, lk, lv, &lsz) == ESP_OK && lv[0]);
                    if (h_e || h_l) {
                        cJSON *row = cJSON_CreateArray();
                        if (row) {
                            cJSON_AddItemToArray(row, cJSON_CreateNumber(i));
                            cJSON_AddItemToArray(row, cJSON_CreateString(ev));
                            cJSON_AddItemToArray(row, cJSON_CreateString(lv));
                            cJSON_AddItemToArray(ha_slots, row);
                        }
                    }
                }
                if (cJSON_GetArraySize(ha_slots) > 0) cJSON_AddItemToObject(bk, "ha_slots", ha_slots);
                else cJSON_Delete(ha_slots);
            }
        }
    }

    char *txt = cJSON_PrintUnformatted(bk);
    cJSON_Delete(bk);
    if (!txt) { if (err_code) *err_code = "out_of_memory"; return nullptr; }
    char tmp_path[224];
    bool use_tmp = (snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path) < (int)sizeof(tmp_path));
    const char *wtarget = use_tmp ? tmp_path : path;
    FILE *fp = fopen(wtarget, "wb");
    if (!fp) { free(txt); if (err_code) *err_code = "unavailable"; return nullptr; }
    size_t len = strlen(txt);
    size_t wr = (len > 0) ? fwrite(txt, 1, len, fp) : 0;
    bool ok = (wr == len) && fflush_fsync_close(fp);
    free(txt);
    if (!ok || (use_tmp && !atomic_replace_from_tmp(tmp_path, path))) {
        unlink(wtarget);
        if (err_code) *err_code = "unavailable";
        return nullptr;
    }

    int imgs_copied = 0;
    size_t img_bytes_total = 0;
    if (has_sd && img_dst_dir[0]) {
        sticky_flash_assets::ensureMounted();
        char *src_f = (char *)malloc(512);
        char *dst_f = (char *)malloc(512);
        if (src_f && dst_f) {
            const char *src_dirs[2] = {kPushImgDir, kSdImgDir};
            for (int di = 0; di < 2 && imgs_copied < 64 && img_bytes_total < (32u * 1024u * 1024u); ++di) {
                DIR *d = opendir(src_dirs[di]);
                if (!d) continue;
                struct dirent *de = nullptr;
                while ((de = readdir(d)) != nullptr && imgs_copied < 64 && img_bytes_total < (32u * 1024u * 1024u)) {
                    if (de->d_name[0] == '.') continue;
                    const char *ext = strrchr(de->d_name, '.');
                    if (!ext) continue;
                    if (strcasecmp(ext, ".jpg") != 0 && strcasecmp(ext, ".jpeg") != 0 &&
                        strcasecmp(ext, ".png") != 0 && strcasecmp(ext, ".bmp") != 0 &&
                        strcasecmp(ext, ".g4") != 0) continue;
                    snprintf(dst_f, 512, "%.192s/%.255s", img_dst_dir, de->d_name);
                    struct stat st_dup{};
                    if (stat(dst_f, &st_dup) == 0) continue; /* already exported */
                    snprintf(src_f, 512, "%.192s/%.255s", src_dirs[di], de->d_name);
                    size_t cb = 0;
                    if (copy_file_bounded(src_f, dst_f, 4u * 1024u * 1024u, &cb)) {
                        imgs_copied++;
                        img_bytes_total += cb;
                    }
                }
                closedir(d);
            }
        }
        free(src_f);
        free(dst_f);
        char sen_dst[192];
        snprintf(sen_dst, sizeof(sen_dst), "%.159s/sensors.csv", bundle_dir);
        if (stat("/sdcard/muse/logs/sensors.csv", &st) == 0) {
            size_t sb = 0;
            copy_file_bounded("/sdcard/muse/logs/sensors.csv", sen_dst, 2u * 1024u * 1024u, &sb);
        }
        prune_old_backup_bundles("/sdcard/muse/backup", 5);
    }

    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "path", path);
    cJSON_AddStringToObject(res, "bundle_dir", bundle_dir);
    cJSON_AddNumberToObject(res, "bytes", (double)len);
    cJSON_AddNumberToObject(res, "images_copied", imgs_copied);
    cJSON_AddNumberToObject(res, "images_bytes", (double)img_bytes_total);
    return res;
}

extern "C" bool sticky_backup_import(const char *path, const char **err_code)
{
    char norm[192];
    if (!sticky_normalize_muse_path(path, norm, sizeof(norm), false)) {
        if (err_code) *err_code = "invalid_params";
        return false;
    }
    if (strncmp(norm, "/storage", 8) == 0) sticky_flash_assets::ensureMounted();
    FILE *fp = fopen(norm, "rb");
    if (!fp) { if (err_code) *err_code = "unavailable"; return false; }
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); if (err_code) *err_code = "unavailable"; return false; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 262144 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); if (err_code) *err_code = "invalid_params"; return false; }
    char *buf = (char *)muse_eink_util::psram_malloc((size_t)sz + 1);
    if (!buf) buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); if (err_code) *err_code = "out_of_memory"; return false; }
    size_t rd = fread(buf, 1, (size_t)sz, fp);
    bool rerr = ferror(fp) != 0;
    fclose(fp);
    if (rerr || rd != (size_t)sz) { free(buf); if (err_code) *err_code = "unavailable"; return false; }
    buf[rd] = '\0';

    cJSON *bk = cJSON_Parse(buf);
    free(buf);
    if (!bk) { if (err_code) *err_code = "invalid_params"; return false; }

    cJSON *nick_j = cJSON_GetObjectItem(bk, "nickname");
    if (cJSON_IsString(nick_j) && nick_j->valuestring && nick_j->valuestring[0] && strlen(nick_j->valuestring) < 64) {
        if (muse_eink_util::ScopedNvsHandle nh("sticky_cfg", NVS_READWRITE); nh) {
            nvs_set_str(nh, "nickname", nick_j->valuestring);
            nvs_commit(nh);
        }
    }
    cJSON *st_j = cJSON_GetObjectItem(bk, "settings");
    if (cJSON_IsObject(st_j)) sticky_settings_set_json(st_j, nullptr);
    cJSON *qr_j = cJSON_GetObjectItem(bk, "quick_reply");
    if (cJSON_IsArray(qr_j)) sticky_quick_reply_set_json(qr_j, nullptr);
    cJSON *dict_j = cJSON_GetObjectItem(bk, "dict");
    if (cJSON_IsArray(dict_j)) {
        char *csv = (char *)malloc(2048);
        DictEntry *entries = (DictEntry *)calloc(64, sizeof(DictEntry));
        if (csv && entries) {
            int dn = cJSON_GetArraySize(dict_j);
            int ecnt = 0;
            for (int i = 0; i < dn && ecnt < 64; i++) {
                cJSON *it = cJSON_GetArrayItem(dict_j, i);
                if (!cJSON_IsObject(it)) continue;
                cJSON *w = cJSON_GetObjectItem(it, "word");
                cJSON *f = cJSON_GetObjectItem(it, "freq");
                if (cJSON_IsString(w) && w->valuestring && w->valuestring[0]) {
                    char wclean[16] = {};
                    if (sanitize_dict_word(w->valuestring, wclean, sizeof(wclean))) {
                        int freq = cJSON_IsNumber(f) && f->valueint > 0 ? f->valueint : 1;
                        if (freq > 65000) freq = 65000;
                        strlcpy(entries[ecnt].word, wclean, sizeof(entries[ecnt].word));
                        entries[ecnt].freq = freq;
                        ecnt++;
                    }
                }
            }
            format_dict_canonical(entries, ecnt, csv, 2048, nullptr);
            if (save_ctx_csv(csv)) muse_eink_taurus_reload_dict();
        }
        free(csv);
        free(entries);
    }
    cJSON *hist_j = cJSON_GetObjectItem(bk, "history");
    if (cJSON_IsArray(hist_j)) {
        muse_eink_history_import_json(hist_j, nullptr);
    }
    cJSON *notes_j = cJSON_GetObjectItem(bk, "notes");
    if (cJSON_IsObject(notes_j)) {
        cJSON *rows = cJSON_GetObjectItem(notes_j, "r");
        if (cJSON_IsArray(rows)) {
            int nr = cJSON_GetArraySize(rows);
            for (int i = 0; i < nr; ++i) {
                cJSON *row = cJSON_GetArrayItem(rows, i);
                if (!cJSON_IsArray(row) || cJSON_GetArraySize(row) < 8) continue;
                cJSON *id_j = cJSON_GetArrayItem(row, 0);
                cJSON *t_j = cJSON_GetArrayItem(row, 1);
                cJSON *m_j = cJSON_GetArrayItem(row, 2);
                cJSON *b_j = cJSON_GetArrayItem(row, 7);
                if (!cJSON_IsNumber(id_j)) continue;
                cJSON *req = cJSON_CreateObject();
                if (!req) continue;
                cJSON_AddNumberToObject(req, "id", id_j->valueint);
                cJSON_AddStringToObject(req, "op", "set");
                cJSON_AddBoolToObject(req, "force", true);
                if (cJSON_IsString(t_j) && t_j->valuestring) cJSON_AddStringToObject(req, "t", t_j->valuestring);
                if (cJSON_IsString(m_j) && m_j->valuestring) cJSON_AddStringToObject(req, "m", m_j->valuestring);
                if (cJSON_IsString(b_j) && b_j->valuestring) cJSON_AddStringToObject(req, "b", b_j->valuestring);
                cJSON *pr = muse_eink_notes_patch_json(req, nullptr, nullptr);
                if (pr) cJSON_Delete(pr);
                cJSON_Delete(req);
            }
        }
    }
    cJSON *stocks_j = cJSON_GetObjectItem(bk, "stocks");
    if (cJSON_IsObject(stocks_j)) {
        cJSON *tabs = cJSON_GetObjectItem(stocks_j, "tabs");
        if (cJSON_IsArray(tabs)) {
            int nt = cJSON_GetArraySize(tabs);
            for (int i = 0; i < nt && i < 3; ++i) {
                cJSON *lbl = cJSON_GetArrayItem(tabs, i);
                if (cJSON_IsString(lbl) && lbl->valuestring && lbl->valuestring[0]) {
                    cJSON *req = cJSON_CreateObject();
                    if (req) {
                        cJSON_AddStringToObject(req, "op", "tab");
                        cJSON_AddNumberToObject(req, "page", i);
                        cJSON_AddStringToObject(req, "label", lbl->valuestring);
                        cJSON *pr = muse_eink_stocks_patch_json(req, nullptr, nullptr);
                        if (pr) cJSON_Delete(pr);
                        cJSON_Delete(req);
                    }
                }
            }
        }
        cJSON *srows = cJSON_GetObjectItem(stocks_j, "r");
        if (cJSON_IsArray(srows)) {
            cJSON *req = cJSON_CreateObject();
            cJSON *items = cJSON_CreateArray();
            if (req && items) {
                cJSON_AddStringToObject(req, "op", "replace");
                int ns = cJSON_GetArraySize(srows);
                for (int i = 0; i < ns && i < 20; ++i) {
                    cJSON *row = cJSON_GetArrayItem(srows, i);
                    if (!cJSON_IsArray(row) || cJSON_GetArraySize(row) < 6) continue;
                    cJSON *id_j = cJSON_GetArrayItem(row, 0);
                    cJSON *sym_j = cJSON_GetArrayItem(row, 1);
                    cJSON *name_j = cJSON_GetArrayItem(row, 2);
                    cJSON *tab_j = cJSON_GetArrayItem(row, 3);
                    cJSON *ord_j = cJSON_GetArrayItem(row, 4);
                    cJSON *vis_j = cJSON_GetArrayItem(row, 5);
                    cJSON *note_j = (cJSON_GetArraySize(row) >= 7) ? cJSON_GetArrayItem(row, 6) : nullptr;
                    if (!cJSON_IsString(sym_j) || !sym_j->valuestring || !sym_j->valuestring[0]) continue;
                    cJSON *it = cJSON_CreateObject();
                    if (!it) continue;
                    if (cJSON_IsNumber(id_j)) cJSON_AddNumberToObject(it, "id", id_j->valueint);
                    cJSON_AddStringToObject(it, "s", sym_j->valuestring);
                    if (cJSON_IsString(name_j) && name_j->valuestring) cJSON_AddStringToObject(it, "n", name_j->valuestring);
                    if (cJSON_IsNumber(tab_j)) cJSON_AddNumberToObject(it, "tab", tab_j->valueint);
                    if (cJSON_IsNumber(ord_j)) cJSON_AddNumberToObject(it, "order", ord_j->valueint);
                    if (cJSON_IsBool(vis_j)) cJSON_AddBoolToObject(it, "visible", cJSON_IsTrue(vis_j));
                    if (cJSON_IsString(note_j) && note_j->valuestring) cJSON_AddStringToObject(it, "note", note_j->valuestring);
                    cJSON_AddItemToArray(items, it);
                }
                cJSON_AddItemToObject(req, "items", items);
                cJSON *pr = muse_eink_stocks_patch_json(req, nullptr, nullptr);
                if (pr) cJSON_Delete(pr);
                cJSON_Delete(req);
            } else {
                if (req) cJSON_Delete(req);
                if (items) cJSON_Delete(items);
            }
        }
        cJSON *pg_j = cJSON_GetObjectItem(stocks_j, "page");
        if (cJSON_IsNumber(pg_j) && pg_j->valueint >= 0 && pg_j->valueint < 3) {
            cJSON *req = cJSON_CreateObject();
            if (req) {
                cJSON_AddStringToObject(req, "op", "page");
                cJSON_AddNumberToObject(req, "page", pg_j->valueint);
                cJSON *pr = muse_eink_stocks_patch_json(req, nullptr, nullptr);
                if (pr) cJSON_Delete(pr);
                cJSON_Delete(req);
            }
        }
    }
    cJSON *ha_slots_j = cJSON_GetObjectItem(bk, "ha_slots");
    if (cJSON_IsArray(ha_slots_j)) {
        if (muse_eink_util::ScopedNvsHandle hah("sticky_ha", NVS_READWRITE); hah) {
            int nh = cJSON_GetArraySize(ha_slots_j);
            for (int i = 0; i < nh; ++i) {
                cJSON *row = cJSON_GetArrayItem(ha_slots_j, i);
                if (!cJSON_IsArray(row) || cJSON_GetArraySize(row) < 3) continue;
                cJSON *idx_j = cJSON_GetArrayItem(row, 0);
                cJSON *ev_j = cJSON_GetArrayItem(row, 1);
                cJSON *lv_j = cJSON_GetArrayItem(row, 2);
                if (!cJSON_IsNumber(idx_j) || idx_j->valueint < 0 || idx_j->valueint >= 8) continue;
                char ek[12], lk[12];
                snprintf(ek, sizeof(ek), "e%d", idx_j->valueint);
                snprintf(lk, sizeof(lk), "l%d", idx_j->valueint);
                if (cJSON_IsString(ev_j) && ev_j->valuestring && is_valid_ha_entity_id(ev_j->valuestring)) {
                    nvs_set_str(hah, ek, ev_j->valuestring);
                }
                if (cJSON_IsString(lv_j) && lv_j->valuestring && lv_j->valuestring[0]) {
                    char clean_lbl[24] = {};
                    sticky_sanitize_utf8(lv_j->valuestring, clean_lbl, sizeof(clean_lbl));
                    if (clean_lbl[0]) nvs_set_str(hah, lk, clean_lbl);
                }
            }
            nvs_commit(hah);
        }
    }
    cJSON_Delete(bk);
    char parent[192];
    strlcpy(parent, norm, sizeof(parent));
    char *slash = strrchr(parent, '/');
    if (slash) {
        *slash = '\0';
        char img_src_dir[208];
        snprintf(img_src_dir, sizeof(img_src_dir), "%.191s/images", parent);
        struct stat st_img_dir{};
        struct stat st_sd_root{};
        if (stat(img_src_dir, &st_img_dir) == 0 && S_ISDIR(st_img_dir.st_mode)) {
            bool has_sd = (stat("/sdcard", &st_sd_root) == 0);
            if (has_sd) {
                ensure_dir("/sdcard/muse");
                ensure_dir(kSdImgDir);
            }
            sticky_flash_assets::ensureDirs();
            ensure_dir(kPushImgDir);
            DIR *d = opendir(img_src_dir);
            char *src_f = (char *)malloc(512);
            char *dst_f = (char *)malloc(512);
            if (d && src_f && dst_f) {
                struct dirent *de = nullptr;
                int restored = 0;
                while ((de = readdir(d)) != nullptr && restored < 64) {
                    if (de->d_name[0] == '.' || strchr(de->d_name, '/') != nullptr || strstr(de->d_name, "..") != nullptr) {
                        continue;
                    }
                    snprintf(src_f, 512, "%.207s/%.255s", img_src_dir, de->d_name);
                    const char *ext = strrchr(de->d_name, '.');
                    bool is_g4 = (ext && strcasecmp(ext, ".g4") == 0);
                    bool ok_copy = false;
                    size_t cb = 0;
                    if (is_g4) {
                        /* Restore .g4 push images to /storage/push_img so history image_path stays valid */
                        snprintf(dst_f, 512, "%.192s/%.255s", kPushImgDir, de->d_name);
                        if (copy_file_bounded(src_f, dst_f, 4u * 1024u * 1024u, &cb)) ok_copy = true;
                        if (has_sd) {
                            snprintf(dst_f, 512, "%.192s/%.255s", kSdImgDir, de->d_name);
                            copy_file_bounded(src_f, dst_f, 4u * 1024u * 1024u, &cb);
                        }
                    } else {
                        const char *dst_img_dir = has_sd ? kSdImgDir : kPushImgDir;
                        snprintf(dst_f, 512, "%.192s/%.255s", dst_img_dir, de->d_name);
                        if (copy_file_bounded(src_f, dst_f, 4u * 1024u * 1024u, &cb)) ok_copy = true;
                    }
                    if (ok_copy) restored++;
                }
            }
            if (d) closedir(d);
            free(src_f);
            free(dst_f);
        }
        char sen_src[208];
        snprintf(sen_src, sizeof(sen_src), "%.191s/sensors.csv", parent);
        struct stat st_sen{};
        if (stat(sen_src, &st_sen) == 0 && stat("/sdcard", &st_sd_root) == 0) {
            ensure_dir("/sdcard/muse");
            ensure_dir("/sdcard/muse/logs");
            struct stat st_cur{};
            if (stat("/sdcard/muse/logs/sensors.csv", &st_cur) != 0 || st_cur.st_size < st_sen.st_size) {
                size_t sb = 0;
                copy_file_bounded(sen_src, "/sdcard/muse/logs/sensors.csv", 2u * 1024u * 1024u, &sb);
#ifdef ESP_PLATFORM
                muse_eink_util::ensure_mutex(s_sen_mtx, s_sen_init_mux);
                if (s_sen_mtx && xSemaphoreTake(s_sen_mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
                    s_sen_preloaded = false;
                    sensors_preload_from_sd_locked();
                    xSemaphoreGive(s_sen_mtx);
                }
#else
                s_sen_preloaded = false;
#endif
            }
        }
    }
    return true;
}

/* ---- 12. Network & Selftest ---- */
extern "C" void sticky_get_ip_str(char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
#ifdef ESP_PLATFORM
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif) {
        esp_netif_ip_info_t info{};
        if (esp_netif_get_ip_info(netif, &info) == ESP_OK) {
            snprintf(out, cap, IPSTR, IP2STR(&info.ip));
        }
    }
#endif
}

extern "C" cJSON *sticky_net_status_json(void)
{
    cJSON *o = cJSON_CreateObject();
#ifdef ESP_PLATFORM
    wifi_ap_record_t ap{};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddStringToObject(o, "ssid", (const char *)ap.ssid);
        cJSON_AddNumberToObject(o, "rssi", ap.rssi);
    } else {
        cJSON_AddStringToObject(o, "ssid", "");
        cJSON_AddNumberToObject(o, "rssi", -127);
    }
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif) {
        esp_netif_ip_info_t info{};
        if (esp_netif_get_ip_info(netif, &info) == ESP_OK) {
            char ip_s[20], gw_s[20];
            snprintf(ip_s, sizeof(ip_s), IPSTR, IP2STR(&info.ip));
            snprintf(gw_s, sizeof(gw_s), IPSTR, IP2STR(&info.gw));
            cJSON_AddStringToObject(o, "ip", ip_s);
            cJSON_AddStringToObject(o, "gateway", gw_s);
        }
    }
#endif
    return o;
}

extern "C" cJSON *sticky_device_selftest_json(void)
{
    cJSON *o = cJSON_CreateObject();
#ifdef ESP_PLATFORM
    wifi_ap_record_t ap{};
    bool wifi_ok = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);
    sticky_storage_info_t st{};
    sticky_storage_get_info(&st);
    muse_power_t pw = muse_state_power();
    cJSON_AddBoolToObject(o, "wifi", wifi_ok);
    cJSON_AddBoolToObject(o, "server", wifi_ok);
    /* P1-31: avoid reporting hardcoded true for unprobed peripherals */
    cJSON_AddNullToObject(o, "mic");
    cJSON_AddNullToObject(o, "touch");
    cJSON_AddBoolToObject(o, "sensors", s_sen_count > 0);
    cJSON_AddNullToObject(o, "display");
    cJSON_AddBoolToObject(o, "sd", st.sd_present);
    cJSON_AddBoolToObject(o, "littlefs", st.littlefs_mounted);
    cJSON_AddBoolToObject(o, "battery", pw.battery_pct >= 0);
    cJSON_AddNullToObject(o, "buzzer");
    cJSON_AddBoolToObject(o, "probes_verified", false);
#endif
    return o;
}
