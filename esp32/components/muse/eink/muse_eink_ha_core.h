#pragma once
/*
 * Muse Sticky Native Home Assistant (HA) Control Core (TB03)
 * Pure C++17, zero heap allocation, designed for 4.26" 480x800 / 800x480 e-paper.
 *
 * Design aligned with Taurus two-layer HA control principles:
 *  - Layer 1: Device tiles with instant optimistic ON/OFF toggle & compact badges
 *  - Layer 2: Precision [-] [===track===] [+] slider with 2500ms optimistic TTL
 *  - Wire format: Compact CSV "i,k,n,o,p,K" matching Muse v2.9.61+ ha.op protocol
 *    to keep link.register and AI payloads well below the 8 KB ceiling.
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "muse_eink_util.h"
#include <cstring>

namespace muse_eink {
namespace ha {

static constexpr int kMaxDevices = 12;
static constexpr int kNameBufCap = 32;
static constexpr uint32_t kDefaultOptTtlMs = 2500u;

enum class DeviceKind : uint8_t {
    Unknown = 0,
    Light   = 1, /* o=on/off, p=brightness 0..100, K=color temp 2700..6500 */
    Fan     = 2, /* o=on/off, p=speed 0..100 */
    Speaker = 3, /* o=playing, p=volume 0..100, K=muted(1)/unmuted(0) */
    Switch  = 4, /* o=on/off */
    Climate = 5, /* o=on/off, p=target temp C (16..30) */
    Cover   = 6, /* o=open/closed, p=position 0..100 */
};

struct Device {
    char id[24] = {};
    DeviceKind kind = DeviceKind::Unknown;
    char name[kNameBufCap] = {};
    bool on = false;
    int16_t pct = 0;        /* brightness / speed / volume / temp / position */
    int16_t aux = 0;        /* kelvin (Light) or mute flag (Speaker) */
    /* Optimistic UI override state */
    bool opt_on_active = false;
    bool opt_on_val = false;
    uint32_t opt_on_ms = 0;
    bool opt_pct_active = false;
    int16_t opt_pct_val = 0;
    uint32_t opt_pct_ms = 0;
};

struct SliderGeom {
    int16_t minus_x0;
    int16_t minus_x1;
    int16_t track_x0;
    int16_t track_x1;
    int16_t plus_x0;
    int16_t plus_x1;
};

/* Portrait (480px) & Landscape (800px modal/column) generous >= 48px touch targets */
static constexpr SliderGeom kPortraitSlider  = {16, 68, 78, 402, 412, 464};
static constexpr SliderGeom kLandscapeSlider = {20, 72, 82, 420, 430, 482};

inline const SliderGeom &slider_geom_for(bool landscape)
{
    return landscape ? kLandscapeSlider : kPortraitSlider;
}

inline int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

inline void copy_utf8_safe(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t max_b = cap - 1;
    size_t len = 0;
    while (src[len] != '\0') {
        unsigned char c = static_cast<unsigned char>(src[len]);
        size_t clen = 1;
        if (c >= 0xC2 && c <= 0xDF) clen = 2;
        else if (c >= 0xE0 && c <= 0xEF) clen = 3;
        else if (c >= 0xF0 && c <= 0xF4) clen = 4;
        else if (c >= 0x80) break;
        if (len + clen > max_b) break;
        bool valid = true;
        for (size_t k = 1; k < clen; ++k) {
            if ((static_cast<unsigned char>(src[len + k]) & 0xC0) != 0x80) {
                valid = false;
                break;
            }
        }
        if (valid && clen >= 3) {
            const unsigned char c1 = static_cast<unsigned char>(src[len + 1]);
            if ((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 >= 0xA0) ||
                (c == 0xF0 && c1 < 0x90) || (c == 0xF4 && c1 >= 0x90)) {
                valid = false;
            }
        }
        if (!valid) break;
        memcpy(dst + len, src + len, clen);
        len += clen;
    }
    dst[len] = '\0';
}

inline void set_optimistic_toggle(Device &d, bool next_on, uint32_t now_ms)
{
    d.opt_on_active = true;
    d.opt_on_val = next_on;
    d.opt_on_ms = now_ms;
}

inline bool resolve_on(Device &d, uint32_t now_ms, uint32_t ttl_ms = kDefaultOptTtlMs)
{
    if (d.opt_on_active) {
        if (d.on == d.opt_on_val || (uint32_t)(now_ms - d.opt_on_ms) >= ttl_ms) {
            d.opt_on_active = false;
        } else {
            return d.opt_on_val;
        }
    }
    return d.on;
}

inline void set_optimistic_slider(Device &d, int val, uint32_t now_ms)
{
    d.opt_pct_active = true;
    d.opt_pct_val = static_cast<int16_t>(val);
    d.opt_pct_ms = now_ms;
}

inline int resolve_slider(Device &d, uint32_t now_ms, int tolerance = 1,
                          uint32_t ttl_ms = kDefaultOptTtlMs)
{
    if (d.opt_pct_active) {
        int diff = (int)d.pct - (int)d.opt_pct_val;
        if (diff < 0) diff = -diff;
        if (diff <= tolerance || (uint32_t)(now_ms - d.opt_pct_ms) >= ttl_ms) {
            d.opt_pct_active = false;
        } else {
            return d.opt_pct_val;
        }
    }
    return d.pct;
}

inline int resolve_slider_touch(const SliderGeom &g, int tx, int cur_val,
                                int min_val, int max_val, int step = 5)
{
    if (max_val <= min_val) return min_val;
    const int s = (step > 0) ? step : 1;
    if (tx >= g.minus_x0 && tx <= g.minus_x1) {
        return clamp_int(cur_val - s, min_val, max_val);
    }
    if (tx >= g.plus_x0 && tx <= g.plus_x1) {
        return clamp_int(cur_val + s, min_val, max_val);
    }
    if (tx >= g.track_x0 && tx <= g.track_x1) {
        int w = g.track_x1 - g.track_x0;
        if (w <= 0) return cur_val;
        int raw = min_val + ((tx - g.track_x0) * (max_val - min_val) + w / 2) / w;
        if (s > 1) {
            raw = min_val + ((raw - min_val + s / 2) / s) * s;
        }
        return clamp_int(raw, min_val, max_val);
    }
    return cur_val;
}

inline DeviceKind parse_kind(char c)
{
    switch (c) {
        case 'l': case 'L': return DeviceKind::Light;
        case 'f': case 'F': return DeviceKind::Fan;
        case 'm': case 'M': case 's': case 'S': return DeviceKind::Speaker;
        case 'w': case 'W': return DeviceKind::Switch;
        case 'c': case 'C': return DeviceKind::Climate;
        case 'v': case 'V': return DeviceKind::Cover;
        default: return DeviceKind::Unknown;
    }
}

/* Parses a single compact CSV line: "i,k,n,o,p,K" (supports RFC-4180 quoted fields) */
inline bool parse_csv_line(const char *line, Device &out)
{
    if (!line || !line[0]) return false;
    Device tmp{};
    const char *p = line;
    const char *fields[6] = {};
    size_t flens[6] = {};
    bool fquoted[6] = {};
    int f = 0;
    while (f < 6) {
        if (*p == '"') {
            fquoted[f] = true;
            ++p;
            fields[f] = p;
            const char *q = p;
            while (*q != '\0') {
                if (*q == '"') {
                    if (q[1] == '"') {
                        q += 2;
                        continue;
                    }
                    break;
                }
                ++q;
            }
            if (*q != '"') return false; /* unterminated quote */
            flens[f] = static_cast<size_t>(q - p);
            p = q + 1;
            ++f;
            if (*p == ',') {
                ++p;
                continue;
            }
            break;
        }
        fields[f] = p;
        const char *comma = strchr(p, ',');
        if (!comma) {
            flens[f] = strlen(p);
            ++f;
            break;
        }
        flens[f] = static_cast<size_t>(comma - p);
        p = comma + 1;
        ++f;
    }
    if (f < 5 || flens[0] == 0 || flens[1] == 0) return false;

    size_t id_n = flens[0] < sizeof(tmp.id) - 1 ? flens[0] : sizeof(tmp.id) - 1;
    memcpy(tmp.id, fields[0], id_n);
    tmp.id[id_n] = '\0';

    tmp.kind = parse_kind(fields[1][0]);

    char raw_name[64] = {};
    size_t nm_out = 0;
    for (size_t i = 0; i < flens[2] && nm_out + 1 < sizeof(raw_name); ++i) {
        if (fquoted[2] && fields[2][i] == '"' && i + 1 < flens[2] && fields[2][i + 1] == '"') {
            raw_name[nm_out++] = '"';
            ++i;
        } else {
            raw_name[nm_out++] = fields[2][i];
        }
    }
    raw_name[nm_out] = '\0';
    copy_utf8_safe(tmp.name, sizeof(tmp.name), raw_name);

    tmp.on = (fields[3][0] == '1' || fields[3][0] == 't' || fields[3][0] == 'T');
    int pct_v = 0;
    if (flens[4] > 0 && flens[4] < 16) {
        char pct_buf[16];
        std::memcpy(pct_buf, fields[4], flens[4]);
        pct_buf[flens[4]] = '\0';
        tmp.pct = muse_eink_util::parse_strict_int(pct_buf, &pct_v, 0, 100)
                      ? static_cast<int16_t>(pct_v) : 0;
    } else {
        tmp.pct = 0;
    }
    if (f >= 6 && flens[5] > 0 && flens[5] < 16) {
        char aux_buf[16];
        std::memcpy(aux_buf, fields[5], flens[5]);
        aux_buf[flens[5]] = '\0';
        int aux_v = 0;
        if (muse_eink_util::parse_strict_int(aux_buf, &aux_v, 0, 10000)) {
            tmp.aux = static_cast<int16_t>(aux_v);
        }
    }
    out = tmp;
    return true;
}

inline void format_layer1_badge(char *out, size_t cap, Device &d, uint32_t now_ms)
{
    if (!out || cap == 0) return;
    bool is_on = resolve_on(d, now_ms);
    int pct = resolve_slider(d, now_ms);
    switch (d.kind) {
        case DeviceKind::Light:
            if (!is_on) snprintf(out, cap, "關");
            else snprintf(out, cap, "開 %d%%", clamp_int(pct, 0, 100));
            break;
        case DeviceKind::Fan:
            if (!is_on) snprintf(out, cap, "關");
            else snprintf(out, cap, "風 %d%%", clamp_int(pct, 0, 100));
            break;
        case DeviceKind::Speaker:
            if (d.aux != 0) snprintf(out, cap, "靜音");
            else if (is_on) snprintf(out, cap, "播放 %d%%", clamp_int(pct, 0, 100));
            else snprintf(out, cap, "暫停 %d%%", clamp_int(pct, 0, 100));
            break;
        case DeviceKind::Climate:
            if (!is_on) snprintf(out, cap, "關");
            else snprintf(out, cap, "%d°C", clamp_int(pct, 16, 30));
            break;
        case DeviceKind::Cover:
            snprintf(out, cap, "%d%%", clamp_int(pct, 0, 100));
            break;
        default:
            snprintf(out, cap, "%s", is_on ? "開" : "關");
            break;
    }
}

}  // namespace ha
}  // namespace muse_eink
