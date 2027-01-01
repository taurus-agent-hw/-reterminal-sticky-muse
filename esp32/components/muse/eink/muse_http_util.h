#pragma once
/* Shared HTTP/HTTPS client configuration helper for Muse E-Ink modules
 * (HA, Stocks, Weather) on reTerminal Sticky.
 *
 * Centralizes:
 *   - TLS certificate bundle attachment (strictly for https:// URLs)
 *   - disable_auto_redirect = true (SSRF / unexpected redirect guard)
 *   - Bounded timeout_ms [kMinTimeoutMs, kMaxTimeoutMs]
 */
#include <cstddef>
#include <cstring>
#include <strings.h>

#ifdef ESP_PLATFORM
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#endif

namespace muse_http_util {

static constexpr int kMinTimeoutMs = 1000;
static constexpr int kDefaultTimeoutMs = 4500;
static constexpr int kMaxTimeoutMs = 8000;

constexpr inline int clamp_timeout_ms(int timeout_ms)
{
    if (timeout_ms <= 0) return kDefaultTimeoutMs;
    if (timeout_ms < kMinTimeoutMs) return kMinTimeoutMs;
    if (timeout_ms > kMaxTimeoutMs) return kMaxTimeoutMs;
    return timeout_ms;
}

inline bool is_https_url(const char *url)
{
    return (url != nullptr) && (strncasecmp(url, "https://", 8) == 0);
}

#ifdef ESP_PLATFORM
inline esp_http_client_config_t make_http_config(const char *url,
                                                 int timeout_ms = kDefaultTimeoutMs,
                                                 int rx_buf = 2048,
                                                 int tx_buf = 512)
{
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = clamp_timeout_ms(timeout_ms);
    if (rx_buf > 0) cfg.buffer_size = rx_buf;
    if (tx_buf > 0) cfg.buffer_size_tx = tx_buf;
    cfg.disable_auto_redirect = true;
    if (is_https_url(url)) {
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
    return cfg;
}
#endif

}  // namespace muse_http_util
