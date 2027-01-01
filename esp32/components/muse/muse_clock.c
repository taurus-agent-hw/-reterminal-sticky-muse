/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include "muse_clock.h"
#include "muse_owner_keys.h"
#include "sdkconfig.h"
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
#include "sticky_env_rtc.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "muse_clock";

#define NVS_NS MUSE_CLOCK_NS   /* muse_owner_keys.h: an owner change erases the offset */
#define SYNCED_MAGIC 0x434C4B53u   /* "CLKS" */

/* Survives a software restart, as the system time does. */
static RTC_NOINIT_ATTR uint32_t s_synced;
static int16_t s_offset;
static uint8_t s_flags;
static int16_t s_saved_offset;   /* what NVS holds */
static uint8_t s_saved_flags;
static bool s_loaded;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static void apply_posix_tz(int16_t offset_min)
{
    char tz[24];
    if (offset_min == 0) {
        strlcpy(tz, "UTC0", sizeof(tz));
    } else {
        int neg = -(int)offset_min;
        char sign = (neg < 0) ? '-' : '+';
        int a = (neg < 0) ? -neg : neg;
        int h = a / 60;
        int m = a % 60;
        if (m == 0) {
            snprintf(tz, sizeof(tz), "UTC%c%d", sign, h);
        } else {
            snprintf(tz, sizeof(tz), "UTC%c%d:%02d", sign, h, m);
        }
    }
    setenv("TZ", tz, 1);
    tzset();
}

static void load(void)
{
    if (s_loaded) {
        return;
    }
    s_loaded = true;
    nvs_handle_t h;
    bool has_nvs_off = false, has_nvs_fl = false;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        int16_t off;
        uint8_t fl;
        if (nvs_get_i16(h, MUSE_CLOCK_KEY_OFFSET, &off) == ESP_OK) {
            s_offset = s_saved_offset = off;
            has_nvs_off = true;
        }
        if (nvs_get_u8(h, "flags", &fl) == ESP_OK) {
            s_flags = s_saved_flags = fl;
            has_nvs_fl = true;
        }
        nvs_close(h);
    }
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (!has_nvs_off) s_offset = 480; /* Default UTC+8 (Taiwan) until app overrides */
    if (!has_nvs_fl) s_flags = 1;     /* Default 24-hour clock */
    /* Always re-seed system clock from PCF8563 on every cold boot & deep-sleep wake
     * so ESP32-S3 internal RC oscillator drift never accumulates offline. */
    if (sticky_rtc_sync_system_clock()) {
        s_synced = SYNCED_MAGIC;
    }
#endif
    apply_posix_tz(s_offset);
}

void muse_clock_set(int64_t unix_ms, bool has_offset, int16_t offset_min, bool has_flags, uint8_t flags, bool store)
{
    load();
    struct timeval tv = { .tv_sec = (time_t)(unix_ms / 1000), .tv_usec = (suseconds_t)((unix_ms % 1000) * 1000) };
    if (tv.tv_usec < 0) {
        tv.tv_sec -= 1;
        tv.tv_usec += 1000000;
    }
    settimeofday(&tv, NULL);
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    if (!sticky_rtc_write_utc(tv.tv_sec)) {
        ESP_LOGW(TAG, "sticky_rtc_write_utc failed");
    }
#endif
    portENTER_CRITICAL(&s_mux);
    if (has_offset) {
        s_offset = offset_min;
    }
    if (has_flags) {
        s_flags = flags;
    }
    bool first = s_synced != SYNCED_MAGIC;
    s_synced = SYNCED_MAGIC;
    int16_t off = s_offset;
    uint8_t fl = s_flags;
    portEXIT_CRITICAL(&s_mux);
    if (store && (off != s_saved_offset || fl != s_saved_flags)) {
        /* Only when they change: no flash write on every connection. */
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_i16(h, MUSE_CLOCK_KEY_OFFSET, off);
            nvs_set_u8(h, "flags", fl);
            if (nvs_commit(h) == ESP_OK) {
                s_saved_offset = off;
                s_saved_flags = fl;
            }
            nvs_close(h);
        }
    }
    apply_posix_tz(off);
    ESP_LOGI(TAG, "set from the phone%s: UTC offset %+d min, %s clock%s", first ? " (first since power-on)" : "",
             off, fl & 1 ? "24-hour" : "12-hour", store ? "" : " (not stored: no token proof)");
}

void muse_clock_forget_owner(void)
{
    load();
    portENTER_CRITICAL(&s_mux);
    s_offset = 0;
    s_saved_offset = 0;   /* what NVS holds once its record is erased: the next owner's offset is stored, any value */
    portEXIT_CRITICAL(&s_mux);
    apply_posix_tz(0);
}

void muse_clock_get(int64_t *unix_ms, int16_t *offset_min, uint8_t *flags)
{
    load();
    struct timeval tv;
    gettimeofday(&tv, NULL);
    portENTER_CRITICAL(&s_mux);
    bool synced = (s_synced == SYNCED_MAGIC);
    int16_t off = s_offset;
    uint8_t fl = s_flags;
    portEXIT_CRITICAL(&s_mux);
    if (unix_ms) *unix_ms = synced ? (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000 : INT64_MIN;
    if (offset_min) *offset_min = off;
    if (flags) *flags = fl;
}

bool muse_clock_local(struct tm *out)
{
    int64_t ms;
    int16_t off;
    uint8_t fl;
    muse_clock_get(&ms, &off, &fl);
    if (ms == INT64_MIN) {
        return false;
    }
    time_t t = (time_t)(ms / 1000) + (time_t)off * 60;
    gmtime_r(&t, out);
    return true;
}

bool muse_clock_local_from_utc(time_t utc, struct tm *out)
{
    if (!out) {
        return false;
    }
    int64_t ms;
    int16_t off;
    uint8_t fl;
    muse_clock_get(&ms, &off, &fl);
    time_t t = utc + (time_t)off * 60;
    gmtime_r(&t, out);
    return true;
}

bool muse_clock_24h(void)
{
    load();
    return s_flags & 1;
}

#define SNTP_MAGIC 0x534E5450u /* "SNTP" */
#define SNTP_RESYNC_INTERVAL_S (6 * 3600)

static RTC_DATA_ATTR uint32_t s_sntp_magic;
static RTC_DATA_ATTR time_t s_last_sntp_utc;
static bool s_sntp_inited;

static void sntp_rtc_write_task(void *arg)
{
    (void)arg;
#if CONFIG_MUSE_BOARD_RETERMINAL_STICKY
    time_t now = time(NULL);
    if (now >= 1704067200LL) {
        if (!sticky_rtc_write_utc(now)) {
            ESP_LOGW(TAG, "SNTP sticky_rtc_write_utc failed");
        }
    }
#endif
    vTaskDelete(NULL);
}

static void sntp_sync_cb(struct timeval *tv)
{
    load();
    portENTER_CRITICAL(&s_mux);
    s_synced = SYNCED_MAGIC;
    s_sntp_magic = SNTP_MAGIC;
    if (tv && tv->tv_sec >= 1704067200LL) {
        s_last_sntp_utc = tv->tv_sec;
    } else {
        s_last_sntp_utc = time(NULL);
    }
    portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "SNTP synced UTC=%lld", (long long)s_last_sntp_utc);
    xTaskCreate(sntp_rtc_write_task, "sntp_rtc", 3072, NULL, 3, NULL);
}

void muse_clock_on_wifi_got_ip(void)
{
    load();
    time_t now = time(NULL);
    bool need_sync = (s_synced != SYNCED_MAGIC) ||
                     (s_sntp_magic != SNTP_MAGIC) ||
                     (s_last_sntp_utc <= 0) ||
                     (now < 1704067200LL) ||
                     ((now - s_last_sntp_utc) >= SNTP_RESYNC_INTERVAL_S);
    if (!need_sync) {
        return;
    }
    if (!s_sntp_inited) {
        s_sntp_inited = true;
        esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, "time.google.com");
        esp_sntp_setservername(1, "pool.ntp.org");
        esp_sntp_setservername(2, "tw.pool.ntp.org");
        sntp_set_sync_interval((uint32_t)SNTP_RESYNC_INTERVAL_S * 1000u);
        sntp_set_time_sync_notification_cb(sntp_sync_cb);
        esp_sntp_init();
        ESP_LOGI(TAG, "SNTP initialized (interval=%ds)", SNTP_RESYNC_INTERVAL_S);
    } else {
        esp_sntp_restart();
        ESP_LOGI(TAG, "SNTP restarted for periodic calibration");
    }
}
