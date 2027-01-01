#pragma once
/* Shared header-only helpers for Muse E-Ink modules (reTerminal Sticky).
 * Centralizes strict integer parsing, UTF-8-safe bounded copy, clamping,
 * and optional ESP-IDF RAII helpers (Mutex, PSRAM, NVS) behind ESP_PLATFORM.
 */
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#ifdef ESP_PLATFORM
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_app_desc.h"
#include "nvs.h"
#endif

namespace muse_eink_util {

inline void secure_zero(void *p, size_t n)
{
    if (!p || n == 0u) return;
    volatile uint8_t *vp = static_cast<volatile uint8_t *>(p);
    while (n--) *vp++ = 0u;
}

constexpr inline int clamp_int(int v, int lo, int hi)
{
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

inline bool parse_strict_int(const char *s, int *out, int min_v, int max_v)
{
    if (!s || !out) return false;
    while (*s == ' ' || *s == '\t') ++s;
    if (*s == '\0') return false;
    errno = 0;
    char *end = nullptr;
    const long v = std::strtol(s, &end, 10);
    if (errno == ERANGE || end == s) return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != '\0') return false;
    if (v < static_cast<long>(min_v) || v > static_cast<long>(max_v)) return false;
    *out = static_cast<int>(v);
    return true;
}

inline size_t copy_utf8_safe(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u) return 0u;
    if (!src) {
        dst[0] = '\0';
        return 0u;
    }
    const size_t slen = std::strlen(src);
    size_t n = (slen < cap - 1u) ? slen : (cap - 1u);
    while (n > 0u && n < slen && (static_cast<unsigned char>(src[n]) & 0xC0u) == 0x80u) {
        --n;
    }
    std::memcpy(dst, src, n);
    dst[n] = '\0';
    return n;
}

inline size_t copy_utf8_safe_strict(char *dst, size_t cap, const char *src, size_t max_bytes = SIZE_MAX)
{
    if (!dst || cap == 0u) return 0u;
    dst[0] = '\0';
    if (!src) return 0u;
    size_t limit = cap - 1u;
    if (max_bytes < limit) limit = max_bytes;
    size_t n = 0u;
    while (n < limit && src[n] != '\0') {
        const unsigned char c = static_cast<unsigned char>(src[n]);
        size_t clen = 1u;
        if (c < 0x80u) {
            clen = 1u;
        } else if (c >= 0xC2u && c <= 0xDFu) {
            clen = 2u;
        } else if (c >= 0xE0u && c <= 0xEFu) {
            clen = 3u;
        } else if (c >= 0xF0u && c <= 0xF4u) {
            clen = 4u;
        } else {
            break; // lone continuation (0x80..0xBF), overlong 0xC0/0xC1, or invalid >= 0xF5
        }
        if (n + clen > limit) break;
        bool valid = true;
        for (size_t k = 1u; k < clen; ++k) {
            if (src[n + k] == '\0' || (static_cast<unsigned char>(src[n + k]) & 0xC0u) != 0x80u) {
                valid = false;
                break;
            }
        }
        if (!valid) break;
        if (clen == 3u) {
            const unsigned char c1 = static_cast<unsigned char>(src[n + 1u]);
            if ((c == 0xE0u && c1 < 0xA0u) || (c == 0xEDu && c1 >= 0xA0u)) break; // overlong / UTF-16 surrogate
        } else if (clen == 4u) {
            const unsigned char c1 = static_cast<unsigned char>(src[n + 1u]);
            if ((c == 0xF0u && c1 < 0x90u) || (c == 0xF4u && c1 >= 0x90u)) break; // overlong / > U+10FFFF
        }
        n += clen;
    }
    if (n > 0u) std::memcpy(dst, src, n);
    dst[n] = '\0';
    return n;
}

/* Single source of truth for firmware version (from version.txt -> PROJECT_VER -> esp_app_desc_t).
 * Strips optional "+nogit" / "-dirty" build metadata when clean==true. */
inline const char *app_version_clean(char *buf = nullptr, size_t cap = 0u)
{
#ifdef ESP_PLATFORM
    const esp_app_desc_t *d = esp_app_get_description();
    const char *v = (d && d->version[0]) ? d->version : "unknown";
#else
    const char *v = "unknown";
#endif
    if (!buf || cap == 0u) return v;
    size_t i = 0u;
    while (i + 1u < cap && v[i] != '\0' && v[i] != '+') {
        buf[i] = v[i];
        ++i;
    }
    buf[i] = '\0';
    return buf;
}

#ifdef ESP_PLATFORM
inline void *psram_malloc(size_t bytes)
{
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : std::malloc(bytes);
}

inline void *psram_calloc(size_t count, size_t size)
{
    void *p = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : std::calloc(count, size);
}

struct ScopedMutex {
    SemaphoreHandle_t mtx;
    bool locked;
    explicit ScopedMutex(SemaphoreHandle_t m, TickType_t wait = portMAX_DELAY)
        : mtx(m), locked(m != nullptr && xSemaphoreTake(m, wait) == pdTRUE) {}
    ~ScopedMutex() {
        if (locked) xSemaphoreGive(mtx);
    }
    ScopedMutex(const ScopedMutex &) = delete;
    ScopedMutex &operator=(const ScopedMutex &) = delete;
};

inline SemaphoreHandle_t ensure_mutex(SemaphoreHandle_t &mtx, portMUX_TYPE &mux)
{
    SemaphoreHandle_t cur = __atomic_load_n(&mtx, __ATOMIC_ACQUIRE);
    if (cur == nullptr) {
        SemaphoreHandle_t tmp = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&mux);
        cur = mtx;
        if (cur == nullptr) {
            __atomic_store_n(&mtx, tmp, __ATOMIC_RELEASE);
            cur = tmp;
            tmp = nullptr;
        }
        portEXIT_CRITICAL(&mux);
        if (tmp != nullptr) vSemaphoreDelete(tmp);
    }
    return cur;
}

inline uint8_t nvs_get_u8_or(const char *ns, const char *key, uint8_t fallback)
{
    uint8_t val = fallback;
    nvs_handle_t nh = 0;
    if (nvs_open(ns, NVS_READONLY, &nh) == ESP_OK) {
        nvs_get_u8(nh, key, &val);
        nvs_close(nh);
    }
    return val;
}

struct ScopedNvsHandle {
    nvs_handle_t h = 0;
    bool ok = false;
    ScopedNvsHandle(const char *ns, nvs_open_mode_t mode)
    {
        ok = (ns != nullptr && nvs_open(ns, mode, &h) == ESP_OK);
    }
    ~ScopedNvsHandle()
    {
        if (ok) nvs_close(h);
    }
    ScopedNvsHandle(const ScopedNvsHandle &) = delete;
    ScopedNvsHandle &operator=(const ScopedNvsHandle &) = delete;
    explicit operator bool() const { return ok; }
    operator nvs_handle_t() const { return h; }
};

inline bool nvs_set_u8_commit(const char *ns, const char *key, uint8_t val)
{
    ScopedNvsHandle nh(ns, NVS_READWRITE);
    if (!nh) return false;
    const esp_err_t e1 = nvs_set_u8(nh, key, val);
    return (e1 == ESP_OK) && (nvs_commit(nh) == ESP_OK);
}

inline bool nvs_erase_all_commit(const char *ns)
{
    ScopedNvsHandle nh(ns, NVS_READWRITE);
    if (!nh) return false;
    const esp_err_t e1 = nvs_erase_all(nh);
    return (e1 == ESP_OK) && (nvs_commit(nh) == ESP_OK);
}
#endif

inline int days_in_month(int y, int m)
{
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1) m = 1;
    if (m > 12) m = 12;
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0))) return 29;
    return kDays[m - 1];
}

}  // namespace muse_eink_util
