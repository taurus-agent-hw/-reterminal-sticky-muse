#include "muse_nvs_store.h"
#include <cstdint>
#include <cstring>
#include <strings.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "nvs_flash.h"

namespace {

static const char *TAG = "muse.nvs_store";

struct LegacyMap {
    const char *legacy_ns;
    const char *target_ns;
    const char *prefix;
};

static constexpr LegacyMap kLegacyMaps[] = {
    {"land",        "ms_sys",  "ln_"},
    {"sticky_boot", "ms_sys",  "bt_"},
    {"sticky_cfg",  "ms_sys",  "cf_"},
    {"sticky_ui",   "ms_sys",  "ui_"},
    {"ui_bar",      "ms_sys",  "br_"},
    {"sticky_push", "ms_comm", "ps_"},
    {"sticky_qr",   "ms_comm", "qr_"},
    {"sticky_ha",   "ms_comm", "ha_"},
    {"sticky_stk",  "ms_comm", "sk_"},
    {"sticky_kbd",  "ms_ime",  "kb_"},
    {"taurus_ime",  "ms_ime",  "im_"},
    {"taurus_mru",  "ms_ime",  "mr_"},
    {"muse_games",  "ms_apps", "gm_"},
};

static void secure_zero(void *ptr, size_t n)
{
    volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
    for (size_t i = 0; i < n; ++i) {
        p[i] = 0u;
    }
}

static bool is_sensitive_nvs_key(const char *key)
{
    if (!key || !key[0]) return false;
    return (strcasecmp(key, "finnhub_key") == 0 ||
            strcasecmp(key, "token") == 0 ||
            strcasecmp(key, "ha_token") == 0 ||
            strcasecmp(key, "api_key") == 0 ||
            strcasecmp(key, "secret") == 0 ||
            strcasecmp(key, "password") == 0);
}

static void mirror_namespace_u8_i32_str(const LegacyMap &m)
{
    nvs_handle_t src = 0;
    if (nvs_open(m.legacy_ns, NVS_READONLY, &src) != ESP_OK) return;

    nvs_iterator_t it = nullptr;
    esp_err_t err = nvs_entry_find("nvs", m.legacy_ns, NVS_TYPE_ANY, &it);
    if (err != ESP_OK || !it) {
        nvs_close(src);
        return;
    }

    nvs_handle_t dst = 0;
    if (nvs_open(m.target_ns, NVS_READWRITE, &dst) != ESP_OK) {
        nvs_release_iterator(it);
        nvs_close(src);
        return;
    }

    bool dirty = false;
    while (err == ESP_OK && it != nullptr) {
        nvs_entry_info_t info{};
        nvs_entry_info(it, &info);
        if (is_sensitive_nvs_key(info.key)) {
            ESP_LOGI(TAG, "Skipping sensitive key %s/%s from NVS mirror", m.legacy_ns, info.key);
            err = nvs_entry_next(&it);
            continue;
        }
        const size_t key_len = std::strlen(info.key);
        const size_t pfx_len = std::strlen(m.prefix);
        if (pfx_len + key_len >= 16u) {
            ESP_LOGW(TAG, "Skipping overlong key %s/%s (would truncate)", m.legacy_ns, info.key);
            err = nvs_entry_next(&it);
            continue;
        }
        char new_key[16] = {};
        /* NVS key max length is 15 chars + NUL */
        snprintf(new_key, sizeof(new_key), "%s%s", m.prefix, info.key);
        if (info.type == NVS_TYPE_U8) {
            uint8_t v = 0;
            if (nvs_get_u8(src, info.key, &v) == ESP_OK &&
                muse_nvs_set_u8_if_changed(dst, new_key, v)) {
                dirty = true;
            }
        } else if (info.type == NVS_TYPE_I32) {
            int32_t v = 0;
            if (nvs_get_i32(src, info.key, &v) == ESP_OK &&
                muse_nvs_set_i32_if_changed(dst, new_key, v)) {
                dirty = true;
            }
        } else if (info.type == NVS_TYPE_STR) {
            size_t len = 0;
            if (nvs_get_str(src, info.key, nullptr, &len) == ESP_OK && len > 0 && len <= 256) {
                char buf[256] = {};
                if (nvs_get_str(src, info.key, buf, &len) == ESP_OK &&
                    muse_nvs_set_str_if_changed(dst, new_key, buf)) {
                    dirty = true;
                }
                secure_zero(buf, sizeof(buf));
            }
        }
        err = nvs_entry_next(&it);
    }
    if (it) nvs_release_iterator(it);
    if (dirty) nvs_commit(dst);
    nvs_close(dst);
    nvs_close(src);
}

}  // namespace

extern "C" bool muse_nvs_set_u8_if_changed(nvs_handle_t h, const char *key, uint8_t val)
{
    uint8_t cur = 0;
    if (nvs_get_u8(h, key, &cur) == ESP_OK && cur == val) return false;
    return nvs_set_u8(h, key, val) == ESP_OK;
}

extern "C" bool muse_nvs_set_i32_if_changed(nvs_handle_t h, const char *key, int32_t val)
{
    int32_t cur = 0;
    if (nvs_get_i32(h, key, &cur) == ESP_OK && cur == val) return false;
    return nvs_set_i32(h, key, val) == ESP_OK;
}

extern "C" bool muse_nvs_set_str_if_changed(nvs_handle_t h, const char *key, const char *val)
{
    if (!val) val = "";
    size_t len = 0;
    if (nvs_get_str(h, key, nullptr, &len) == ESP_OK && len == std::strlen(val) + 1u && len <= 256u) {
        char cur[256] = {};
        if (nvs_get_str(h, key, cur, &len) == ESP_OK && std::strcmp(cur, val) == 0) {
            secure_zero(cur, sizeof(cur));
            return false;
        }
        secure_zero(cur, sizeof(cur));
    }
    return nvs_set_str(h, key, val) == ESP_OK;
}

/* Set MUSE_NVS_ENABLE_MIRROR=1 only after all readers migrate to ms_sys/ms_comm/ms_ime/ms_apps.
 * Disabled by default to avoid duplicating data inside the 48 KB nvs partition. */
#ifndef MUSE_NVS_ENABLE_MIRROR
#define MUSE_NVS_ENABLE_MIRROR 0
#endif

extern "C" void muse_nvs_store_migrate_if_needed(void)
{
#if !MUSE_NVS_ENABLE_MIRROR
    (void)kLegacyMaps;
    (void)is_sensitive_nvs_key;
    (void)mirror_namespace_u8_i32_str;
    return;
#else
    nvs_handle_t sys = 0;
    if (nvs_open("ms_sys", NVS_READWRITE, &sys) != ESP_OK) return;
    uint8_t ver = 0;
    if (nvs_get_u8(sys, "mig_ver", &ver) == ESP_OK && ver >= 1u) {
        nvs_close(sys);
        return;
    }
    nvs_close(sys);

    for (const auto &m : kLegacyMaps) {
        mirror_namespace_u8_i32_str(m);
    }

    if (nvs_open("ms_sys", NVS_READWRITE, &sys) == ESP_OK) {
        if (muse_nvs_set_u8_if_changed(sys, "mig_ver", 1u)) {
            nvs_commit(sys);
        }
        nvs_close(sys);
    }
    ESP_LOGI(TAG, "Consolidated NVS snapshot mirror complete (13 -> 4 groups, mig_ver=1)");
#endif
}
#else
extern "C" void muse_nvs_store_migrate_if_needed(void) {}
#endif
