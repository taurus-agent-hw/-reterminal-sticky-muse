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

#include "muse_bootguard.h"
#include "muse_local_press.h"
#include "muse_restart.h"
#include "sdk_token_console.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_app_desc.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#include "esp_wifi.h"
#include "identity.h"
#include "wifi_known.h"
#include "wifi_mgr.h"
#include "network_proxy_tls.h"
#if CONFIG_MUSE_ENABLED
#include "muse_link.h"
#include "muse_settings.h"
#endif
#include "token_fp.h"
#if CONFIG_HOMEHUB_VOICE && !CONFIG_MUSE_ENABLED
#include "voice.h"   // vol= (the bench volume)
#endif

// The chip's own USB port, where it has one and the log goes to it.
#define USJ_CONSOLE (SOC_USB_SERIAL_JTAG_SUPPORTED && \
                     (CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG || CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG))
#if USJ_CONSOLE
#include "driver/usb_serial_jtag.h"
#include "hal/usb_serial_jtag_ll.h"
#endif

static const char *TAG = "link.sdk_token";

#define COMMAND "sdk_token="
// SDK-token or per-network proxy JSON command, including the leading '>'.
#define COMMAND_LINE_MAX 1024

static bool proxy_command(const char *line) {
    const char *prefix = "wifi_proxy=";
    if (strncmp(line, prefix, strlen(prefix))) return false;
    cJSON *root = cJSON_Parse(line + strlen(prefix));
    cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    cJSON *object = cJSON_GetObjectItemCaseSensitive(root, "proxy");
    network_proxy_config_t proxy = {0};
    const char *result = "error invalid";
    if (!cJSON_IsString(ssid) || !ssid->valuestring[0]
        || strlen(ssid->valuestring) > WIFI_KNOWN_SSID_MAX) goto done;
    if (object) {
        if (!network_proxy_parse(object, &proxy)) goto done;
#if CONFIG_MUSE_ENABLED
        result = muse_link_wifi_proxy_set(ssid->valuestring, &proxy) ? "saving" : "error busy_or_unknown_network";
#else
        bool ok = wifi_known_set_proxy(ssid->valuestring, &proxy);
        network_proxy_config_t check;
        ok = ok && wifi_known_get_proxy(ssid->valuestring, &check)
             && network_proxy_equal(&check, &proxy);
        network_proxy_wipe(&check, sizeof(check));
        result = ok ? "saved" : "error storage_or_unknown_network";
        wifi_config_t current;
        if (ok && esp_wifi_get_config(WIFI_IF_STA, &current) == ESP_OK
            && !strncmp((const char *)current.sta.ssid, ssid->valuestring, sizeof(current.sta.ssid))) {
            // The normal reconnect path picks up the stored proxy.
            network_proxy_set_active(&proxy);
        }
#endif
    } else {
#if CONFIG_MUSE_ENABLED
        int state = muse_link_wifi_proxy_get(ssid->valuestring, &proxy);
#else
        int state = wifi_known_get_proxy(ssid->valuestring, &proxy) ? 0 : -1;
#endif
        if (state < 0) { result = state == -2 ? "error storage" : "error unknown_network"; goto done; }
        // Status deliberately excludes user names and passwords.
        cJSON *status = cJSON_CreateObject();
        bool built = status && cJSON_AddStringToObject(status, "ssid", ssid->valuestring)
            && cJSON_AddStringToObject(status, "type", proxy.type == NETWORK_PROXY_OFF ? "off"
                : proxy.type == NETWORK_PROXY_HTTP ? "http" : proxy.type == NETWORK_PROXY_SOCKS5 ? "socks5" : "invalid")
            && cJSON_AddStringToObject(status, "host", proxy.host)
            && cJSON_AddNumberToObject(status, "port", proxy.port)
            && cJSON_AddBoolToObject(status, "authenticated", proxy.username[0] != 0)
            && cJSON_AddBoolToObject(status, "saving", state == 1);
        char *text = built ? cJSON_PrintUnformatted(status) : NULL;
        if (text) printf("@wifi_proxy %s\n", text);
        else printf("@wifi_proxy error memory\n");
        cJSON_free(text);
        cJSON_Delete(status);
        result = NULL;
    }
done:
    network_proxy_wipe(&proxy, sizeof(proxy));
    network_proxy_delete_json(root);
    if (result) printf("@wifi_proxy %s\n", result);
    fflush(stdout);
    return true;
}


static bool parse_strict_int(const char *s, int *out) {
    if (!s || !s[0] || !out) return false;
    errno = 0;
    char *end = NULL;
    long val = strtol(s, &end, 10);
    if (errno == ERANGE || end == s || !end || *end != '\0') return false;
    if (val < INT_MIN || val > INT_MAX) return false;
    *out = (int)val;
    return true;
}

static bool env_provisioning_command(const char *line) {
    if (strncmp(line, "wifi=", 5) == 0) {
        cJSON *root = cJSON_Parse(line + 5);
        cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
        cJSON *pass = cJSON_GetObjectItemCaseSensitive(root, "pass");
        if (!pass) pass = cJSON_GetObjectItemCaseSensitive(root, "password");
        const char *res = "error invalid";
        if (cJSON_IsString(ssid) && ssid->valuestring && ssid->valuestring[0] &&
            strlen(ssid->valuestring) <= WIFI_KNOWN_SSID_MAX &&
            (!pass || (cJSON_IsString(pass) && pass->valuestring))) {
            const char *pw = (pass && cJSON_IsString(pass) && pass->valuestring) ? pass->valuestring : "";
            if (strlen(pw) <= WIFI_KNOWN_PASS_MAX) {
                bool ok = wifi_known_remember(ssid->valuestring, pw, false);
#if CONFIG_MUSE_ENABLED
                muse_settings_set_wifi_on(true);
                muse_settings_set_wifi(ssid->valuestring, pw);
#endif
                res = ok ? "ok" : "error storage";
            }
        }
        network_proxy_delete_json(root);
        printf("@wifi %s\n", res);
        fflush(stdout);
        return true;
    }
#if CONFIG_MUSE_ENABLED
    if (strncmp(line, "vol=", 4) == 0) {
        int pct = 0;
        if (!parse_strict_int(line + 4, &pct)) {
            printf("@vol error invalid\n");
        } else {
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            muse_settings_set_volume(pct);
            printf("@vol ok %d\n", pct);
        }
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "sleep=", 6) == 0) {
        int secs = 0;
        if (!parse_strict_int(line + 6, &secs)) {
            printf("@sleep error invalid\n");
        } else {
            if (secs < 0) secs = 0;
            if (secs > 86400) secs = 86400;
            muse_settings_set_sleep_s(secs);
            printf("@sleep ok %d\n", secs);
        }
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "sleep_charged=", 14) == 0) {
        int v = 0;
        if (!parse_strict_int(line + 14, &v)) {
            printf("@sleep_charged error invalid\n");
        } else {
            bool always = (v != 0);
            muse_settings_set_sleep_when_charged(always);
            printf("@sleep_charged ok %d\n", always ? 1 : 0);
        }
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "hw_url=", 7) == 0) {
        const char *url = line + 7;
        size_t ulen = strlen(url);
        bool clean = (ulen < 192U);
        if (clean && ulen > 0) {
            if (!((strncmp(url, "http://", 7) == 0 && ulen > 7) ||
                  (strncmp(url, "https://", 8) == 0 && ulen > 8))) {
                clean = false;
            }
        }
        for (size_t i = 0; i < ulen && clean; i++) {
            unsigned char ch = (unsigned char)url[i];
            if (ch < 0x21 || ch >= 0x7f) clean = false;
        }
        const char *res = "error invalid";
        if (clean) {
            nvs_handle_t h = 0;
            res = "error storage";
            if (nvs_open("taurus_ime", NVS_READWRITE, &h) == ESP_OK) {
                esp_err_t err = ulen ? nvs_set_str(h, "hw_url", url) : nvs_erase_key(h, "hw_url");
                if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
                if (err == ESP_OK && nvs_commit(h) == ESP_OK) res = "ok";
                nvs_close(h);
            }
        }
        printf("@hw_url %s\n", res);
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "finnhub_key=", 12) == 0) {
        const char *kv = line + 12;
        size_t klen = strlen(kv);
        bool clean = (klen <= 96);
        for (size_t i = 0; i < klen && clean; i++) {
            unsigned char ch = (unsigned char)kv[i];
            if (ch < 0x21 || ch >= 0x7f) clean = false;
        }
        const char *res = "error invalid";
        if (clean) {
            nvs_handle_t h = 0;
            res = "error storage";
            if (nvs_open("sticky_stk", NVS_READWRITE, &h) == ESP_OK) {
                esp_err_t err = klen ? nvs_set_str(h, "finnhub_key", kv) : nvs_erase_key(h, "finnhub_key");
                if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
                if (err == ESP_OK && nvs_commit(h) == ESP_OK) res = "ok";
                nvs_close(h);
            }
        }
        printf("@finnhub_key %s\n", res);
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "ha_url=", 7) == 0 || strncmp(line, "ha_token=", 9) == 0) {
        const bool is_url = (strncmp(line, "ha_url=", 7) == 0);
        const char *kv = line + (is_url ? 7 : 9);
        size_t klen = strlen(kv);
        bool clean = (klen <= (is_url ? 127U : 255U));
        if (clean && is_url && klen > 0) {
            if (!((strncmp(kv, "http://", 7) == 0 && klen > 7) ||
                  (strncmp(kv, "https://", 8) == 0 && klen > 8))) {
                clean = false;
            }
        }
        for (size_t i = 0; i < klen && clean; i++) {
            unsigned char ch = (unsigned char)kv[i];
            if (ch < 0x21 || ch >= 0x7f) clean = false;
        }
        const char *res = "error invalid";
        if (clean) {
            nvs_handle_t h = 0;
            res = "error storage";
            if (nvs_open("sticky_ha", NVS_READWRITE, &h) == ESP_OK) {
                const char *nkey = is_url ? "ha_url" : "ha_token";
                esp_err_t err = klen ? nvs_set_str(h, nkey, kv) : nvs_erase_key(h, nkey);
                if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
                if (err == ESP_OK && nvs_commit(h) == ESP_OK) res = "ok";
                nvs_close(h);
            }
        }
        printf("@%s %s\n", is_url ? "ha_url" : "ha_token", res);
        fflush(stdout);
        return true;
    }
    if ((strncmp(line, "ha_e", 4) == 0 || strncmp(line, "ha_l", 4) == 0) &&
        line[4] >= '0' && line[4] <= '7' && line[5] == '=') {
        const bool is_ent = (line[3] == 'e');
        const int idx = line[4] - '0';
        const char *kv = line + 6;
        size_t klen = strlen(kv);
        bool clean = (klen <= (is_ent ? 63U : 23U));
        if (is_ent) {
            for (size_t i = 0; i < klen && clean; i++) {
                unsigned char ch = (unsigned char)kv[i];
                if (ch < 0x21 || ch >= 0x7f) clean = false;
            }
            if (clean && klen > 0 && strchr(kv, '.') == NULL) clean = false;
        } else {
            for (size_t i = 0; i < klen && clean; i++) {
                unsigned char ch = (unsigned char)kv[i];
                if (ch < 0x20 || ch == 0x7f) clean = false;
            }
        }
        const char *res = "error invalid";
        if (clean) {
            nvs_handle_t h = 0;
            res = "error storage";
            if (nvs_open("sticky_ha", NVS_READWRITE, &h) == ESP_OK) {
                char nkey[4] = {is_ent ? 'e' : 'l', (char)('0' + idx), '\0', '\0'};
                esp_err_t err = klen ? nvs_set_str(h, nkey, kv) : nvs_erase_key(h, nkey);
                if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
                if (err == ESP_OK && nvs_commit(h) == ESP_OK) res = "ok";
                nvs_close(h);
            }
        }
        printf("@ha_%c%d %s\n", is_ent ? 'e' : 'l', idx, res);
        fflush(stdout);
        return true;
    }
    if (strcmp(line, "env_status") == 0) {
        const char *tok = identity_sdk_token();
        char ssid[MUSE_SSID_MAX + 1] = {0};
        char pass[MUSE_PASS_MAX + 1] = {0};
        muse_settings_wifi(ssid, pass);
        network_proxy_wipe(pass, sizeof(pass));
        cJSON *st = cJSON_CreateObject();
        if (st) {
            cJSON_AddBoolToObject(st, "token_set", tok && tok[0] != 0);
            cJSON_AddStringToObject(st, "wifi_ssid", ssid);
            cJSON_AddBoolToObject(st, "wifi_on", muse_settings_wifi_on());
            cJSON_AddNumberToObject(st, "vol", muse_settings_volume());
            cJSON_AddNumberToObject(st, "sleep_s", muse_settings_sleep_s());
            cJSON_AddBoolToObject(st, "sleep_charged", muse_settings_sleep_when_charged());
            char hw_url[192] = {0};
            nvs_handle_t nh = 0;
            if (nvs_open("taurus_ime", NVS_READONLY, &nh) == ESP_OK) {
                size_t hl = sizeof(hw_url);
                if (nvs_get_str(nh, "hw_url", hw_url, &hl) != ESP_OK) hw_url[0] = 0;
                nvs_close(nh);
            }
            cJSON_AddStringToObject(st, "hw_url", hw_url);
            bool fh_ok = false;
            if (nvs_open("sticky_stk", NVS_READONLY, &nh) == ESP_OK) {
                size_t fl = 0;
                if (nvs_get_str(nh, "finnhub_key", NULL, &fl) == ESP_OK && fl > 1) fh_ok = true;
                nvs_close(nh);
            }
            cJSON_AddBoolToObject(st, "finnhub_configured", fh_ok);
            bool ha_ok = false;
            if (nvs_open("sticky_ha", NVS_READONLY, &nh) == ESP_OK) {
                size_t ul = 0, tl = 0;
                if (nvs_get_str(nh, "ha_url", NULL, &ul) == ESP_OK && ul > 1 &&
                    nvs_get_str(nh, "ha_token", NULL, &tl) == ESP_OK && tl > 1) ha_ok = true;
                nvs_close(nh);
            }
            cJSON_AddBoolToObject(st, "ha_configured", ha_ok);
            cJSON *ha_slots = cJSON_CreateArray();
            if (ha_slots) {
                if (nvs_open("sticky_ha", NVS_READONLY, &nh) == ESP_OK) {
                    for (int i = 0; i < 8; i++) {
                        char ek[4] = {'e', (char)('0' + i), '\0', '\0'};
                        char lk[4] = {'l', (char)('0' + i), '\0', '\0'};
                        char ev[64] = {0}, lv[24] = {0};
                        size_t el = sizeof(ev), ll = sizeof(lv);
                        bool has_e = (nvs_get_str(nh, ek, ev, &el) == ESP_OK && ev[0]);
                        bool has_l = (nvs_get_str(nh, lk, lv, &ll) == ESP_OK && lv[0]);
                        if (has_e || has_l) {
                            cJSON *it = cJSON_CreateObject();
                            if (it) {
                                cJSON_AddNumberToObject(it, "slot", i);
                                if (has_e) cJSON_AddStringToObject(it, "entity", ev);
                                if (has_l) cJSON_AddStringToObject(it, "label", lv);
                                cJSON_AddItemToArray(ha_slots, it);
                            }
                        }
                    }
                    nvs_close(nh);
                }
                cJSON_AddItemToObject(st, "ha_slots", ha_slots);
            }
            char *txt = cJSON_PrintUnformatted(st);
            if (txt) {
                printf("@env_status %s\n", txt);
                cJSON_free(txt);
            }
            cJSON_Delete(st);
        }
        fflush(stdout);
        return true;
    }
#endif
    return false;
}

bool sdk_token_console_command(const char *line) {
    if (proxy_command(line)) return true;
    if (env_provisioning_command(line)) return true;
    if (!strcmp(line, "version")) {
        // The web flasher reads the version back before it says Done.
        printf("@version %s\n", esp_app_get_description()->version);
        fflush(stdout);
        return true;
    }
#if CONFIG_HOMEHUB_VOICE && !CONFIG_MUSE_ENABLED
    // The bench volume (RAM only); the Muse boards' console has its own.
    if (voice_volume_word(line)) return true;
#endif
    // hang=task|int (the watchdogs' hardware check: a task or interrupt watchdog reset
    // on purpose, muse_restart_test_hang). USB only: the Nordic UART doesn't
    // reach this console.
    if (!strncmp(line, "hang", 4) && (!line[4] || line[4] == '=')) {
        char out[80];
        muse_restart_hang_word(line, out, sizeof(out));
        printf("@%s\n", out);
        fflush(stdout);
        return true;
    }
    // safe=0 / safe.off (in SAFE: Muse on and a planned restart) and guard?.
    char safe[64];
    if (muse_bootguard_console_word(line, safe, sizeof(safe))) {
        if (safe[0]) {
            printf("@%s\n", safe);
            fflush(stdout);
        }
        return true;
    }
    if (strncmp(line, COMMAND, strlen(COMMAND)) != 0) return false;
    const char *token = line + strlen(COMMAND);
    if (!identity_sdk_token_valid(token)) {
        ESP_LOGW(TAG, "not an SDK token");
        printf("@sdk_token error invalid\n");
        fflush(stdout);
        return true;
    }
    if (!identity_set_sdk_token(token)) {
        ESP_LOGE(TAG, "couldn't store the SDK token");
        printf("@sdk_token error storage\n");
        fflush(stdout);
        return true;
    }
    char fp[TOKEN_FP_TEXT_LEN];
    ESP_LOGI(TAG, "stored the SDK token (%s), restarting to use it", token_fp_text(token, fp));
    printf("@sdk_token ok\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(500));   // let the answer reach the host
    muse_restart_soon(MUSE_RESTART_SETUP);   // off the console task's stack
    return true;
}

// Collects bytes into a line and runs it on '\n' if it starts with '>'.
// Longer lines are dropped.
typedef struct {
    char buf[COMMAND_LINE_MAX];
    size_t len;
    bool overflow;
} line_reader_t;

static void feed(line_reader_t *r, char c) {
    if (c == '\r') return;
    if (c != '\n') {
        if (r->len < sizeof(r->buf) - 1) {
            r->buf[r->len++] = c;
        } else {
            r->overflow = true;
        }
        return;
    }
    r->buf[r->len] = '\0';
    // update.arm (the wired console's arm: this link updates with no press) only here, the wired console's line
    // reader: never a word another path relays.
    if (!r->overflow && r->buf[0] == '>' && !muse_local_press_console(r->buf + 1)) sdk_token_console_command(r->buf + 1);
    network_proxy_wipe(r->buf, sizeof(r->buf));
    r->len = 0;
    r->overflow = false;
}

#if CONFIG_ESP_CONSOLE_UART
static void uart_task(void *arg) {
    (void)arg;
    line_reader_t r = {0};
    for (;;) {
        uint8_t c;
        if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &c, 1, portMAX_DELAY) == 1) feed(&r, (char)c);
    }
}
#endif

#if USJ_CONSOLE
static void usj_task(void *arg) {
    (void)arg;
    line_reader_t r = {0};
    for (;;) {
        uint8_t c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) == 1) feed(&r, (char)c);
    }
}
#endif

void sdk_token_console_start(void) {
#if CONFIG_ESP_CONSOLE_UART
    // With the driver installed, the log goes through it too, so it can't
    // interleave with what the driver sends.
    if (uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, COMMAND_LINE_MAX, 0, 0, NULL, 0) == ESP_OK) {
        uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
        xTaskCreate(uart_task, "sdk_token_uart", 4096, NULL, 3, NULL);
    } else {
        ESP_LOGW(TAG, "no console UART; can't set the SDK token over it");
    }
#endif
#if USJ_CONSOLE
    // Firmware flashed before this one can leave the port's interrupts on,
    // and they outlast a reset: M5Stack's CoreMatrix factory firmware leaves
    // the 1 ms start-of-frame one on, which the driver doesn't handle, so its
    // handler would run without end and stop the boot. The driver turns on
    // the ones it uses.
    usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = COMMAND_LINE_MAX;
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
        xTaskCreate(usj_task, "sdk_token_usj", 4096, NULL, 3, NULL);
    } else {
        ESP_LOGW(TAG, "no USB Serial/JTAG driver; can't set the SDK token over it");
    }
#endif
}
